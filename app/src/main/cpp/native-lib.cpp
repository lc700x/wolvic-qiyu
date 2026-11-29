/* -*- Mode: C++; tab-width: 20; indent-tabs-mode: nil; c-basic-offset: 2 -*-
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include <jni.h>
#include <string>
#include <GLES2/gl2.h>

#include "BrowserWorld.h"
#include "vrb/Logger.h"
#include "vrb/GLError.h"
#include "BrowserEGLContext.h"
#if (AOSP)
#include <game-activity/native_app_glue/android_native_app_glue.h>
#else
#include <android_native_app_glue.h>
#endif
#include <cstdlib>
#include <mutex>
#include <vrb/RunnableQueue.h>
#if defined(OPENXR)
#include "DeviceDelegateOpenXR.h"
#endif
#if defined(QIYU)
// Native SXR delegate: presents straight to the SXR compositor (no OpenXR runtime).
// WebXR keeps working because Gecko drives it through ExternalVR, not OpenXR.
#include "DeviceDelegateQiyu.h"
#include "DeviceUtils.h"
#include "OpenXRExtensions.h"
#endif

#define STR(x) #x
#define TO_STRING(x) STR(x)

#if defined(OCULUSVR) && defined(STORE_BUILD)
#include "OVR_Platform.h"
#endif

#include <android/looper.h>
#include <unistd.h>
#include "VRBrowser.h"

#define JNI_METHOD(return_type, method_name) \
  JNIEXPORT return_type JNICALL              \
    Java_com_igalia_wolvic_PlatformActivity_##method_name

using namespace crow;

typedef DeviceDelegatePtr PlatformDeviceDelegatePtr;

namespace {

jobject
GetAssetManager(JNIEnv *aEnv, jobject aActivity) {
  jclass clazz = aEnv->GetObjectClass(aActivity);
  jmethodID method = aEnv->GetMethodID(clazz, "getAssets", "()Landroid/content/res/AssetManager;");
  jobject result = aEnv->CallObjectMethod(aActivity, method);
  if (!result) {
    VRB_ERROR("Failed to get AssetManager instance!");
  }
  return result;
}


struct AppContext {
  std::mutex mLooperMutex;
  ALooper* mLooper { nullptr };
  vrb::RunnableQueuePtr mQueue;
  BrowserEGLContextPtr mEgl;
  PlatformDeviceDelegatePtr mDevice;
  JavaContext mJavaContext;
};
typedef std::shared_ptr<AppContext> AppContextPtr;

AppContextPtr sAppContext;
}

void
CommandCallback(android_app *aApp, int32_t aCmd) {
  AppContext *ctx = (AppContext *) aApp->userData;

  switch (aCmd) {
    // A new ANativeWindow is ready for use. Upon receiving this command,
    // android_app->window will contain the new window surface.
    case APP_CMD_INIT_WINDOW:
      VRB_LOG("APP_CMD_INIT_WINDOW %p", aApp->window);
      if (!ctx->mEgl) {
        ctx->mEgl = BrowserEGLContext::Create();
        ctx->mEgl->Initialize(aApp->window);
        ctx->mEgl->MakeCurrent();
        VRB_GL_CHECK(glEnable(GL_DEPTH_TEST));
        VRB_GL_CHECK(glEnable(GL_CULL_FACE));
      } else {
        ctx->mEgl->UpdateNativeWindow(aApp->window);
        ctx->mEgl->MakeCurrent();
      }
      break;

    // The existing ANativeWindow needs to be terminated.  Upon receiving this command,
    // android_app->window still contains the existing window;
    // after calling android_app_exec_cmd it will be set to NULL.
    case APP_CMD_TERM_WINDOW:
      VRB_LOG("APP_CMD_TERM_WINDOW");
      // QiyuApi.h: qiyu_EndVR is normally called on APP_CMD_TERM_WINDOW/APP_CMD_PAUSE.
      if (ctx->mDevice) {
        ctx->mDevice->LeaveVR();
      }
      if (ctx->mEgl) {
        ctx->mEgl->UpdateNativeWindow(nullptr);
      }
      break;
    // The app's activity has been paused.
    case APP_CMD_PAUSE:
      VRB_LOG("APP_CMD_PAUSE");
      if (ctx->mDevice) {
        ctx->mDevice->LeaveVR();
      }
      BrowserWorld::Instance().Pause();
      break;

    // The app's activity has been resumed.
    case APP_CMD_RESUME:
      VRB_LOG("APP_CMD_RESUME");
      BrowserWorld::Instance().Resume();
      break;

    // the app's activity is being destroyed,
    // and waiting for the app thread to clean up and exit before proceeding.
    case APP_CMD_DESTROY:
      VRB_LOG("APP_CMD_DESTROY");
      break;

    default:
      break;
  }
}

extern "C" {

void
android_main(android_app *aAppState) {
  ALooper* looper = ALooper_forThread();
  if (!looper) {
    looper = ALooper_prepare(0);
  }

  // Attach JNI thread
  JNIEnv *jniEnv;
  (*aAppState->activity->vm).AttachCurrentThread(&jniEnv, nullptr);

  // Set up activity & SurfaceView life cycle callbacks
  aAppState->onAppCmd = CommandCallback;


  if (!sAppContext) {
    sAppContext = std::make_shared<AppContext>();
    sAppContext->mQueue = vrb::RunnableQueue::Create(aAppState->activity->vm);
  }
  aAppState->userData = sAppContext.get();
  ALooper_acquire(looper);
  {
    std::lock_guard<std::mutex> lock(sAppContext->mLooperMutex);
    sAppContext->mLooper = looper;
  }

  sAppContext->mQueue->AttachToThread();

#if (AOSP)
  jobject activity = aAppState->activity->javaGameActivity;
#else
  jobject activity = aAppState->activity->clazz;
#endif

  // Create Browser context
  crow::VRBrowser::InitializeJava(jniEnv, activity);

  // Create device delegate
  sAppContext->mJavaContext.env = jniEnv;
  sAppContext->mJavaContext.vm = aAppState->activity->vm;
  sAppContext->mJavaContext.activity = activity;

#if defined(OCULUSVR) && defined(STORE_BUILD)
  if (!ovr_IsPlatformInitialized()) {
      VRB_LOG("Performing entitlement with appId %s", TO_STRING(META_APP_ID));
      auto result = ovr_PlatformInitializeAndroidAsynchronous(TO_STRING(META_APP_ID), sAppContext->mJavaContext.activity, jniEnv);
      if (result == invalidRequestID) {
          // Initialization failed which means either the oculus service isn’t on the machine or they’ve hacked their DLL.
          VRB_ERROR("ovr_PlatformInitializeAndroidAsynchronous failed: %d", (int32_t) result);
          VRBrowser::HaltActivity(0);
      } else {
          VRB_LOG("ovr_PlatformInitializeAndroidAsynchronous succeeded");
      }
  } else {
      ovr_Entitlement_GetIsViewerEntitled();
  }
#endif

#if defined(QIYU)
  // Preserve the established passthrough path: use OpenXR only when its
  // compositor passthrough extension is available (plus Qiyu X, whose OpenXR
  // runtime is already the required input/display path). Other Qiyu models
  // keep the native SXR delegate so their existing passthrough behavior is not
  // changed by exit handling work.
  const device::DeviceType qiyuDeviceType = DeviceUtils::GetDeviceTypeFromSystem();
  if (qiyuDeviceType != device::UnknownType) {
    auto openxr = DeviceDelegateOpenXR::Create(BrowserWorld::Instance().GetRenderContext(),
                                                &sAppContext->mJavaContext);
    const bool qiyuX = qiyuDeviceType == device::QiyuX;
    const bool qiyuPassthrough = OpenXRExtensions::IsExtensionSupported("XR_QIYU_passthrough");
    if (OpenXRExtensions::IsRuntimeAvailable() && (qiyuX || qiyuPassthrough)) {
      openxr->SetNativeWindow(aAppState->window);
      sAppContext->mDevice = openxr;
      VRB_LOG("Using QIYU OpenXR device delegate (qiyuX=%s passthrough=%s)",
              qiyuX ? "yes" : "no", qiyuPassthrough ? "yes" : "no");
    } else {
      auto qiyu = DeviceDelegateQiyu::Create(BrowserWorld::Instance().GetRenderContext(),
                                              &sAppContext->mJavaContext);
      qiyu->SetNativeWindow(aAppState->window);
      sAppContext->mDevice = qiyu;
      VRB_LOG("Using native QIYU (SXR) device delegate");
    }
  } else
#endif
  {
    sAppContext->mDevice = DeviceDelegateOpenXR::Create(BrowserWorld::Instance().GetRenderContext(),
                                                        &sAppContext->mJavaContext);
  }
  BrowserWorld::Instance().RegisterDeviceDelegate(sAppContext->mDevice);

  // Initialize java
  auto assetManager = GetAssetManager(jniEnv, activity);
  BrowserWorld::Instance().InitializeJava(jniEnv, activity, assetManager);
  jniEnv->DeleteLocalRef(assetManager);

  auto MaybeInitGLAndEnterVR = [aAppState]() {
    if (!aAppState->window || !sAppContext->mEgl)
      return;

    // HOME/Android lifecycle pause must not re-enter a VR session. Thru3D keeps
    // the XR session suspended and resumes it on the next focused/READY event;
    // entering here while the activity is paused races runtime teardown and
    // can abort inside the device delegate.
    if (BrowserWorld::Instance().IsPaused()) {
      return;
    }

    if (!BrowserWorld::Instance().IsGLInitialized()) {
      BrowserWorld::Instance().InitializeGL();
    }
    // Re-enter VR after a pause/window recreation (QiyuApi.h: StartVR on
    // APP_CMD_START/RESUME/INIT_WINDOW). OpenXR's EnterVR is idempotent.
    if (!sAppContext->mDevice->IsInVRMode()) {
      sAppContext->mDevice->SetNativeWindow(aAppState->window);
      sAppContext->mDevice->EnterVR(*sAppContext->mEgl);
    }
  };
  // If 0 returns immediately without blocking. If negative, waits indefinitely for events.
  bool activityFinishRequested = false;
  auto computeALooperTimeout = [aAppState, &activityFinishRequested]() {
      // QIYU exit/HOME fix: never block indefinitely here. OpenXR session
      // events (STOPPING -> EXITING) are polled by ProcessEvents() *outside*
      // ALooper, so an infinite ALooper wait prevents the render thread from
      // ever observing them. That left the app paused with a live session and
      // froze the compositor on the last frame. A bounded timeout keeps the
      // loop pumping OpenXR events until Android delivers destroy.
      if (activityFinishRequested) {
          return 50;
      }
      if (sAppContext->mDevice && sAppContext->mDevice->ShouldExitRenderLoop()) {
          return 0;
      }
      if (BrowserWorld::Instance().IsPaused() && aAppState->destroyRequested == 0) {
          // Even while paused, keep polling so the session state machine can
          // reach EXITING and the activity can finish cleanly.
          return 50;
      }
      return 0;
  };

  // EnterVR if the APP_CMD_INIT_WINDOW has been already received. Can be triggered in OpenXR
  // backend just by creating the XrInstance when the DeviceDelegate is created
  MaybeInitGLAndEnterVR();

  // Main render loop
  while (aAppState->destroyRequested == 0) {
    int events;
    android_poll_source *pSource;

    // Loop until all events are read. If the activity is paused use a blocking call to read events.
    while (ALooper_pollOnce(computeALooperTimeout(), nullptr, &events, (void **) &pSource) >= 0) {
      // Process event.
      if (pSource) {
        pSource->process(aAppState, pSource);
      }
    }
#if defined(OPENXR)
    // OpenXR requires to wait for the XR_SESSION_STATE_READY to start presenting
    // We need to call ProcessEvents to make sure we receive the event.
    sAppContext->mDevice->ProcessEvents();
    const bool shouldExit = sAppContext->mDevice->ShouldExitRenderLoop();
    if (!shouldExit) {
      MaybeInitGLAndEnterVR();
    }
    if (sAppContext->mEgl) {
      sAppContext->mEgl->MakeCurrent();
    }
    // Drain Java lifecycle work before handling runtime exit. onPause may be
    // synchronously waiting for one of these runnables.
    sAppContext->mQueue->ProcessRunnables();
    if (shouldExit) {
      if (!activityFinishRequested) {
        activityFinishRequested = true;
#if defined(QIYU)
        // QIYU: do NOT post ANativeActivity_finish here. On the Qiyu Monado
        // firmware, finishing the activity while the runtime drives the
        // session STOPPING -> IDLE transition blocks the main thread in
        // activityPaused for ~1 minute and trips the system_server Watchdog
        // (recorded in the handoff as a failed approach). Instead the Java
        // layer requestNativeExit() waits for the session to reach IDLE and
        // then terminates the process itself, which avoids both the finish
        // deadlock and the frozen last frame a raw kill used to leave behind.
        VRB_LOG("OpenXR exit requested; session clean, leaving process teardown to Java (QIYU)");
#else
#if (AOSP)
        GameActivity_finish(aAppState->activity);
#else
        ANativeActivity_finish(aAppState->activity);
#endif
        VRB_LOG("OpenXR exit requested; activity finish posted");
#endif
      }
      continue;
    }
#else
    MaybeInitGLAndEnterVR();
    if (sAppContext->mEgl) {
      sAppContext->mEgl->MakeCurrent();
    }
    sAppContext->mQueue->ProcessRunnables();
#endif

    if (!BrowserWorld::Instance().IsPaused() && sAppContext->mDevice->IsInVRMode()) {
      BrowserWorld::Instance().Draw();
    }
  }

  sAppContext->mEgl->MakeCurrent();
  sAppContext->mQueue->ProcessRunnables();
  sAppContext->mDevice->OnDestroy();
  BrowserWorld::Instance().ShutdownGL();
  BrowserWorld::Instance().ShutdownJava();
  BrowserWorld::Destroy();
  sAppContext->mEgl->Destroy();
  sAppContext->mEgl.reset();
  sAppContext->mDevice.reset();
  {
    std::lock_guard<std::mutex> lock(sAppContext->mLooperMutex);
    if (sAppContext->mLooper) {
      ALooper_release(sAppContext->mLooper);
      sAppContext->mLooper = nullptr;
    }
  }

  aAppState->activity->vm->DetachCurrentThread();
  VRB_LOG("Exiting native thread");
}

JNI_METHOD(void, queueRunnable)
(JNIEnv *aEnv, jobject, jobject aRunnable) {
  if (sAppContext) {
    sAppContext->mQueue->AddRunnable(aEnv, aRunnable);
    std::lock_guard<std::mutex> lock(sAppContext->mLooperMutex);
    if (sAppContext->mLooper) {
      ALooper_wake(sAppContext->mLooper);
    }
  } else {
    VRB_ERROR("Failed to queue Runnable from UI thread. Render thread AppContext has not been initialized.")
  }
}

JNI_METHOD(jboolean, platformExit)
(JNIEnv *, jobject) {
  if (sAppContext && sAppContext->mDevice) {
    return (jboolean) sAppContext->mDevice->ExitApp();
  }
  return (jboolean) false;
}



jint JNI_OnLoad(JavaVM* aVm, void*) {
  if (sAppContext) {
    return JNI_VERSION_1_6;
  }
  sAppContext = std::make_shared<AppContext>();
  sAppContext->mQueue = vrb::RunnableQueue::Create(aVm);
  return JNI_VERSION_1_6;
}

void JNI_OnUnload(JavaVM* vm, void* reserved) {
  sAppContext = nullptr;
}


} // extern "C"
