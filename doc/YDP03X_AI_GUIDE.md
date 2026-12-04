# PenMods on YDP03X — AI 操作手册（安装 / 卸载 / 诊断 / 回滚）

> 目标读者：后续接手这个设备的 AI agent。
> 设备：有道词典笔三代 **YDP03X**（板型 `Cherry_V0`，SoC RK3326，内核 4.4.159，glibc 2.27，
> 系统 2.7.2，屏幕逻辑分辨率 **800×254**）。
> 本文所有命令都在「已通过 `adb shell auth` 登录」的前提下执行。

---

## 0. 三十秒速查

| 事项 | 值 |
|---|---|
| 宿主编译产物 | `/userdisk/PenMods/libPenMods.so`（主库） |
| 资源库（必须成对） | `/userdisk/PenMods/libPenModsResources.so` |
| 注入方式 | 改 `/usr/bin/runDictPen`，在启动行前加 `LD_PRELOAD=` |
| 启动链 | `S50launcher` → `guardian_run /usr/bin/runDictPen` → `YoudaoDictPen` |
| 应用日志 | `/userdata/applog/DictPen_<时间戳>.log`（每次启动一个新文件） |
| 备份 | `/userdisk/PenMods/runDictPen.orig`、`run.sh.orig`、`*.so.bak-*` |
| 卸载 = 恢复原厂 | 把 `runDictPen.orig` 覆盖回 `/usr/bin/runDictPen` 并重启宿主 |

**一键回滚（无 PenMods、恢复原厂界面）**：
```sh
adb shell auth <密码>            # 人工提供，不写入本文
adb shell 'cp -f /userdisk/PenMods/runDictPen.orig /usr/bin/runDictPen && sync && \
  for p in /proc/[0-9]*; do c=$(cat $p/comm 2>/dev/null); [ "$c" = "YoudaoDictPen" ] && kill -9 $(basename $p); done'
```
`guardian_run` 会在 1~3 秒内用干净环境重新拉起宿主。

---

## 1. 设备事实（先确认，别猜）

```sh
adb shell id                              # 期望 uid=0(root)
adb shell 'get_pcba_version'              # 期望 Cherry_V0
adb shell 'for p in /proc/[0-9]*; do c=$(cat $p/comm 2>/dev/null); [ "$c" = "YoudaoDictPen" ] && echo $p; done'
adb shell 'grep -c "LD_PRELOAD=/userdisk/PenMods" /usr/bin/runDictPen'   # 0=未挂载 1=已挂载
```

- 这是 Linux 词典笔，**不是 Android**：没有 `getprop`、没有 `logcat`。
- `/oem`（宿主所在分区）**默认只读**；要改 `run.sh` 需要先 `mount -o remount,rw /`（重启后恢复只读）。
  `runDictPen` 在 `/usr/bin`，同样在 rootfs 上，需要 remount 才能写。
- `adb shell` 需要一次认证：`adb shell auth <密码>`，成功后会话有效一段时间。

---

## 2. 关键路径

```
/usr/bin/runDictPen                     启动脚本（我们只改这里加 LD_PRELOAD）
/oem/YoudaoDictPen/output/YoudaoDictPen  宿主二进制（12MB，未被 strip，含 .symtab）
/oem/YoudaoDictPen/output/run.sh         厂商原始启动脚本（当前未被使用，备份参考）
/oem/YoudaoDictPen/output/libs/           宿主私有库（libPluginLoader.so 等）
/userdisk/PenMods/                        PenMods 部署目录
/userdisk/PenMods/plugins[.off]/          插件目录（可整体改名禁用）
/userdisk/PenMods/dicts/                  自定义词典
/userdata/applog/DictPen_*.log            应用日志（PenMods 的 spdlog 也在这里）
/userdisk/corefile/                       core dump 目标（core_pattern 已可写到这里）
/usr/bin/guardian_run                    看护进程：runDictPen 死了会重启
```

⚠️ **崩溃重启保护**：`runDictPen` 里有一段逻辑——若 15 秒内反复崩，计数 >5 会执行
`update_engine --misc=clear` 并 **reboot**。调 bug 时务必：
```sh
adb shell 'rm -f /tmp/app_crash_time /tmp/app_crash_count'
```

---

## 3. 安装 / 重装（从 GitHub 产物到实机）

产物来源：`https://github.com/ymcandhisclass/PenMods` 的 **Actions → Build PenMods**，
分支 `YDP03X` 的 push 会自动构建，产物名 `PenMods-YDP03X-<sha>`（含 4 个文件：
`libPenMods.so`、`libPenModsResources.so`、`libQrcExporter.so`、`penmods-update`）。

```sh
# 1) 认证
adb shell auth <密码>

# 2) 首次安装前：备份厂商启动脚本（只做一次）
adb shell 'mkdir -p /userdisk/PenMods'
adb shell 'cp -n /usr/bin/runDictPen /userdisk/PenMods/runDictPen.orig; \
           cp -n /oem/YoudaoDictPen/output/run.sh /userdisk/PenMods/run.sh.orig; \
           cp -n /userdisk/PenMods/libPenModsResources.so /userdisk/PenMods/libPenModsResources.so.bak 2>/dev/null; \
           ls -l /userdisk/PenMods/'

# 3) 推库（先推成 .new，再原子替换）
adb push libPenMods.so            /userdisk/PenMods/libPenMods.so.new
adb push libPenModsResources.so   /userdisk/PenMods/libPenModsResources.so.new
adb shell 'cd /userdisk/PenMods && chmod 755 *.so.new && \
           mv -f libPenMods.so.new libPenMods.so && \
           mv -f libPenModsResources.so.new libPenModsResources.so && sync && ls -l *.so'

# 4) 生成"带注入"的启动脚本并替换（本地生成，避免 shell 引号地狱）
#    runDictPen 里那张真正的启动行是：
#      stdbuf -o0 ./YoudaoDictPen -platform wayland > $LOG_FILE 2>&1
#    改成（去掉 stdbuf，避免 LD_PRELOAD 先注进 coreutils 的 stdbuf）：
#      LD_PRELOAD=/userdisk/PenMods/libPenMods.so ./YoudaoDictPen -platform wayland > $LOG_FILE 2>&1
adb push runDictPen.enabled /userdisk/PenMods/rdp.enabled     # 见 §8 附录的现成脚本
adb shell 'cp -f /userdisk/PenMods/rdp.enabled /usr/bin/runDictPen && \
           chmod 755 /usr/bin/runDictPen && sync && \
           grep -n "LD_PRELOAD=" /usr/bin/runDictPen'

# 5) 重启宿主（guardian 会自动拉起；也可以只杀进程）
adb shell 'for p in /proc/[0-9]*; do c=$(cat $p/comm 2>/dev/null); [ "$c" = "YoudaoDictPen" ] && kill -9 $(basename $p); done'

# 6) 验收（三条必须看到）
adb shell 'L=$(ls -t /userdata/applog/DictPen_*.log | head -1); \
  grep -aE "symbols loaded|merged YDP03X qrc|Full merged" "$L" | head'
#   期望：
#     [SymDB] [info] Image base: 0x400000
#     [SymDB] [info] 21446 symbols loaded.
#     [Global] [info] Using external merged YDP03X qrc (libPenModsResources.so)
#     [Global] [info] Full merged YDP03X qrc tree has been registered
```

**截图验收**（宿主内置的截屏通道，不依赖 weston）：
```sh
adb shell 'rm -f /tmp/penmods_shot*; touch /tmp/penmods_shot; sleep 3; cat /tmp/penmods_shot.log'
adb shell 'cp -f /tmp/penmods_shot-0.png /userdisk/shot.png'
adb pull /userdisk/shot.png ./shot.png          # 期望 800x254
```
> 注意：MSYS/Git-Bash 会把 `/tmp/...` 转成本机临时目录，所以**先 cp 到 /userdisk 再 pull**。

---

## 4. 卸载（恢复到纯原厂）

PenMods 的全部痕迹只有三处：启动脚本、`/userdisk/PenMods/` 里的库、以及运行时产生的 core/日志。

```sh
adb shell auth <密码>

# 1) 恢复启动脚本（关键一步）
adb shell 'cp -f /userdisk/PenMods/runDictPen.orig /usr/bin/runDictPen && \
           chmod 755 /usr/bin/runDictPen && sync && \
           grep -c "LD_PRELOAD" /usr/bin/runDictPen'      # 期望 0

# 2) 杀掉当前实例，让 guardian 用原厂方式重启
adb shell 'for p in /proc/[0-9]*; do c=$(cat $p/comm 2>/dev/null); [ "$c" = "YoudaoDictPen" ] && kill -9 $(basename $p); done'

# 3) （可选）删掉库；不删也不会再被加载
adb shell 'rm -f /userdisk/PenMods/libPenMods.so /userdisk/PenMods/libPenModsResources.so

# 4) （可选）清 core 与崩溃计数，省空间、避免触发保护逻辑
adb shell 'rm -f /userdisk/corefile/core-* /tmp/app_crash_time /tmp/app_crash_count'
```

**验证卸载成功**：
```sh
adb shell 'P=$(for p in /proc/[0-9]*; do c=$(cat $p/comm 2>/dev/null); [ "$c" = "YoudaoDictPen" ] && basename $p; done|head -1); echo pid=$P; cat /proc/$P/maps 2>/dev/null | grep -c PenMods'   # 期望 0
```
等 60 秒再确认 PID 没变（原厂状态是稳定的）。

> 若 `/usr/bin/runDictPen` 的备份丢了：原厂启动行就是
> `stdbuf -o0 ./YoudaoDictPen -platform wayland > $LOG_FILE 2>&1`，
> 把带 `LD_PRELOAD=` 的那行替换回它即可（`run.sh.orig`/`UpdateLaunchStatus.h` 里也有原文）。

---

## 5. 已知问题（当前版本的实况，别当成安装失败）

### 5.0 当前实装状态（2026-12-04 验证）

| 项 | 状态 |
|---|---|
| 已装提交 | `4484114`（`YDP03X` 分支，GitHub Actions 产物） |
| 注入 | 已挂载（`/usr/bin/runDictPen` 第 88 行含 `LD_PRELOAD=`） |
| 启动 | ✅ 正常，`22375 symbols loaded` + `Full merged YDP03X qrc tree has been registered` |
| 界面 | ✅ 800×254 正常渲染（截屏通道可抓帧） |
| 稳定性 | ✅ **连续 90s+ 同一 PID，无 core、无崩溃重启**（含 4 个用户插件） |
| 插件 | ✅ `/userdisk/PenMods/plugins` 下 4 个插件正常加载 |

### 5.1 历史上出现过的周期性崩溃（已修复，若复现在按 §6 抓 core）

旧构建（`4484114` 之前）会在启动后 20~60s 崩溃，core 显示 PC 落在
`/lib/libpthread-2.27.so` 的 `pthread_cond_timedwait +0x1b8`。
根因是 `LD_PRELOAD` 被子进程继承：宿主 popen 出来的 `sh/grep/awk/update_engine`
以及 `SoundRecord`/`CaptureFrame` 都加载了这 10MB 库，造成子进程卡死/崩溃，
进而把宿主拖死。修法在提交 `4484114`：
- `Hook.h`：`mod::g_modEnabled` + `PEN_SYM` 短路，非宿主进程不解析符号、不 DobbyHook；
- `Mod.cpp`：`constructor(101)` 早期判定进程身份，并且**无论宿主还是子进程都
  `unsetenv(LD_PRELOAD)`**（宿主已加载的库不受影响，之后 fork 出来的进程环境干净）。

若同款崩溃再次出现：先确认 `/usr/bin/runDictPen` 里**没有** `stdbuf` 包壳、
且宿主进程的 `/proc/<pid>/maps` 里能看到 `libPenMods.so`，再用 §6 的 core 流程取证。

### 5.2 QML 只到分支快照

`resource/models/YDP03X/qrc_qml.h` 来自原作者分支（2026-10 快照），最新 main 的 UI 改动
没有移植（C++ 功能是最新的）。要补 UI 需要三代可编辑 QML 树（作者本机 `~/build/qrc/ydp03x`），
然后用 `scripts/gen_qt_res.sh <树> resource/models/YDP03X` 重新生成资源头。

### 5.3 三代宿主符号差异（已按平台分支处理）

- `YSystemBase::setOcrCompletedResult(QString)` 在宿主里**不存在**（KeyBoard 诊断 hook 仅二代注册）。
- `YSettingManager::setSpkVolume` 三代被定义的是**双参** `(int,int)`（单参那份只有引用没有定义，
  SymDB 会跳过），`VolumeGuard` / `HeadsetControls` 已按平台选符号。
- `YUpdateManager*` 系列在宿主里签名不同，Updater 的部分 hook 会报 `Fail to hook`（非致命，
  只影响 Mod 自身的升级界面）。

---

## 6. 诊断命令包（只读，安全）

```sh
# 日志（每次启动新文件，取最新）
adb shell 'L=$(ls -t /userdata/applog/DictPen_*.log|head -1); echo $L; tail -40 "$L"'

# 进程 & 卡点
adb shell 'P=$(for p in /proc/[0-9]*; do c=$(cat $p/comm 2>/dev/null); [ "$c" = "YoudaoDictPen" ] && basename $p; done|head -1); \
  echo pid=$P wchan=$(cat /proc/$P/wchan); for t in /proc/$P/task/*; do echo "$(cat $t/comm)/$(cat $t/wchan)"; done|head'

# 子进程（谁在拖住主线程）
adb shell 'P=$(for p in /proc/[0-9]*; do c=$(cat $p/comm 2>/dev/null); [ "$c" = "YoudaoDictPen" ] && basename $p; done|head -1); \
  for p in /proc/[0-9]*; do pp=$(awk "{print \$4}" $p/stat 2>/dev/null); [ "$pp" = "$P" ] && echo "$p $(tr "\0" " " < $p/cmdline 2>/dev/null)"; done'

# core（需先让 core_pattern 指向 /userdisk/corefile）
adb shell 'cat /proc/sys/kernel/core_pattern; ls -lt /userdisk/corefile|head'
# 取 core 头部解析崩溃点（PC + NT_FILE 映射）：
adb shell 'C=$(ls -t /userdisk/corefile/core-YoudaoDictPen-*|head -1); dd if="$C" of=/userdisk/core_head.bin bs=1M count=2'
adb pull /userdisk/core_head.bin ./core_head.bin      # 用 §8 的 parse_core.py 解析

# 崩溃重启保护计数（清理可避免自动 reboot）
adb shell 'cat /tmp/app_crash_count 2>/dev/null; rm -f /tmp/app_crash_time /tmp/app_crash_count'
```

**判读口诀**
- `SYMTAB_STRIPPED` → 库被加载进了非宿主进程（LD_PRELOAD 泄漏），不是宿主本身。
- 主线程 `wchan=do_wait` → 在等子进程；看它的 children，通常是宿主的 `popen` 命令被继承污染。
- `Fail to hook: <符号>` → 三代没有该符号或签名不同（非致命，但功能会缺）。
- 空屏/黑屏但进程在 → 先看有没有 `Full merged YDP03X qrc tree has been registered`。

---

## 7. 铁律（踩过的坑）

1. **不要用 `fork`/`popen` 之外的注入方式硬塞库**：`LD_PRELOAD` 会被子进程继承，
   必须保证库在非宿主进程里"装哑"（见分支 `src/mod/Mod.cpp` 的 `PenModsEarlyInit` 与
   `src/base/Hook.h` 的 `g_modEnabled`），且宿主自己也 `unsetenv(LD_PRELOAD)`。
2. **不要用 `stdbuf` 包宿主启动**：`LD_PRELOAD` 会先注进 coreutils 的 `stdbuf`，
   在那边跑完整初始化（还会 `SYMTAB_STRIPPED`），实测卡住几分钟。
3. **杀进程时别用宽匹配**：`cmdline` 里含 `runDictPen`/`YoudaoDictPen` 的可能是你自己的
   采集 shell，会自杀。用 `comm` 精确等于 `YoudaoDictPen`。
4. **改 `/usr/bin` 或 `/oem` 前先 remount rw**；`adb push` 到这些路径可能报成功但没落地，
   **push 后必须 `md5sum` 校验**（或推到 `/userdisk` 再 `cp`）。
5. 调完 bug 一定清 `/tmp/app_crash_count`，否则触发 `update_engine --misc=clear + reboot`。
6. `pulled` 文件路径一律先 `cp` 到 `/userdisk` 再 `adb pull`，绕开 MSYS 的 `/tmp` 路径转换。
7. **`mv a b` 在 `b` 已存在时会把 `a` 塞进 `b/` 里**（busybox 行为）。恢复 `plugins.off → plugins`
   这种操作要么先 `rmdir plugins`，要么用 `for d in a/*; do mv "$d" b/; done`。

---

## 8. 附录：可直接用的文件

### 8.1 `/userdisk/PenMods/rdp.enabled`（带注入的启动脚本片段）
把 `/usr/bin/runDictPen` 里这一行
```
stdbuf -o0 ./YoudaoDictPen -platform wayland > $LOG_FILE 2>&1
```
替换为：
```
LD_PRELOAD=/userdisk/PenMods/libPenMods.so ./YoudaoDictPen -platform wayland > $LOG_FILE 2>&1
```
（其余行不要动；`$LOG_FILE` 由脚本上文生成。）

### 8.2 `parse_core.py`（解析 core 崩溃点，纯标准库）
```python
import struct, sys
d = open(sys.argv[1] if len(sys.argv) > 1 else "core_head.bin", "rb").read()
phoff = struct.unpack_from("<Q", d, 0x20)[0]
phes  = struct.unpack_from("<H", d, 0x36)[0]
phnum = struct.unpack_from("<H", d, 0x38)[0]
notes, pc, files = [], None, []
for i in range(phnum):
    o = phoff + i * phes
    t, f, off, va, pa, fsz, msz, al = struct.unpack_from("<IIQQQQQQ", d, o)
    if t == 4:
        notes.append((off, fsz))
for off, size in notes:
    pos, end = off, off + size
    while pos + 12 <= end:
        namesz, descsz, ntype = struct.unpack_from("<III", d, pos); pos += 12
        name = d[pos:pos+namesz].rstrip(b"\0"); pos += (namesz+3) & ~3
        desc = d[pos:pos+descsz]; pos += (descsz+3) & ~3
        if ntype == 1 and name == b"CORE" and len(desc) >= 384:
            r = struct.unpack_from("<34Q", desc, 112)
            pc = r[32]; lr = r[30]; sp = r[31]
            print("PC=0x%x LR=0x%x SP=0x%x" % (pc, lr, sp))
        elif ntype == 0x46494C45:              # NT_FILE
            cnt, page = struct.unpack_from("<QQ", desc, 0)
            p = 16; tri = []
            for _ in range(cnt):
                tri.append(struct.unpack_from("<QQQ", desc, p)); p += 24
            names = desc[p:].split(b"\0")
            for i, (s, e, fo) in enumerate(tri):
                files.append((s, e, fo, names[i].decode("utf-8", "replace") if i < len(names) else "?"))
for s, e, fo, nm in files:
    if pc is not None and s <= pc < e:
        print("crash in: %s  offset in file = 0x%x" % (nm, pc - s + fo))
        break
```

### 8.3 上游位置
- 仓库：`https://github.com/ymcandhisclass/PenMods`，分支 `YDP03X`
- 移植决策记录：仓库内 `doc/YDP03X_PORT_DECISIONS.md`
- 本设备当前装的提交：见 `/userdisk/PenMods/INSTALLED.txt`
