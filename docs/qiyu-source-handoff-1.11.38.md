# Wolvic Qiyu Source Handoff - 1.11.38

## 1. Scope

This handoff covers the current `main` working tree for the Qiyu (奇遇) platform build.

- Branding/version: `1.11.38`
- Primary variant: `qiyuArm64GeckoGenericDebug`
- Default build includes the Qiyu Native SDK controller bridge.
- Do not modify or switch the `qiyu-sxr` branch. All changes in this handoff belong to `main`.
- The remaining unresolved functional issue is the application's explicit exit button. Color calibration and the existing passthrough route must be preserved.

This document intentionally contains no local user directory, machine path, device IP, keystore, token, or local SDK path.

## 2. Current Functional State

### Working / previously validated

- Qiyu OpenXR sRGB color correction:
  - Default Qiyu OpenXR swapchain format is `GL_SRGB8_ALPHA8`.
  - `GL_FRAMEBUFFER_SRGB` write conversion remains disabled to avoid double encoding.
  - `RGBA8` remains the fallback.
  - Color diagnostics are available under the `QIYUCOLOR` log tag.
- Compositor passthrough path:
  - Qiyu X uses OpenXR.
  - Other Qiyu devices use OpenXR when `XR_QIYU_passthrough` is available.
  - Otherwise the native SXR delegate remains the fallback.
  - Do not replace this routing condition while investigating exit behavior.
- Qiyu controller bridge:
  - Enabled only for recognized Qiyu devices.
  - Generic OpenXR test devices do not call `qiyu_Init`.
- HOME lifecycle diagnostics:
  - `QIYU: PlatformActivity.onPause`
  - `QIYU: PlatformActivity.onStop`
  - `APP_CMD_PAUSE`, `APP_CMD_TERM_WINDOW`
  - OpenXR session-state transitions
- Qiyu activity launch mode is `singleTask`, matching the working Thru3D task model.

### Resolved on the Qiyu target

The explicit exit button, hardware HOME, right-hand HOME, and WebXR immersiveVR entry were validated on the A091/VR700-class target with the final 1.11.38 source. The final exit path first ends the OpenXR session cleanly on the render thread, then terminates the process from Java after the compositor releases the last frame. It does not call `ANativeActivity_finish` on Qiyu.

## 3. Exit Investigation Summary

The target device observed in the logs is an A091/VR700-class headset running the Qiyu Monado OpenXR runtime.

### Thru3D reference behavior

Thru3D uses standard OpenXR and, on system HOME, follows this order:

```text
Qiyu Home starts
OpenXR session becomes visible/stopping
Activity OnPause
Activity OnStop
Qiyu Home force-stops the application
```

The system force-stop is expected behavior. It is not itself the application crash.

### Failed Wolvic exit attempts

#### Activity finish / surface teardown

Observed symptoms:

```text
eglMakeCurrent() failed: EGL_BAD_SURFACE
drawRenderNode called on a context with no surface
```

Cause: Activity/Surface teardown began while the native renderer was still active.

#### `xrRequestExitSession` followed by `ANativeActivity_finish`

Observed sequence:

```text
OpenXR session exit requested
STOPPING -> IDLE
Activity onPause
```

Then the main thread blocked in Android `activityPaused` Binder handling for roughly a minute and triggered Watchdog/ANR behavior.

#### `startActivity(ACTION_MAIN/CATEGORY_HOME)`

Observed sequence:

```text
QIYU: exit requested; handing off to system Home
```

The call blocked in `IActivityTaskManager.startActivity` for roughly 86 seconds and eventually coincided with a system_server failure. Do not reintroduce this approach.

#### Final 1.11.38 approach (verified)

```text
Quit button / HOME -> PlatformActivity.requestNativeExit()
  -> queueRunnable(platformExit)
  -> xrRequestExitSession()
  -> FOCUSED -> VISIBLE -> SYNCHRONIZED -> STOPPING -> IDLE
  -> native loop keeps polling OpenXR events with bounded ALooper timeout
  -> Java waits 900 ms
  -> Process.killProcess(Process.myPid())
  -> Qiyu Home
```

A091/VR700-class validation showed exit in about one second, a normal Qiyu Home stereoscopic desktop, and no `activityPaused` hang, Watchdog stall, or `system_server` restart. The debug build used for validation had versionCode `203330952`; the signed release APK has versionCode `203331205`.

## 4. Files Changed in the 1.11.38 Working Tree

- `app/build.gradle`
  - Version name `1.11.38`.
- `app/src/main/cpp/native-lib.cpp`
  - Qiyu device selection.
  - Preserves the OpenXR/SXR passthrough route.
  - Native loop wake-up and lifecycle pause protections.
- `app/src/openxr/cpp/DeviceDelegateOpenXR.cpp`
  - Qiyu sRGB swapchain and color diagnostics.
  - HOME-safe swapchain release.
  - Session lifecycle handling.
- `app/src/qiyu/AndroidManifest.xml`
  - Qiyu VR metadata.
  - `singleTask` activity launch mode.
  - Required permissions and package visibility.
- `app/src/common/shared/com/igalia/wolvic/VRBrowserActivity.java`
  - Qiyu-specific exit-dialog routing.
- `app/src/qiyu/java/com/igalia/wolvic/PlatformActivity.java`
  - Qiyu exit workaround.
  - Activity lifecycle diagnostics.
  - Controller-bridge enablement restricted to recognized Qiyu devices.

Generate the exact working-tree patch with:

```bash
git diff --binary -- . ':(exclude)app/build' > changes.patch
```

## 5. Required Development Dependencies

### Host

Any of the following development hosts can build the Android project:

- Windows
- Linux
- macOS

Required tools:

- Git
- JDK 21
- Android SDK command-line tools
- ADB for device testing
- Network access for Gradle dependency resolution

Recommended free disk space: at least 10 GB for SDKs, Gradle caches, native build outputs, and APK packaging.

### Java and Gradle

- JDK: 21
- Gradle wrapper: 8.13
- Android Gradle Plugin: 8.11.1
- Kotlin Gradle plugin: 2.2.21
- Gradle toolchain resolver: `org.gradle.toolchains.foojay-resolver-convention:0.10.0`
- Java source/target compatibility: Java 11
- Gradle Java toolchain: Java 21

Environment setup:

```text
JAVA_HOME=<JDK 21 root>
ANDROID_HOME=<Android SDK root>
ANDROID_SDK_ROOT=<Android SDK root>
```

Do not commit `local.properties` or `user.properties`.

### Android SDK

- `compileSdk`: 36
- Android platform: 36
- `targetSdk`: 34
- `minSdk`: 26
- Qiyu flavor `minSdk`: 29
- Build Tools used for verified packaging: 36.0.0
- ABI: `arm64-v8a`

Required SDK components:

```text
platforms;android-36
build-tools;36.0.0
platform-tools
cmake;3.22.1
ndk;27.0.12077973
```

### Native toolchain

- NDK: 27.0.12077973
- CMake: 3.22.1
- Ninja: bundled with the Android SDK CMake package
- C++ standard: C++17
- STL: `c++_shared`

The project does not pin `ndkVersion` in Gradle. The listed NDK is the version used for the verified `1.11.38` build.

### Required Git submodules

Initialize recursively:

```bash
git submodule update --init --recursive
```

Pinned repository commits for this source snapshot:

```text
app/src/main/cpp/KTX-Software
  5ab6d7595e6d1f1e9ab5d7bfcced612dc44dd07a

app/src/main/cpp/tinygltf
  a83211097dacb55742f68b965564170818cf5c6f

app/src/main/cpp/vrb
  7359201476f74d086e5f2bbd0eef9dbac7d198c9

app/src/main/cpp/vrb/third_party/gliml
  aea9653b2e3a98de647087c04d9c8337c8683f92
```

Submodule source is included in the full source archive. If a reduced checkout is used, these exact revisions are mandatory.

### Browser engine dependencies

Default Gecko branch in `app/build.gradle`: `nightly`

GeckoView artifacts:

```text
org.mozilla.geckoview:geckoview-nightly-omni-arm64-v8a:
  153.0.20260615093007

org.mozilla.geckoview:geckoview-nightly-omni-x86_64:
  153.0.20260615093007
```

Mozilla Android Components:

```text
153.0.4
```

Qiyu OpenXR loader:

```text
org.khronos.openxr:openxr_loader_for_android:1.0.34
```

Other OpenXR variants in the repository use loader `1.1.48`.

### Qiyu Native SDK

Expected relative layout:

```text
third_party/qiyu/QiyuNativeSDK-v1.0.0/QiyuNativeSDK/
  Include/
    QiyuApi.h
    QiyuApiDef.h
  Lib/
    qiyuapi-v8a-release.aar
    qiyivrsdkcore-v8a-release.aar
    sxrApi-v8a-release.aar
```

The default Qiyu APK packages these AARs and native libraries through the Gradle `qiyu` flavor. Build with the controller bridge:

```bash
./gradlew assembleQiyuArm64GeckoGenericDebug
```

Build a pure OpenXR test APK without the Qiyu SDK controller bridge:

```bash
./gradlew assembleQiyuArm64GeckoGenericDebug -PqiyuControllerBridge=false
```

The Qiyu SDK is vendor/proprietary material. Confirm redistribution rights before publishing the source archive outside the intended team.

### Optional local configuration

Create a local-only `local.properties` similar to:

```properties
sdk.dir=<ANDROID_SDK_ROOT>
qiyuSdkDir=<WORKSPACE>/third_party/qiyu/QiyuNativeSDK-v1.0.0/QiyuNativeSDK
```

Do not include that file in source control or handoff archives.

## 6. Build Commands

Windows:

```powershell
.\gradlew.bat assembleQiyuArm64GeckoGenericDebug
```

Linux/macOS:

```bash
./gradlew assembleQiyuArm64GeckoGenericDebug
```

Expected APK location:

```text
app/build/outputs/apk/qiyuArm64GeckoGeneric/debug/
```

Default output name:

```text
Wolvic-qiyu-arm64-gecko-generic-debug.apk
```

Versioned release/handoff artifact name:

```text
Wolvic-qiyu-arm64-gecko-generic-debug-1.11.38.apk
```

## 7. Build and Package Verification

Verified for 1.11.38:

- Java/Kotlin compilation succeeded.
- CMake/NDK native build succeeded.
- APK packaging succeeded.
- APK Signature Scheme v2 verification succeeded with debug signing.
- versionName: `1.11.38`
- versionCode generated by the time-based version script.

The exact versionCode changes for every Gradle configuration invocation. Read it from:

```bash
apkanalyzer manifest version-code <APK>
```

## 8. Runtime Requirements for Qiyu Testing

- A Qiyu device with its vendor OpenXR runtime installed and enabled.
- Qiyu Home/controller services available.
- OpenXR runtime broker available.
- ADB access for log collection.
- Qiyu system see-through service/provider for passthrough testing.

Useful log filters:

```text
QIYU:
QIYUCOLOR
QIYU: PlatformActivity
APP_CMD_
OpenXR XrEventDataSessionStateChanged
XR_SESSION_STATE_
monado-ipc-client
ash_reader
vendor.qiyi.hardware.bridge
OpenXRStatus
AndroidRuntime
Watchdog
activityPaused
```

## 9. Exit Debugging Checklist

For the next device run, capture all of the following:

1. Tapping the application exit button:
   - `QIYU: exit requested; moving task back and terminating process`
   - process exit time
   - time until Qiyu Home is usable
2. Confirm no:
   - `startActivity` Binder block
   - `activityPaused` block
   - `EGL_BAD_SURFACE`
   - `drawRenderNode called on a context with no surface`
   - Watchdog system-server stall
3. Relaunch Wolvic and confirm:
   - No stale SXR session
   - OpenXR session reaches `READY -> FOCUSED`
   - Passthrough still reaches the camera/compositor
   - Controllers and ray remain visible
4. Hardware HOME:
   - Expect `PlatformActivity.onPause`
   - Expect `APP_CMD_PAUSE`
   - Expect OpenXR `STOPPING -> IDLE`
   - Expect `PlatformActivity.onStop`

Do not “fix” exit by changing passthrough routing, render scale, eye resolution, swapchain format, or color conversion.

## 10. Important Implementation Constraints

- Preserve `XR_QIYU_passthrough` compositor-layer passthrough.
- Preserve `GL_SRGB8_ALPHA8` and disabled GL sRGB write conversion on Qiyu.
- Do not alter the expected PM5544 calibration values without new device evidence.
- Do not reintroduce direct `finishAndRemoveTask()` while the renderer/session is active.
- Do not reintroduce app-initiated `ACTION_MAIN/CATEGORY_HOME`; it blocked system_server on the tested firmware.
- Do not call `qiyu_StartVR` from the OpenXR path.
- Do not modify the `qiyu-sxr` branch.
- Keep Qiyu controller bridge disabled on generic OpenXR test devices.

## 11. Source Snapshot Contents and Exclusions

The handoff 7z is designed to exclude local and generated data:

Excluded:

- `.git` metadata
- `.gradle`, `.kotlin`
- root `build`
- `app/build`
- `app/.cxx`
- IDE files
- APKs and signing files
- keystores
- logs
- `local.properties`
- `user.properties*`
- `.mls_token`
- Qiyu/AGC service secrets
- local handoff notes containing absolute machine paths
- `AGENTS.md` because it contains maintainer-specific reference locations

Included:

- Application source
- Gradle configuration and wrapper
- Git submodule source and pinned revisions
- Qiyu Native SDK headers/AARs present in `third_party/qiyu`
- Project documentation and CI configuration
- Current working-tree patch
- This sanitized handoff document

## 12. Handoff Status

- Version: `1.11.38`
- Branch: `main`
- Main repository HEAD before these uncommitted changes:
  `e544cd1634e5ea03a088827d6a23b9aaaa5d0db4`
- The working-tree changes in this archive are not yet committed.
- Release status: final signed release APK `Wolvic-qiyu-1.11.38-release-arm64-signed.apk` was built from this source state and is published with tag `1.11.38`.
- The signed release APK passed static signature/manifest verification; the equivalent debug build passed the real-device exit/HOME/WebXR checks.
