# YDP03X 移植决策记录（三代适配 × 最新 main）

> 本文件由「把三代适配分支 `Haikure/PenMods:YDP03X`（13 commits, tip `92b154b`）合并进
> `main`（`cb8e352`, 162 commits）」这次合并产出。
> 三方基点：`5ef0b599`。冲突规模：**52 个文件 / 329 个冲突块**。
>
> **状态：未编译、未上机。** 合并者所在环境没有 aarch64-linux 工具链、Qt5.15.2 与真机。

---

## 1. 总体判据

最终文件 = **main 的新功能/新逻辑全量保留** + **gen3 的三代宿主 API 适配**。
平台差异一律落成 `#if PL_BUILD_YDP02X / #elif PL_BUILD_YDP03X` 分支，
不动 `xmake.lua` 里 `--build-platform` 驱动的 `resource/models/<platform>` + `PL_BUILD_<platform>` 参数化机制。

## 2. 分类处理

| 类别 | 数量 | 处理 |
|---|---|---|
| `external/ffmpeg-player/**`（vendored） | 19 | **整包取 main**。main 的播放器更新（v1.0.6）且已自带 RKMPP 硬解（`h264/hevc/vp8_rkmpp`），是 gen3 版的超集 |
| AA（两边各自新增、无共同 base） | 10 | 见 §3 |
| UU（两边都改） | 23 | 见 §4 |

## 3. AA 类逐文件

| 文件 | 处理 | 理由 |
|---|---|---|
| `src/chatbot/Backend.cpp`、`Backend.h` | **整份取 main** | gen3 侧 0 处宿主 API / 0 处平台引用；其并行新增的 627 行（`markdownToHtml`/`buildApiMessagesFromHistory`/`resolvePendingToolCalls`/`appendReasoningChunk`/`reclassifyFinalAnswer`/`abortPendingShellExecs`/`cancelRequest`）在 main 中**全部存在**，main 是超集 |
| `src/dict/CustomDict.cpp` | **取 gen3** | gen3 = main 逻辑 + 三代读取器双签名 `lookUp(QString, const bool&)`（符号 `...lookUpERK7QStringRKb`，带 legacy 回退）+ `payloadFor()` 里的 `rescanIfChanged()`。属"main + 三代适配" |
| `src/media/MediaSession.cpp` | **gen3 为底 + 追加 main 的 5 个方法** | gen3 多了并发加固（`visibleHandle`、`postForHandle`、`endSession` 的 cancelPending、handle 溢出守卫、`releaseFor` 预清理）；main 多了耳机线控 `requestPlay/Pause/TogglePlayPause/Next/Previous`。两者正交，已合并 |
| `src/media/MediaSession.h` | 取 main | gen3 只是缺那 5 个声明；信号两侧都有 |
| `src/tweaker/TouchCalibration.{cpp,h}` | **main 为底 + 并入 gen3** | 二代保留 main 的固定矩阵（`hyn_ts\|ft3427_ts`, `1/320`）；三代用 gen3 的 evdev 动态探测（`refresh()`/`supported()`/`mRule`，按 ABS 量程现算偏移） |
| `scripts/deploy_ffmpeg_player.sh` | **gen3 的完整逻辑为底 + main 的防护** | 三代是三件套 + 逐文件 SHA256 + 临时名上传后 rename + 重启/PID 复核 + `--plugin-only/--dry-run/--serial`；并入 main 的 `test -L` 受管目录防护。新增 `--platform` 决定目标目录（YDP03X→`/userdisk/PenMods`，YDP02X/YDPG3→`/userdata/PenMods`） |
| `doc/PPOCR_BACKEND_ANALYSIS.md` | main 全文为底 + 并入 gen3 结论 | 保留「三代继续使用原厂 OCR，本分支不接入替换后端或设置开关」+ 三代 `libyocr.so` 符号差异（`yocr_recognize_flow` 等），二代六接口 shim 不能直接用 |
| `tools/dict-probe/appcheck.cxx` | main 为底 + gen3 三代读取器差异 | 三代 `lookUp(QString, const bool&)` + 剥 `词\t` 前缀 |
| `tools/touch-injector/{injector.c,README.md}` | 取 main | gen3 侧无设备差异，仅缺 main 新增的 `flicktap/type/bksp` |

## 4. UU 类要点（23 个）

| 文件 | 处理要点 |
|---|---|
| `xmake.lua` | 保住 gen3 的资源库参数化（`resource/models/<build-platform>`、`PL_BUILD_<platform>`）；保留 main 的版本号、`UPDATE_BUILD`、CA 生成、`PenModsUpdate`、`PENMODS_WITH_PLAYER` 语义 |
| `src/mod/Engine.cpp` | 三代「合并 qrc 树」逻辑完整保留（`dlopen libPenModsResources.so` → 注册合并树 → 注销原厂 `qml`/`BaseQml`/`xmly` → 失败回滚 → `PENMODS_DISABLE_RESOURCE_OVERRIDE`）；main 的 27 行改动在另一区域自动合并 |
| `src/mod/Mod.cpp` | 合并了两侧 include 并集；保留 gen3 的 `get_penmods_build_platform()`；**修掉自动合并留下的 3 处重复 `INSTANCE`**（TouchCalibration / CustomDict / PluginManager） |
| `src/mod/Updater.{cpp,h}` | 主体取 main（清单缓存/多源/代理/UpdateCenter）；并入 gen3 的三代替换件标记校验、清单 `platform=YDP03X` 过滤、三代 getter 的 3 个 `PEN_HOOK`、宿主内存偏移写入的 `#if PL_BUILD_YDP02X` 守卫；**保留约 50 行三代旧 QML 属性兼容层**（三代 QML 是冻结快照，仍绑旧属性名） |
| `src/system/input/ScreenManager.{cpp,h}` | 以 main 为底；三代 hook 去 dummy 参数并分平台写 `origin` 实参；`requestPowerOff(bool scheduled = false)` 取 gen3 语义（显式定时关机不受音频锁阻止）；`intelSleep` 取 gen3 的 `bool` |
| `src/system/input/InputDaemon.{cpp,h}` | 全取 main（异步 Backend 重写；gen3 侧是旧同步 `exec(killall…)` 版） |
| `src/tweaker/KeyBoard.{cpp,h}` | 以 main 为底；`shouldBlockScan`/扫描钩子/`start|stopVoiceInput`/`showSpeechPage` 分平台（三代去 dummy 参数，扫描占用判据 = `KeyBoard::inputPageShowing()`） |
| `src/filemanager/player/MusicPlayer.{cpp,h}` | main 逻辑为骨架 + 三代音频适配：入口 `YBaseSignalAggregate::instance()` + `invokeMethod("showAudioPlayer")`；起播 `YColumnMediaEntity` 原生路径；`PlayerState` 枚举分平台；`playbackSequence()` 三代 d_ptr `+0x28` |
| `src/filemanager/player/ExternalPlayer.{cpp,h}` | 三代 `requestId/fallbackActive/fallbackError`、`close(uint)`、`(requestId, reason, position)` 回退全保留；**额外保留无参 `fallbackToMpv()` 重载**（main 的二代 QML 与 `tools/test_*.py` 断言它） |
| `src/rime/Backend.{cpp,h}` | 取 main（RimeRuntime 新架构）；gen3 侧是旧 `rime_get_api()`，与已合并的 `RimeWrapper.cpp`（main 版）混用会编译不过 |
| `src/plugin/PluginSDK.h`、`PluginManager.cpp` | 取 main（ABI 无代差，差异仅为注释空格/换行） |
| `src/tweaker/QueryTweaks.cpp` | main 的 `queryStarting/queryReturned` + gen3 的本地副本归一化 |
| `src/base/YPointer.h` | 取 gen3：`YSystemBase` 改前置声明（三代布局不同，main 只当不透明指针用） |
| `src/tweaker/{Features,TextBookHelper,WordBookTweaks}.cpp` | 保留 gen3 的平台分支（gen3 在 YDP03X 分支对 FT flag / 教材 / 单词本部分导出保持保守实现）；二代分支仍是 main 的完整实现 |
| `README.md` | 设备表移到「支持设备」，保住 `YDP03x 🟢 2.7.2 Latest`；构建示例与 QML 章节按合并后的两参 `gen_qt_res.sh <输入> <输出>` 写 |

## 5. 顺带修掉的一个分支自带 Bug

`src/filemanager/player/VideoPlayer.cpp`：gen3 分支里 `#if PL_BUILD_YDP02X` 分支的
**命名空间/构造函数收尾被并成了一行**，导致构造函数少一个 `}`、函数定义落在命名空间外，
两套 `open/getOpeningPath/onStatusChanged` 叠加成重复定义。
三代构建只选 `YDP03X` 分支，所以这个问题在分支上从未暴露；本移植两代都编，必须修。
（同类的「签名分平台」写法是合法的：`#if` 两个分支各自给出 `PEN_HOOK(...) {`，共享后面的 `}`。）

## 6. PORT-CHECK 清单（需要在三代上确认的代码点）

| # | 位置 | 内容 |
|---|---|---|
| 1 | `src/mod/Mod.cpp` | `BluetoothBattery` 注册取 main；三代蓝牙状态已改走 `AntiEmbs` 的 JSON 回调，QDBus/bluez 形态需设备验证 |
| 2 | `src/mod/Updater.cpp` | `isThirdGenerationLibrary()`（扫 ELF 尾部 `PenMods.Platform=YDP03X` 标记）已实现但**未挂载**；建议在 `UpdateCenter` 安装前调用 |
| 3 | `src/tweaker/KeyBoard.cpp`（2 处） | 三代下 `AsrService` 若内部依赖 `YSpeechManager` 符号尚未验证；gen3 的厂商语音回退路径只在二代分支 |
| 4 | `src/filemanager/player/MusicPlayer.cpp` | gen3 的 `onClickedPause`（暂停即清空 MUSIC 引用）与 main 的「扫描暂停期间保留引用」语义冲突，本移植保留 main；需实机确认三代暂停后的引用计数/音频锁 |

## 7. 已知缺口（本次**没有**做的部分）

**QML 半边没有移植。**
main 的 162 个提交里有大量 UI 功能（对 `resource/models/YDP02X/qrc_qml.h` 有 56,127 行改动），
而三代的可编辑 QML 树不在公开仓库（作者本机 `~/build/qrc/ydp03x`），仓库里只有生成的
`resource/models/YDP03X/qrc_qml.h`。因此本分支的三代界面仍是**分支当时的快照**：

- ✅ C++ 层功能（AI 后端、插件、更新、媒体会话、输入/屏幕、单词本、词典…）已随 main 更新
- ❌ 这些功能在三代上的**新 UI 页面/交互**不会有（除非把 main 的二代 QML 解包后重排版到 800×254 并重新生成资源头）

`scripts/gen_qt_res.sh` 已支持两参（输入资源树 / 输出目录），接上三代资源树后即可生成。
