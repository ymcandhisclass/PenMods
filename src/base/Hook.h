// SPDX-License-Identifier: GPL-3.0-only
/*
 * Copyright (C) 2022-present, PenUniverse.
 * This file is part of the PenMods open source project.
 */

#pragma once

#include "base/StdInt.h"
#include "base/SymDB.h"

#include <dobby.h>

namespace mod {

/// 是否处于宿主进程（YoudaoDictPen）。
///
/// LD_PRELOAD 会被宿主派生的子进程继承：宿主自己会用 popen 跑
/// `update_engine --misc=display | grep ...` 这类命令，于是 sh/grep/awk 也会加载本库。
/// 本库的 hook 是**静态对象**（见下面的 HookRegistrar），在 static 初始化阶段就会装，
/// 早于任何“初始化入口”函数 —— 所以必须有一个在 static 初始化期间就已就绪的全局开关，
/// 让非宿主进程里连符号解析和 DobbyHook 都不发生。否则子进程会自旋/卡死，父进程
/// waitpid 等不到管道结束，实机表现就是启动黑屏。
///
/// 该变量是常量初始化（.data），在任何动态初始化之前就是 true；
/// 由 Mod.cpp 里 `__attribute__((constructor(101)))` 的早启动函数按进程身份置 false。
extern bool g_modEnabled;

} // namespace mod

// 非宿主进程里直接不解析符号（避免 SymDB 初始化，也避免 Dobby 去 hook 空地址）。
#define PEN_SYM(sym) (::mod::g_modEnabled ? ::mod::SymDB::getInstance().query(sym) : nullptr)

#define PEN_CALL(ret_t, sym, args_t...) ((ret_t(*)(args_t))(PEN_SYM(sym)))

#define PEN_HOOK(ret_t, sym, args_t...) PEN_HOOK_ADDR(ret_t, sym, PEN_SYM(#sym), args_t)

#define PEN_HOOK_ADDR(ret_t, name, addr, args_t...)                                                                    \
    class HookRegistrar_##name {                                                                                       \
    public:                                                                                                            \
        explicit HookRegistrar_##name() {                                                                              \
            /* 非宿主进程不会走到这里（g_modEnabled 短路），符号缺失时也不去 hook 空地址。 */                          \
            void* target = static_cast<void*>(addr);                                                                   \
            if (!target) {                                                                                             \
                return;                                                                                                \
            }                                                                                                          \
            if (DobbyHook(target, (dobby_dummy_func_t)detour, (dobby_dummy_func_t*)&origin) != 0) {                     \
                spdlog::error("Fail to hook: {} ({:#x}).", #name, reinterpret_cast<uint64>(target));                    \
            }                                                                                                          \
        }                                                                                                              \
        static ret_t (*origin)(args_t);                                                                                \
        static ret_t detour(args_t);                                                                                   \
    };                                                                                                                 \
    ret_t (*HookRegistrar_##name::origin)(args_t) = nullptr;                                                           \
    static HookRegistrar_##name hookRegistrar_##name;                                                                  \
    ret_t                       HookRegistrar_##name::detour(args_t)
