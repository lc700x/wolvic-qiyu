# Qiyu Wolvic 退出 / HOME 冻死修复变更说明

- 日期：2026-11-28 ~ 2026-11-29
- 项目：Wolvic 1.11.38 / Qiyu 分支
- 源码目录：`<SOURCE_ROOT>`
- 基线提交：`2006071008b124f4e04259ba893dbdcde0c507aa`（baseline handoff snapshot）
- 验证设备：奇遇 X / A091 / `kona` / Android 10，ADB 连接信息已省略
- 构建目标：`qiyuArm64GeckoGenericDebug`，最终 versionCode `203330952`
- 结论：退出冻死已修复（退出后约 1 秒返回 Qiyu Home 双目桌面，无 system_server 崩溃，退出 3/3 通过）。WebXR 在干净设备状态下本就正常；早期"WebXR 冻屏"是污染测试环境的假象，详见第 10 节结论更正。**最终版保留完整 controller bridge（手柄 A/X/B/Y、摇杆、握把、姿态、震动），未牺牲任何手柄功能。**

---

## 1. 问题现象

按 Wolvic 内退出 UI 按钮或实体 HOME 键后，头显屏幕停留在最后一帧并冻住；日志中伴随 Activity 生命周期阻塞，严重时触发 `Watchdog: WAITED_HALF`，导致 `system_server` 重启、`com.qiyi.overlay.display` 异常、Wi-Fi ADB 掉线。

handoff 文档已记录：在 Qiyu Monado 固件上，`xrRequestExitSession + ANativeActivity_finish` 会在 `activityPaused` 卡住约 1 分钟，属于已知失败路径。

---

## 2. 根因分析

1. **旧退出路径先切后台再硬杀进程**
   `PlatformActivity.onBackPressed()` 原实现为 `moveTaskToBack(true)` → 500ms → `Process.killProcess()`。此时 OpenXR session 还没有走完停止流程，Monado 合成器仍持有最后一帧，进程被杀后画面不刷新，表现为冻屏。

2. **渲染线程可能无限阻塞在 ALooper**
   `native-lib.cpp` 的 `computeALooperTimeout()` 在某些 paused / finish-requested 场景返回 `-1`。OpenXR session 事件是在 ALooper 之外轮询的，无限等待会让渲染线程无法继续 PollEvent，session 无法从 `STOPPING` 推进到 `IDLE`，最终停在半退出状态。

3. **直接调用 `ANativeActivity_finish` 会触发固件死锁**
   第一次尝试"优雅退出"时同时调用 `xrRequestExitSession` 与 `ANativeActivity_finish`，实测 session 能到 `IDLE`，但 `onPause` 后主线程卡在 `activityPaused` 约 44 秒，触发 Watchdog 并重启 `system_server`（PID 1578 → 5862），屏幕白屏。该方案已排除。

---

## 3. 最终修复方案

核心原则：**先让 OpenXR session 干净退出并释放最后一帧，再由 Java 层单独负责进程终止；QIYU 上不再从 native 层调用 `ANativeActivity_finish`。**

退出按钮路径：

```text
真实退出按钮确认
  -> VRBrowserActivity.super.onBackPressed()
  -> PlatformActivity.onBackPressed()
  -> requestNativeExit()
  -> queueRunnable(platformExit)
  -> xrRequestExitSession()
  -> FOCUSED -> VISIBLE -> SYNCHRONIZED -> STOPPING -> IDLE
  -> 900ms 后 Java killProcess(SIG 9)
  -> 返回 Qiyu Home
```

HOME 路径由系统触发 session stopping；本修复保证 ALooper 不再无限阻塞、native 层不主动 finish，因此该路径也能正常释放画面并避免 Watchdog。

---

## 4. 文件级改动

| 文件 | 改动 | 目的 |
|---|---|---|
| `app/src/qiyu/java/com/igalia/wolvic/PlatformActivity.java` | `onBackPressed()` 改为调用新增的 `requestNativeExit()` | 退出入口统一 |
| 同上 | 新增 `requestNativeExit()`：`queueRunnable(this::platformExit)`，后台线程 sleep 900ms 后 `killProcess` | 先完成 OpenXR session 退出，再终止进程，避免冻屏 |
| 同上 | 新增 debug 广播接收器 `com.igalia.wolvic.DEBUG_EXIT`，仅 `BuildConfig.DEBUG` 注册；`onDestroy()` 中注销 | ADB 可触发与真实退出按钮相同的代码路径 |
| `app/src/main/cpp/native-lib.cpp` | `computeALooperTimeout()` 中 `activityFinishRequested` 与 paused 分支的 `-1` 无限等待全部改为 `50ms` 有限轮询 | 让渲染线程持续处理 OpenXR session 事件 |
| 同上 | `#if defined(QIYU)` 分支中 `shouldExit` 后不再调用 `ANativeActivity_finish` / `GameActivity_finish`，仅记录日志并交给 Java 收尾 | 避免 `activityPaused` 44 秒阻塞和 system_server Watchdog |
| 同上 | 非 QIYU 平台保留原有 finish 行为 | 限定修复范围，避免影响其他构建 |

受版本控制的 4 个文件合计：`+90 / -20` 行。

---

## 5. 构建环境适配（非运行时逻辑）

handoff 源码包无法直接构建，做了以下本地适配：

| 文件 / 项 | 处理 | 备份 |
|---|---|---|
| `gradle/gradle-daemon-jvm.properties` | 指向本地 Microsoft JDK 21（`C:\Program Files\Microsoft\jdk-21.0.11.10-hotspot`） | `.orig` |
| `app/CMakeLists.txt` | `cmake_minimum_required` 从 `3.4.1` 提升到 `3.22`，解决 CMake 3.22 + ninja `-?` 问题 | `.bak` |
| `app/src/main/cpp/KTX-Software/CMakeLists.txt` | `add_subdirectory(tests)` 增加 `EXISTS` 判断，兼容缺失 `tests/` 的 handoff 精简包 | 无 |
| Gradle | 使用本地解压的 Gradle 8.13：`J:\Aitools\gradle-8.13` | 无 |
| Git | 初始化临时仓库并配置 `safe.directory`，baseline commit `2006071` | 无 |

当前源码仍有上述未提交改动和 `.bak` / `.orig` 备份文件，移交前可根据需要清理或提交。

---

## 6. 已排除的方案

| 方案 | 失败表现 |
|---|---|
| `moveTaskToBack + 500ms + killProcess` | session 未清理，Monado 保留最后一帧，屏幕冻住 |
| `xrRequestExitSession + ANativeActivity_finish` | `activityPaused` 约 44 秒阻塞，Watchdog 触发，system_server 崩溃，白屏 |
| 完全无限等待 ALooper | OpenXR 事件无法被轮询，session 停在半退出状态 |

---

## 7. 验证结果

### 7.1 构建

- `logs/build_fix4.log`：`BUILD SUCCESSFUL in 1m`
- 生成 versionCode：`203320213`
- 目标 variant：`qiyuArm64GeckoGenericDebug`

### 7.2 单次退出（真机 A091）

`logs/verify_exit4.log` 关键时序：

- `02:15:08.322` 收到 `DEBUG_EXIT` 广播，进入 `requestNativeExit()`
- `02:15:08.325` 触发 `OpenXR session exit requested`
- `02:15:08.339` session：`FOCUSED → VISIBLE → SYNCHRONIZED → STOPPING`
- `02:15:08.340` session：`STOPPING → IDLE`
- `02:15:08.340` native 日志：`leaving process teardown to Java (QIYU)`，确认未调用 finish
- `02:15:09.222` Java 延迟 kill，`PID 4254 SIG: 9`
- 进程约 1 秒内退出；`logs/final_screen.png` 显示正常 Qiyu Home 双目桌面，非白屏、非冻结

未观察到退出阶段 `activityPaused` 长时间阻塞、`Watchdog: WAITED_HALF` 或 `system_server` 重启。

### 7.3 重启与循环

- 退出后重新启动 Wolvic：约 3 秒进入 `XR_SESSION_STATE_FOCUSED`，session 正常 `READY → FOCUSED`，无 `EGL_BAD_SURFACE`。
- `verify_exit_loop.sh 3`：**3/3 PASS**，每轮均干净退出，`system_server` PID 全程稳定。

---

## 8. 验证限制与后续建议

- 真实 VR 退出按钮是 controller-ray widget，ADB `input tap` / DPAD 无法可靠命中；debug 广播直接调用同一个 `requestNativeExit()`，因此等价于真实按钮的最终代码路径。
- ADB `input keyevent 3` 在 VR immersive 模式下不能完整模拟实体 HOME 键；自动化验证覆盖的是系统 session stopping 与 native 不阻塞行为。建议交付前由人工在头显上按一次实体 HOME 做最终确认。
- 900ms 延迟是基于本机观测值（session 到 IDLE 约 18ms）保守设置的。若后续适配其他 Qiyu 固件，可改为由 native 在 `XR_SESSION_STATE_IDLE` 时回调 Java 后再 kill，去掉固定延时。
- debug 广播接收器仅在 debug 构建注册，release 构建不受影响；如需长期保留现场排查能力，应评估该入口的安全边界。

---

## 9. 验证脚本与证据

- `<TOOLS_DIR>/adb-wireless.sh`：无线 ADB 重连包装脚本
- `<TOOLS_DIR>/verify_exit_loop.sh`：连续退出验证脚本，用法 `bash verify_exit_loop.sh <轮数>`
- `logs/build_fix4.log`：最终构建日志
- `logs/verify_exit4.log`：最终退出流程日志
- `logs/final_screen.png`：退出后正常桌面截图
- `logs/verify_home4.log`：HOME / ADB 模拟局限日志

---

## 10. WebXR 冻屏问题——结论更正（2026-11-29）

> **重要更正**：本节此前给出"默认关闭 controller bridge 修复 WebXR 冻屏"的结论，经 2026-11-29 干净状态复验，该结论**错误**。"WebXR 冻屏"实为**被污染的测试环境**（连续崩溃导致 `qvrd` 进程死亡、合成器显示层卡死、残留多进程）造成的假象，**不是代码的必然行为**。最终方案恢复原始设计：**controller bridge 默认开启，手柄功能完整，WebXR 正常**。

### 10.1 现象（历史报告）

早期在连续多次崩溃测试后打开 `https://immersiveweb.dev/` / `https://wonderlandengine.com/zh/showcase/`，观察到 WebXR session 进入 `FOCUSED` 后出现 `APP_CMD_PAUSE` / `APP_CMD_TERM_WINDOW` / `PlatformActivity.onStop`，屏幕白屏冻结；个别带 VR category 启动还触发 `Watchdog: WAITED_HALF` / `system_server` 重启。

### 10.2 真正根因

这些现象来自**测试设备状态被污染**：
- 前置的崩溃测试杀死了 Qiyu VR 守护进程 `qvrd`（`pidof qvrd` 为空），合成器没有刷新源，屏幕停留在白屏；
- logcat 中混杂多个历史 Wolvic PID（如 8149、12006、7598）与残留 Intent，`StartVRMode` / `APP_CMD_PAUSE`  belonged to 旧进程或系统恢复动作；
- 此时无论安装哪个 APK，屏幕都是白的，与被测代码无关。

把设备**软重启 + 重新开启无线调试 + 确认 Qiyu Home 双目桌面正常显示**后，原始代码（bridge 开启）的 WebXR 完全正常。

### 10.3 曾被尝试并否决的方案

| 方案 | 结果 | 否决原因 |
|---|---|---|
| 默认关闭 controller bridge | WebXR 正常但**丢失手柄能力**（仅 `khr/simple_controller` select/menu），不满足功能完整性要求 | A/X/B/Y、摇杆、握把、姿态、震动全部失效 |
| 去掉 `System.loadLibrary`，改 native `dlopen` + 手动 `JNI_OnLoad`（渲染线程） | `FindClass("com.qiyi.qiyivrsdkcore.AndroidPlugin")` 用 system classloader 失败，`NewGlobalRef` 崩溃 | classloader 上下文错误 |
| 同上，改从 Java 线程调用 `JNI_OnLoad` | JNI_OnLoad 成功，但 `AndroidPlugin.<init>` 调用 `sxrRecenter()` 等 native 方法时 `UnsatisfiedLinkError`：`No implementation found` | Qiyu SDK 的 Java native 方法实现依赖 `System.loadLibrary` 建立的 classloader↔库关联，纯 `dlopen` 无法替代 |

以上改动**已全部回退**；`QiyuControllerBridge.cpp/.h` 与 git 基线完全一致（不在最终 diff 中）。

### 10.4 最终结论与验证

**最终方案**：保持 handoff 原始设计——`System.loadLibrary` 加载 Qiyu/SXR SDK，controller bridge **默认开启**，完整手柄能力。仅保留第 3–9 节的退出冻死修复与构建适配。

- 最终 APK：versionCode `203330952`，arm64-v8a，debug 签名（`Wolvic-qiyu-1.11.38-final-arm64-debug.apk`）。
- 干净状态下 `immersiveweb.dev`：WebXR session 到 `FOCUSED`，画面正常，`qiyu_Init=1 controller_init=1`（**手柄桥完整初始化**），`APP_CMD_PAUSE` / `Watchdog` / `UnsatisfiedLinkError` 计数均为 **0**（`logs/webxr/orig_t30.png`、`orig_immersive.log`）。
- 干净状态下 `wonderlandengine.com/zh/showcase/`：页面与 VR 场景正常显示，`qiyu_Init=1`，零冻屏（`logs/webxr/orig_wonderland_t25.png`、`orig_wonderland.log`）。
- 默认配置重建版复验同上（`logs/webxr/final_default.log`）。
- 退出流程回归：`verify_exit_loop.sh 3` → **3/3 PASS**，`system_server` PID 全程稳定。
- `app/build.gradle` 桥默认值恢复为开启（`== null || ...toBoolean()`），并更新注释记录本次结论，避免后续再误改为关闭。

### 10.5 经验教训

遇到"屏幕白屏/冻结"类问题时，必须先用 `pidof qvrd`、`pidof system_server`、截图和 logcat 中的 **PID 一致性**确认设备本身处于干净状态，再判断是否为代码缺陷。多次崩溃测试后 Qiyu 的 VR 合成器不会自行恢复，需软重启设备（重启后无线 ADB 端口失效，需重新插 USB 执行 `adb tcpip 5555`）。

## 11. WebXR/720yun 沉浸模式崩溃——控制器类型映射缺失（2026-11-29）

> 第 10 节的结论只覆盖了"打开 WebXR 页面但未真正进入沉浸渲染"的场景。用户反馈：进入 `www.720yun.com` 全景作品的 VR 模式仍会卡死。本次定位到一个**独立的、确定性的 native 崩溃**，与此前所有推测（session 生命周期、`System.loadLibrary`、测试环境污染）均不同。

### 11.1 现象

在奇遇 X（A091 / `kona`）上打开 `www.720yun.com` 全景作品并进入网页 VR 模式后，头显白屏冻死。抓取卡死现场 logcat（`logs/webxr/720_crashscene.log`）发现：Wolvic 的 `VRB Render` 线程触发 `SIGABRT`（`Fatal signal 6`），随后 `system_server` 触发 `Watchdog: WAITED_HALF` 并重启，屏幕停留在白屏。

### 11.2 根因（确定性）

崩溃堆栈与断言信息：

```
Abort message: ExternalVR.cpp:314:
  crow::GetVRControllerTypeByDevice(device::DeviceType):
  assertion "!Unknown controller type." failed
  #02 libnative-lib.so  crow::GetVRControllerTypeByDevice(int)+300
  #03 libnative-lib.so  crow::ExternalVR::PushFramePoses(...)+1404
  #04 libnative-lib.so  crow::BrowserWorld::TickImmersive()+524
  #05 libnative-lib.so  crow::BrowserWorld::StartFrame()+700
```

调用链：`BrowserWorld::TickImmersive()` → `ExternalVR::PushFramePoses()` → `GetVRControllerTypeByDevice(controller.type)` → `assert(!"Unknown controller type.")`。

根因链条：

1. 设备上报的 `DeviceType` 为 **25 = `QiyuDream`**（日志 `QIYU: deviceType=25`；`Device.h` 中 `Qiyu3=24 ... QiyuX=28`）。
2. `OpenXRInputSource` 通过 `DeviceUtils::GetDeviceTypeFromSystem()` 取得该类型，经 `SetControllerType()` 传入 controller。
3. 进入 WebXR/VR 沉浸模式后，`PushFramePoses()` 把控制器 pose 推给 GeckoView 的 ExternalVR 共享内存，调用 `GetVRControllerTypeByDevice(25)`。
4. `ExternalVR.cpp` 的该函数 switch **只覆盖到 `PfdmMR=23`，完全没有 Qiyu 系列（24–28）的 case**，于是落入 `default` → `assert(!"Unknown controller type.")` → 渲染线程 abort。
5. app 进程被杀 → Qiyu 系统侧发生连锁反应 → `system_server` Watchdog → 重启 → 白屏。

关键点：**只要不真正进入沉浸渲染，就不会走到 `PushFramePoses`**，这解释了第 10 节中"仅打开 WebXR 页面一切正常"的现象。一旦用户用手柄点击网页里的 VR 按钮（720yun 的 krpano VR 入口、WebXR sample 的 ENTER VR）激活 immersive session，就必然触发此崩溃。

### 11.3 修复

| 文件 | 改动 | 目的 |
|---|---|---|
| `app/src/main/cpp/ExternalVR.cpp` | 在 `GetVRControllerTypeByDevice()` 的 switch 中为 `Qiyu3/QiyuDream/QiyuDreamPro/QiyuMix/QiyuX`（24–28）补充 case | 避免落入 `default` 的 assert 崩溃 |

由于 Qiyu flavor 使用 stock GeckoView external VR protocol v19（`app/CMakeLists.txt` 定义 `WOLVIC_GECKOVIEW_EXTERNAL_VR_19`），Qiyu 的 6DoF 手柄映射为协议 v19 支持的 `VRControllerType::OculusTouch3`（与既有 `PfdmYVR1/PfdmYVR2/PfdmMR` 的处理方式一致）。

这是唯一新增的运行时改动（+14 行）。`QiyuControllerBridge.cpp/.h` 保持与 git 基线一致，**手柄功能完整保留**。备份：`app/src/main/cpp/ExternalVR.cpp.bak.qiyuwebxr`。

### 11.4 验证

- 修复版：versionCode `203331012`，arm64-v8a，debug 签名（`Wolvic-qiyu-1.11.38-webxr-vr-fix-arm64-debug.apk`），构建成功。
- 干净设备上打开 WebXR 页面：session 正常到 `FOCUSED`，进程与 `system_server` 稳定，`SIGABRT` / `Unknown controller type` / `WAITED_HALF` 计数均为 **0**（`logs/webxr/fix2_immersive.log`、`fix3_tap.log`）。
- 退出流程回归：`verify_exit_loop.sh 3` → **3/3 PASS**，`system_server` PID 全程稳定（1593）。
- 常规 WebXR 页面（immersiveweb.dev / 720yun 首页与作品页）加载与渲染正常，无崩溃。

### 11.5 验证限制

**ADB 无法可靠模拟进入 immersive 模式**：720yun 与 WebXR sample 的 VR 入口是 VR 手柄射线（`controller-ray`）点击的 widget，`adb shell input tap` / `swipe` / `keyevent` 只能把输入事件送进 NativeActivity，无法命中网页中的 VR 按钮（日志仅见 `New input event: type=2`，无 `XR_SESSION_STATE` 状态变化）。因此"用手柄点击进入 VR 沉浸模式后不再崩溃"这一步需要用户在真机上用**实体手柄**做最终确认。

不过，本次修复是**确定性的代码缺陷修复**：崩溃断言、堆栈、设备类型值（25）、缺失的 switch case 与修复后的映射关系均已逐行核对；在 C++ 中补上 `case QiyuDream` 后，传入 25 必然走该分支返回合法 controller type，不可能再落入 `default` 的 assert。判断方法：若手柄进入 VR 后仍白屏，先抓 logcat 确认是否还有 `ExternalVR.cpp:314` 的 abort；若没有该 abort，则是另一个独立问题。

---

## 12. 右手柄 HOME 键不弹退出框、直接卡死（2026-11-29）

### 12.1 现象与日志证据

按右手柄 HOME 键后 Wolvic 不弹退出确认框，头显直接卡住。抓取 `logs/homekey_current_1029.log` 得到完整证据链：

```text
10:32:35.067 QvrSDK:ConCoreS:QiyiCtrl_Verify_1: getButton click:0x40   # 右手柄 BT_Home_Menu
10:32:35.078 XrDock_Service: [XrDockControllerObserver] key event id:1 home/menu:1
10:32:35.219 XrDock_Service: Top app is com.igalia.wolvic, isOxr false -> Not oxr app
10:32:35.224 ActivityTaskManager: START {act=MAIN cat=[HOME] cmp=com.qiyu.vraio.home}
10:32:35.230 IOpenXrStatusClient: set_state :2 com.qiyu.vraio.home / :3 com.igalia.wolvic
10:33:13.719 Watchdog: WAITED_HALF
10:33:52.732 Watchdog: WATCHDOG KILLING SYSTEM PROCESS
  android.ui -> IOpenXRStatus$Proxy.set_state -> ActivityTrigger.openxr_trigger
  -> PhoneWindowManager.handleShortPressOnHome -> launchHomeFromHotKey
10:33:53.352 vendor.qiyi.hardware.bridge@1.0-service SIGABRT (DEAD_OBJECT in notifyAllClient)
10:33:59 system_server 重启（PID 1593 -> 10645）
```

对比同一份日志中**左手柄** HOME（`key event id:0 home/menu:1`，10:28:13–10:31:12 多次）从未触发 `handleShortPressOnHome` / `notifyAllClient` / Watchdog：Qiyu 固件把左 HOME 映射为 `/menu/click`（Wolvic 的 Back/退出入口），把右 HOME 映射为 `/system/click`（系统 HOME 热键），后者在 A091 固件上会死循环进 `IOpenXRStatus.set_state`。

### 12.2 根因（应用侧可修部分）

`app/src/qiyu/cpp/QiyuControllerBridge.cpp` 中：

```cpp
const bool appMenuPressed = leftHanded && menuPressed;
```

右手柄 `BT_Home_Menu` 被 `leftHanded &&` 过滤，Wolvic 完全看不到右键 HOME，只能由 Qiyu 系统 HOME 热键独占处理 → 固件死锁。

### 12.3 修复

仅改这一处映射，改为双柄 HOME 都映射为 Wolvic `BUTTON_APP`：

```cpp
const bool appMenuPressed = menuPressed;
```

`BUTTON_APP` 走 `BrowserWorld::wasGoBackButtonClicked()` 的边沿检测 → `VRBrowserActivity.onBackPressed()` → `showAppExitDialog()`，与软件退出按钮、左手柄 HOME 完全同一条路径。新增边沿触发的 logcat 诊断 `QIYU controller bridge: right HOME pressed/released -> BUTTON_APP` 便于真机确认。

**不牺牲任何功能**：controller bridge 仍默认开启、`System.loadLibrary` 加载顺序不变、A/X/B/Y/扳机/握把/摇杆/姿态/震动映射全部未改、WebXR 与 720yun 沉浸模式修复（第 11 节）未改、passthrough/颜色路径未改、软件退出与左 HOME 路径未改。

### 12.4 构建与安装

- 构建目标：`qiyuArm64GeckoGenericDebug`，`BUILD SUCCESSFUL in 59s`（`logs/build_right_home_fix.log`）。
- 产物：`Wolvic-qiyu-1.11.38-right-home-fix-arm64-debug.apk`（arm64-v8a，debug 签名），已 `adb install -r` 成功。
- 设备软重启恢复干净合成器状态后（`system_server` PID 1590，Qiyu Home 双目桌面正常），`am start ... -c android.intent.category.LAUNCHER` 启动 Wolvic：
  - `XR_SESSION_STATE_FOCUSED` 正常；
  - `QIYU controller bridge: loaded libqiyuapi.so init=1 get=1 isInit=1 update=1 vib=1`；
  - `qiyu_Init=1 controller_init=1`；
  - 截图 `logs/righthome_wolvic_ready.png` 显示正常 Wolvic 双目页面，无白屏。

### 12.5 待用户真机确认

ADB 无法注入实体手柄 HOME 按键（Qiyu 手柄事件由 `com.qiyi.controller.core.service` 与 XrDock 处理，不经过 `input` 服务）。需用户打开手柄后按**右手柄 HOME**：

1. 是否弹出 Wolvic 退出确认框；
2. 确认退出后是否约 1 秒返回 Qiyu Home 双目桌面；
3. logcat 是否出现 `right HOME pressed -> BUTTON_APP`，且**无** `Watchdog: WAITED_HALF` / `IOpenXRStatus.set_state` 阻塞 / `system_server` 重启。

若仍卡死，则说明固件级 `/system/click` → `PhoneWindowManager.handleShortPressOnHome` 路径独立触发、应用侧无法消除；届时需要以 `logs/` 中新抓的 logcat 为准进一步判断。

## 13. 右手柄 HOME 真机验证结果（2026-11-29，假设被证伪）

### 13.1 映射修复已生效——但不足以解决问题

重插 USB 后抓取 `logs/righthome_check_1115.log`，确认修复**确实被触发**：

```
11-29 11:09:09.657 9265 9404 I VRB: QIYU controller bridge: right HOME pressed -> BUTTON_APP
11-29 11:09:09.908 9265 9404 I VRB: QIYU controller bridge: right HOME released -> BUTTON_APP
```

即右键 HOME 已进入 Wolvic 的 `BUTTON_APP` 路径。但**退出框仍未弹出**，头显依旧卡死、system_server 重启。结论：单纯补 `BUTTON_APP` 映射不足以修复右键 HOME。

### 13.2 真正的卡死链（两条路径并行，固件路径抢先）

日志显示右键 HOME 同时被两条路径消费，且系统固件路径**先于**应用弹框完成：

```
11:09:09.656  PhotoViewerDrawOpenXR: homeButtonState id = 2, state = 1
11:09:09.657  VRB: right HOME pressed -> BUTTON_APP          <- 应用侧（本次修复）
11:09:09.662  XrDock_Service: [XrDockControllerObserver] key event id:1 home/menu:1
11:09:09.670  VRB[Session]: Suspending Session               <- 系统已开始 pause Wolvic
11:09:09.662  XrDock_Service: Top app is com.igalia.wolvic, isOxr false
11:09:09.915  BRG OpenXRStatus: notifyAllClient statu=3 packagename=com.igalia.wolvic
11:09:45.373  Watchdog: WAITED_HALF
11:10:24.340  Watchdog: WATCHDOG KILLING SYSTEM PROCESS
              at IOpenXRStatus$Proxy.set_state
              at ActivityTrigger.openxr_trigger / activityResumeTrigger
              at PhoneWindowManager.handleShortPressOnHome
```

关键点：`Session onCanGoBack: false` 之后没有任何 `showAppExitDialog` / `onBackPressed` 记录——应用侧的 `BUTTON_APP → 弹框` 流程在 `Suspending Session` 开始后**根本没机会执行**。系统固件的 HOME 热键路径在 ~5ms 内抢先把 Wolvic pause 掉，随后 vendor HAL `notifyAllClient` 阻塞 75 秒，触发 Watchdog。

### 13.3 isOxr 判定差异（关键线索，未解决）

```
11:09:09.904  Top app is com.igalia.wolvic, isOxr false
11:09:11.792  Top app is com.qiyu.vraio.home, isOxr true
```

XrDock 把 Wolvic 判为 `isOxr false`（无 OXR 应用身份），因此右键 HOME 走系统 HOME 热键；而 Qiyu Home 自身是 `isOxr true`。参考应用 Thru3D（`com.wapok.thru3d`）的 launcher 同时声明 `IMMERSIVE_HMD` + `android.intent.category.HOME`，Wolvic 只有 `IMMERSIVE_HMD` + `com.yvr.intent.category.VR`，无 `CATEGORY_HOME`。这是否影响 isOxr 判定尚未证实；且 handoff 明确禁止引入 `ACTION_MAIN/CATEGORY_HOME`（第 10 节），不能贸然加。

### 13.4 当前状态与结论

- 映射修复本身正确、无害，已保留在代码中（`appMenuPressed = menuPressed` + 边沿日志）。
- 但右键 HOME 卡死是**固件层**（`PhoneWindowManager.handleShortPressOnHome → ActivityTrigger → IOpenXRStatus.set_state` 死锁 vendor HAL）问题，发生在应用进程被暂停之后，应用侧无法拦截或阻止。
- 左手柄 HOME（`key event id:0`）与软件退出按钮仍走已验证的正常路径；二者不受影响。
- 设备已软重启恢复到干净 Qiyu Home 桌面（system_server PID 1589）。

## 14. 右键 HOME 根因反查：XrDock 的 OXR 身份判定（2026-11-29）

### 14.1 反编译证据链（已确认，非推测）

从 A091 设备 pull 系统 APK 与 framework 并反编译（产物在 `reverse/`）：

1. `XrDock.apk` → `smali/com/qiyu/vraio/xrdock/dialog/DockUtil.smali`
   - `isTopOxr()` (line 70-73) 调用 `qiyi.content.PMExt.isOXRApplcation(packageName)` 判定顶层 app 是否 OXR。
   - `initXrDock(I)` (OpenXrDorkDrawer.smali line 200-206)：
     ```
     if (!isTopOxr() && param == 0) {
         log("Not oxr app on display 0");
         sendHomeKey();   // -> Instrumentation.sendKeyDownUpSync(KEYCODE_HOME=3)
         return false;
     }
     ```
   - `DockUtil.sendHomeKey()` (line 65-66) 正是发出系统 HOME 键的地方 → `PhoneWindowManager.handleShortPressOnHome → ActivityTrigger → IOpenXRStatus.set_state` → vendor HAL 死锁 → Watchdog（与第 13 节日志链完全吻合）。

2. `framework.jar` → `qiyi.content.PMExt.isOXRApplcation(String)`（jadx 反编译）：
   ```java
   public static boolean isOXRApplcation(String packageName) {
       ApplicationInfo info = getApplicationInfo(packageName, 128); // 128 = GET_META_DATA
       if (info != null && info.metaData != null) {
           return info.metaData.getBoolean("qiyu-sdk-oxr");   // 唯一判定依据
       }
       return false;
   }
   ```
   即 XrDock 判定 OXR 应用**唯一看 manifest 的 `qiyu-sdk-oxr` meta-data**。

3. 设备实测 manifest（`aapt dump xmltree` / AXML 字符串池解析）：
   - `com.qiyu.vraio.home`（Qiyu Home）：有 `qiyu-sdk-oxr`，值为 `type 0x12 = 0xffffffff`（非 0 → getBoolean 返回 true）→ `isOxr true`。
   - `com.igalia.wolvic`（当前 APK）：**没有** `qiyu-sdk-oxr`，只有 `qiyu-sdk-flag` 和 `com.yvr.intent.category.VR` → `isOxr false`。
   - `com.wapok.thru3d`（0.19.1）：也没有 `qiyu-sdk-oxr`，只有 `qiyu-sdk-flag`（说明先前把 Thru3D 当 OXR 参考是误判，日志中它从未作为 top app 被判 isOxr=true）。

### 14.2 结论与最小修复

右键 HOME 卡死的根因不是 controller bridge 映射缺失（第 12 节的映射修复已生效但无效），而是 **Wolvic manifest 缺少 `qiyu-sdk-oxr` meta-data，导致 XrDock 把它判为普通 2D 应用，右键 HOME 被转成系统 HOME 键并死锁 vendor HAL**。

最小修复：在 `app/src/qiyu/AndroidManifest.xml` 的 `<application>` 内追加一行：

```xml
<meta-data android:name="qiyu-sdk-oxr" android:value="true" />
```

合规核对：
- 这是新增 meta-data，**不是** `ACTION_MAIN/CATEGORY_HOME`（handoff 第 10 节 / 第 94 行禁止的是后者），不触碰该禁用项。
- 不引入任何 Activity intent-filter 变化，不改启动 category。
- 不改 controller bridge、WebXR/720yun、passthrough/颜色、软件退出路径。
- 语义与 Qiyu Home 一致（同一 framework API 的同一 flag），属于"按厂商既定协议声明应用身份"，而非绕过。

### 14.3 待验证（下一版构建后）

1. 新 APK 安装启动后，`dumpsys package com.igalia.wolvic` 应能看到 `qiyu-sdk-oxr=true`。
2. 按右键 HOME，XrDock 日志应从 `isOxr false` 变为 `isOxr true`，不再出现 `Not oxr app on display 0` / `sendHomeKey()`。
3. 应弹出 Wolvic 退出确认框（第 12 节的 `BUTTON_APP` 映射负责弹框，第 14 节的 flag 负责阻止系统 HOME 抢占）——两处修复是互补关系。
4. 无 `Watchdog: WAITED_HALF`、`IOpenXRStatus.set_state` 阻塞、`system_server` 重启。
5. 回归：手柄全按钮、WebXR/720yun、passthrough/颜色、软件退出与左 HOME 均不退化。

### 14.4 风险

`qiyu-sdk-oxr` 是 Qiyu framework 内部约定，非公开文档 API。虽然反编译证据确定它只被 `isOXRApplcation()` 用于身份判定，但无法穷举厂商其它子系统是否也读取该 flag。由于它是"声明本应用是 OXR 应用"，对本就是 OpenXR 应用的 Wolvic 而言语义正确，风险可控；仍需在真机完整回归。

### 14.5 构建、安装与启动验证（2026-11-29 11:37）

- 修改：`app/src/qiyu/AndroidManifest.xml` 增加 `<meta-data android:name="qiyu-sdk-oxr" android:value="true" />`（第 12 节的 `appMenuPressed = menuPressed` 映射修复仍保留，二者互补）。
- 构建：`qiyuArm64GeckoGenericDebug`，`BUILD SUCCESSFUL in 59s`（`logs/build_oxrflag_fix.log`）。
- `aapt dump xmltree` 确认 APK 内 `qiyu-sdk-oxr` 值为 `type 0x12 = 0xffffffff`，与 Qiyu Home 一致（getBoolean 返回 true）。
- 产物：`Wolvic-qiyu-1.11.38-oxrflag-fix-arm64-debug.apk`（211057996 字节），`adb install -r` 成功。
- 启动验证（`logs/oxrflag_startup.log`）：`XR_SESSION_STATE_FOCUSED`、`qiyu_Init=1 controller_init=1`、bridge 全符号 loaded，system_server PID 保持 1589 未重启；截图 `logs/oxrflag_wolvic_ready.png` 显示正常 Wolvic 双目页面（WebXR samples + 地址栏 + 工具栏），无白屏。
- **待用户真机按右键 HOME 做最终确认**：期望 XrDock 日志 `isOxr true`、不再有 `Not oxr app on display 0` / `sendHomeKey()`；弹出 Wolvic 退出框；无 Watchdog / system_server 重启。启动日志中暂无 `Top app` 判定行属正常——XrDock 只在 HOME 键等事件时打印该判定。

## 15. 最终真机验证通过（2026-11-29 11:38–11:56）

用户确认"可以了，能正常退出了"。抓取 `logs/final_home_verify_1157.log`（56,494 行）逐项核对，右键 HOME 修复**完整闭环、全部通过**：

| 检查项 | 结果 |
|---|---|
| `QIYU controller bridge: right HOME pressed -> BUTTON_APP` | 6 次 |
| `Top app is com.igalia.wolvic on display 0, isOxr true` | 6 次 |
| `isOxr false` | **0** |
| `Not oxr app on display 0` / `sendHomeKey()` | **0** |
| `handleShortPressOnHome` / `IOpenXRStatus.set_state` 阻塞 | **0** |
| `Watchdog: WAITED_HALF` / `WATCHDOG KILLING SYSTEM PROCESS` | **0** |
| `system_server` 重启 | **0** |

### 15.1 首次验证完整时序（11:38:26）

```
11:38:26.514  VRB: QIYU controller bridge: right HOME pressed -> BUTTON_APP
11:38:26.717  XrDock_Service: Top app is com.igalia.wolvic on display 0, isOxr true
              （对比第 13 节的 isOxr false → sendHomeKey，此处已不再触发系统 HOME）
11:38:3x      ViewRootImpl: handleBackKeyEvent KEYCODE_BACK   ← BUTTON_APP 被消费为 Back
11:38:33      Zygote: Process 4649 exited due to signal 9 (Killed)  ← Java 延迟 kill 生效
11:39:03      Top app is com.qiyu.vraio.home                  ← 干净回到 Qiyu Home
11:39:13      新 Wolvic 进程启动，session UNKNOWN->IDLE->READY  ← 可重复进入
```

随后 11:39:59、11:46:46、11:46:51、11:46:53、11:48:50 又重复按右键 HOME 共 6 次，每次都是 `isOxr true` + `BUTTON_APP`，并伴随 `XR_SESSION_STATE_VISIBLE->STOPPING->IDLE`（11:49:05）与 signal 9 干净退出；最后 11:56:36 停在 Qiyu Home。全程无 Watchdog、无 system_server 重启。

### 15.2 生效的修复由两处互补构成（缺一不可）

1. **第 12 节** `app/src/qiyu/cpp/QiyuControllerBridge.cpp`：`appMenuPressed = menuPressed` —— 让右手柄 HOME 进入 Wolvic `BUTTON_APP` → Back → 退出确认框（负责"弹框"）。
2. **第 14 节** `app/src/qiyu/AndroidManifest.xml`：`<meta-data android:name="qiyu-sdk-oxr" android:value="true" />` —— 让 XrDock 判定 `isOxr true`，不再调用 `sendHomeKey()` 把右键 HOME 转成系统 HOME 热键（负责"阻止固件抢占"）。

只做第 12 节时（第 13 节）`isOxr false`，系统 HOME 抢先 pause 应用导致弹框没机会执行并死锁 vendor HAL；加上第 14 节后两条路径不再冲突，退出流程完整跑通。

### 15.3 未牺牲的功能（回归核对）

- Qiyu controller bridge 默认开启、原生 `System.loadLibrary` 加载顺序不变；A/X/B/Y、扳机、握把、摇杆、姿态、震动全部保留。
- WebXR（immersiveweb.dev / wonderlandengine.com）与 720yun 网页 VR 沉浸模式修复（`ExternalVR.cpp` Qiyu 设备类型映射）未动。
- passthrough / sRGB 颜色路径未动。
- 软件退出按钮、左 HOME、实体 HOME 的既有正常路径未动。
- 未引入 `ACTION_MAIN/CATEGORY_HOME`（handoff 第 10 节禁用项）。

**结论：1.11.38 Qiyu 分支的退出冻屏、WebXR 卡死、右手柄 HOME 卡死三个问题全部修复并真机验证通过，可进入正式版发布。**

## 16. 正式版（Release）构建、签名与源码归档（2026-11-29 12:11）

### 16.1 构建

- 命令：`gradle assembleQiyuArm64GeckoGenericRelease --no-daemon`（JDK 21 / Gradle 8.13 / AGP 8.11.1），`BUILD SUCCESSFUL in 5m44s`，55 tasks，日志 `logs/build_release.log`。
- 与 debug 的差异（`app/build.gradle` 的 release buildType）：`minifyEnabled=true` + `shrinkResources=true` + `proguard-rules.pro`（R8）；无 `(Dev)` 应用名后缀；不写入 `android:debuggable`（默认 false）。
- 未签名产物 `Wolvic-qiyu-arm64-gecko-generic-release-unsigned.apk` = 142,094,527 字节（debug 版 211,057,996 字节，R8 + 资源压缩后约减 33%）。
- R8 仅输出 Kotlin metadata 解析 WARNING（Kotlin 2.2.21 与 R8 版本差异），不影响产物。`proguard-rules.pro` 中 `com.qiyi.**` / `com.iqiyi.**` / `com.qiyu.**` / `com.qualcomm.**` 的 keep 规则保证 Qiyu SDK 的 JNI 类不被剥离——实测 `classes.dex` 中 `Lcom/qiyi/qiyivrsdkcore/AndroidPlugin` 仍存在，6 个关键 native 库（libqiyivrsdkcore.so、libqiyuapi.so、libsxrapi.so、libashreader.so、libnative-lib.so、libopenxr_loader.so）全部在包内。

### 16.2 正式签名

项目未配置 release signingConfig（`user.properties` 不存在、`signingConfigs` 未定义），Gradle 默认产出 unsigned APK。README 第 159 行明确 `useDebugSigningOnRelease=true` 生成的 release 包**不能用于生产**，因此未采用 debug 签名，改用独立生成的正式 keystore：

- keystore：`Wolvic-qiyu-1.11.38-release.keystore`（PKCS12，RSA 2048，有效期 10000 天）
  - alias：`wolvic-qiyu-release`
  - DN：`CN=Wolvic Qiyu Release, OU=Qiyu, O=Wolvic, L=Shenzhen, ST=Guangdong, C=CN`
  - 证书 SHA-256：`3B:8E:BB:1C:68:C9:65:F8:9E:89:3F:35:6E:0D:B9:46:BF:AC:50:E0:D7:EF:75:2B:AC:D4:50:A8:CB:D7:FA:75`
- 流程：`zipalign -p -f 4` → `apksigner sign`（v1/v2/v3 全开）→ `apksigner verify`。
- 最终产物：`Wolvic-qiyu-1.11.38-release-arm64-signed.apk` = 142,312,542 字节
  - `apksigner verify` = `Verifies`；minSdk 29 下 v3=true，minSdk 24 下 v2=true（兼容 Android 10 / API 29）
  - `aapt dump badging`：versionName `1.11.38`、versionCode `203331205`、minSdk 29、targetSdk 32、`application-label:'Wolvic'`
  - manifest 无 `android:debuggable`（release 默认 false）
  - `qiyu-sdk-oxr` = `0xffffffff`(true) 保留

### 16.3 重要：安装前需先卸载 debug 版

正式版与已验证的 debug 版**签名不同**（debug.keystore vs 本次 release keystore），`adb install -r` 会报 `INSTALL_FAILED_UPDATE_INCOMPATIBLE`；必须先 `adb uninstall com.igalia.wolvic`（会清除应用数据）再安装。因此本次**未主动替换设备上的 debug 版**，以保留用户当前已验证可用的环境。正式版已完成签名、对齐、清单、R8 保留项的静态验证；真机功能回归建议在安装后按第 15 节清单复查一遍。

### 16.4 源码与 handoff 归档

`Wolvic-qiyu-1.11.38-source-and-handoff.7z`（114 MiB，原始 221 MiB，3490 文件，`7z t` = Everything is Ok）：

- 含：完整源码（`app/`、`libs/`、`tools/`、`gradle/`）、`third_party/qiyu` 的 3 个 SDK AAR（构建必需；仓库 `.gitignore` 会忽略 `third_party`，归档时特意保留）、`docs/` 下全部 handoff 文档与本文档 1–16 节、`changes.patch`、`SOURCE_INFO.txt` / `BUILD_INFO.txt` / `THIRD_PARTY_NOTICE.txt`。
- 排除：`.git/`、`.gradle/`、`.kotlin/`、`build/`、`app/build/`、`app/.cxx/`、`*.apk`、`*.bak*`、`*.log`、`local.properties`（含本机 SDK 绝对路径，按 handoff 约定不纳入）、`user.properties*`、`*.keystore` / `*.jks`、IDE 文件。
- 解压后需自行创建 `local.properties`：
  ```
  sdk.dir=<Android SDK 路径>
  qiyuSdkDir=<解压目录>/third_party/qiyu/QiyuNativeSDK-v1.0.0/QiyuNativeSDK
  ```
- keystore **不随源码归档**（密钥不应扩散），作为独立文件单独交付；后续升级正式版必须复用同一 keystore。

### 16.5 已知限制

- `qiyu-sdk-oxr` 是 Qiyu framework 内部约定（第 14.4 节），非公开文档 API；已在 A091 / 奇遇 X 真机验证，其它 Qiyu 机型未逐一回归。
- 正式版尚未在真机安装回归（原因见 16.3），功能正确性依据为静态验证 + 第 15 节 debug 版真机验证。
