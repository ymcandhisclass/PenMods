#!/usr/bin/env bash
# 部署内嵌 FFmpeg 播放器插件（以及宿主主库、资源库）到设备。
#
#   scripts/deploy_ffmpeg_player.sh [--mode release|debug] [--platform YDP02X|YDP03X]
#                                   [--serial SERIAL] [--plugin-only] [--dry-run]
#
# 产物来自 `xmake build ffmpegplayerplugin`（插件依赖链默认不参与工程解析，
# 见 external/ffmpeg-player/UPSTREAM.md）：
#   build/linux/arm64-v8a/<mode>/qml/FFmpegPlayer/{libffmpegplayerplugin.so,qmldir}
#
# 目标根目录按型号区分：二代（YDP02X / YDPG3，默认）为 /userdata/PenMods，
# 三代（YDP03X）为 /userdisk/PenMods（与 src/mod/Engine.cpp 的资源覆盖路径一致）。
#
# 注意：`.so` 先推到临时文件名并逐个校验 SHA256，再 mv 替换，避免覆盖正在被宿主
# 进程 mmap 的旧文件（直接覆盖会让运行中的进程执行到不一致的代码而崩溃）。

set -euo pipefail

repo_dir=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
mode=release
platform=${PLATFORM:-YDP02X}
plugin_only=false
dry_run=false
adb_command=("${ADB:-adb}")

usage() {
    echo "Usage: $0 [--mode release|debug] [--platform YDP02X|YDP03X] [--serial SERIAL] [--plugin-only] [--dry-run]"
    echo "Default: deploy libPenMods.so, libPenModsResources.so and FFmpegPlayer to /userdata/PenMods"
    echo "         (YDP03X: /userdisk/PenMods)."
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --mode)
            [[ $# -ge 2 ]] || { usage >&2; exit 1; }
            mode=$2
            shift 2
            ;;
        --platform)
            [[ $# -ge 2 ]] || { usage >&2; exit 1; }
            platform=$2
            shift 2
            ;;
        --serial)
            [[ $# -ge 2 ]] || { usage >&2; exit 1; }
            adb_command+=(-s "$2")
            shift 2
            ;;
        --plugin-only) plugin_only=true; shift ;;
        --dry-run) dry_run=true; shift ;;
        --help|-h) usage; exit 0 ;;
        *) usage >&2; exit 1 ;;
    esac
done
[[ "$mode" == release || "$mode" == debug ]] || { usage >&2; exit 1; }

case "$platform" in
    YDP03X) destination=/userdisk/PenMods ;;
    YDP02X|YDPG3) destination=/userdata/PenMods ;;
    *) echo "Unknown platform: $platform (expected YDP02X, YDPG3 or YDP03X)" >&2; usage >&2; exit 1 ;;
esac

artifact_dir="$repo_dir/build/linux/arm64-v8a/$mode"
module_dir="$artifact_dir/qml/FFmpegPlayer"
qml_dir="$destination/qml/FFmpegPlayer"

if [[ ! -f "$module_dir/libffmpegplayerplugin.so" ]]; then
    echo "找不到产物: $module_dir/libffmpegplayerplugin.so" >&2
    echo "先构建（插件的依赖链默认不参与工程解析，见 external/ffmpeg-player/UPSTREAM.md）：" >&2
    echo "  PENMODS_WITH_PLAYER=1 xmake f -c <原有配置...> && xmake build ffmpegplayerplugin" >&2
    exit 1
fi

sources=()
destinations=()
if [[ "$plugin_only" == false ]]; then
    sources+=("$artifact_dir/libPenMods.so" "$artifact_dir/libPenModsResources.so")
    destinations+=("$destination/libPenMods.so" "$destination/libPenModsResources.so")
fi
sources+=("$module_dir/libffmpegplayerplugin.so" "$module_dir/qmldir")
destinations+=("$qml_dir/libffmpegplayerplugin.so" "$qml_dir/qmldir")

hashes=()
for index in "${!sources[@]}"; do
    file=${sources[$index]}
    [[ -s "$file" ]] || { echo "Missing artifact: $file" >&2; exit 1; }
    read -r digest _ < <(sha256sum "$file")
    hashes+=("$digest")
    printf '%s -> %s\n  SHA256 %s\n' "$file" "${destinations[$index]}" "$digest"
done

if [[ "$dry_run" == true ]]; then
    echo "Dry run: artifacts checked; no device commands executed."
    exit 0
fi

state=$("${adb_command[@]}" get-state)
[[ "$state" == device ]] || { echo "No ready ADB device; use --serial if needed." >&2; exit 1; }

# 受管版本目录（penmods-update）不可手工改写，否则会破坏不可变代目录与 active 指针。
if "${adb_command[@]}" shell "test -L '$qml_dir'" 2>/dev/null; then
    echo "$qml_dir is managed by penmods-update; manual deployment would mutate an immutable generation." >&2
    echo "Package the plugin as the managed player component and activate it on the next app start." >&2
    exit 1
fi

"${adb_command[@]}" shell "mkdir -p '$qml_dir'"

staging_suffix=".penmods-new-$$"
staged=()
cleanup() {
    # Only remove this invocation's temporary uploads, never deployed libraries.
    for temporary in "${staged[@]}"; do
        "${adb_command[@]}" shell "rm -f '$temporary'" >/dev/null 2>&1 || true
    done
}
trap cleanup EXIT

# Upload and verify every file before replacing anything. Rename instead of
# truncating .so files that are still mapped by the running host process.
for index in "${!sources[@]}"; do
    temporary="${destinations[$index]}$staging_suffix"
    staged+=("$temporary")
    "${adb_command[@]}" push "${sources[$index]}" "$temporary"
    remote=$("${adb_command[@]}" shell "sha256sum '$temporary'")
    remote=${remote%% *}
    [[ "$remote" == "${hashes[$index]}" ]] || { echo "Upload hash mismatch: $temporary" >&2; exit 1; }
done

publish_command="set -e; "
for index in "${!destinations[@]}"; do
    publish_command+="mv -f '${staged[$index]}' '${destinations[$index]}'; "
done
publish_command+="sync"
"${adb_command[@]}" shell "$publish_command"
staged=()

for index in "${!destinations[@]}"; do
    remote=$("${adb_command[@]}" shell "sha256sum '${destinations[$index]}'")
    remote=${remote%% *}
    [[ "$remote" == "${hashes[$index]}" ]] || { echo "Deployed hash mismatch: ${destinations[$index]}" >&2; exit 1; }
done

"${adb_command[@]}" shell 'if pidof YoudaoDictPen >/dev/null; then killall YoudaoDictPen; fi'
for attempt in {1..12}; do
    sleep 1
    pid=$("${adb_command[@]}" shell pidof YoudaoDictPen 2>/dev/null || true)
    pid=${pid//$'\r'/}
    if [[ -n "$pid" ]]; then
        # Wait once more to catch an immediate startup crash.
        sleep 2
        running=$("${adb_command[@]}" shell pidof YoudaoDictPen 2>/dev/null || true)
        running=${running//$'\r'/}
        if [[ "$running" == "$pid" ]]; then
            echo "Deployed and verified. YoudaoDictPen PID: $pid"
            echo "Open a video in the file manager to verify playback and controls."
            exit 0
        fi
    fi
done
echo "Artifacts verified, but YoudaoDictPen did not remain running; inspect the device startup log." >&2
exit 1
