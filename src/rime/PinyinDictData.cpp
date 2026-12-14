// SPDX-License-Identifier: GPL-3.0-only
/*
 * Copyright (C) 2022-present, PenUniverse.
 * This file is part of the PenMods open source project.
 */

// Built-in pinyin dictionary payload.
//
// The update channel only accepts libPenMods.so and libPenModsResources.so, so
// the dictionary cannot ship as a loose file next to the library: it has to be
// part of libPenMods.so. Pulling ~19 MB through a generated C++ byte array would
// make an unusable source file, so the bytes go straight into .rodata with
// `.incbin` and are addressed through two labels.
//
// The path comes from build/config/PinyinDictPath.h, written by xmake's
// on_config hook (see xmake.lua, same trick as CaBundleData.h). Nothing is
// generated outside that header, so this file is safe to compile anywhere; the
// body simply disappears on platforms that ship no dictionary.
//
// `.incbin` is a GNU assembler directive and clang's integrated assembler
// supports it, which is what the Zig cross toolchain uses.

#include "PinyinDictPath.h"
#include "PinyinDict.h"

#if defined(PL_BUILD_YDP03X) && defined(PENMODS_HAS_PINYIN_DICT)

extern "C" {
extern const unsigned char kPinyinDictBegin[];
extern const unsigned char kPinyinDictEnd[];
}

__asm__(".section .rodata.pinyin_dict,\"a\",%progbits\n"
        ".balign 16\n"
        ".globl kPinyinDictBegin\n"
        "kPinyinDictBegin:\n"
        // The macro expands to a string literal whose *content* is the path, so
        // the quotes .incbin needs must be written as escapes here.
        ".incbin \"" PL_PINYIN_DICT_PATH "\"\n"
        ".globl kPinyinDictEnd\n"
        "kPinyinDictEnd:\n"
        ".previous\n");

namespace mod::rime {

// Strong definitions override the weak stubs in PinyinDict.cpp.
const unsigned char* pinyinDictData() { return kPinyinDictBegin; }

qint64 pinyinDictSize() { return static_cast<qint64>(kPinyinDictEnd - kPinyinDictBegin); }

} // namespace mod::rime

#endif // PL_BUILD_YDP03X && PENMODS_HAS_PINYIN_DICT
