// SPDX-License-Identifier: GPL-3.0-only
/*
 * Copyright (C) 2022-present, PenUniverse.
 * This file is part of the PenMods open source project.
 */

#pragma once

#include <QByteArray>
#include <QFile>
#include <QString>
#include <QVariantList>

namespace mod::rime {

/// Implemented by the configuration-time generated translation unit that pulls
/// the dictionary into .rodata. The weak definitions in PinyinDict.cpp keep the
/// unit tests and the YDP02X build linkable without the payload.
const unsigned char* pinyinDictData();
qint64               pinyinDictSize();

/// Read-only view of the all-pinyin dictionary (PNPYDICT v2).
///
/// The payload lives in libPenMods.so's .rodata, so loading costs nothing and
/// nothing has to be deployed next to the library. A loose pinyin.dict in the
/// state directory is still honoured, which keeps the dictionary replaceable
/// during development.
class PinyinDict {
public:
    PinyinDict() = default;
    ~PinyinDict();

    PinyinDict(const PinyinDict&)            = delete;
    PinyinDict& operator=(const PinyinDict&) = delete;

    /// Load the built-in payload, falling back to a loose pinyin.dict.
    bool load();

    /// Load an explicit file (memory-mapped). Fails when the file is missing or
    /// its header does not describe the expected layout.
    bool load(const QString& path);

    bool    isLoaded() const { return m_data != nullptr; }
    QString error() const { return m_error; }
    /// "built-in", or the path the dictionary was mapped from.
    QString source() const { return m_source; }
    int     wordCount() const { return static_cast<int>(m_wordCount); }

    /// Candidates for a raw pinyin key: complete prefix matches first, then
    /// whole-key segmentations. Each entry is
    /// {word, key, freq, source} with source "prefix" or "segment".
    QVariantList candidates(const QString& key, int max) const;

    /// Lower-cased key with every character outside a-z removed.
    static QString normalizeKey(const QString& key);

private:
    bool adopt(const unsigned char* data, qint64 size, const QString& source);
    bool mapFile(const QString& path);

    QByteArray keyAt(quint32 index) const;
    QByteArray wordAt(quint32 index) const;
    quint16    freqAt(quint32 index) const;
    quint32    lowerBound(const QByteArray& prefix) const;
    void       prefixRange(const QByteArray& prefix, quint32* begin, quint32* end) const;

    void appendPrefixMatches(const QByteArray& key, int max, QVariantList* out) const;
    void appendSegmentations(const QByteArray& key, int max, QVariantList* out) const;

    QFile                m_file;
    const unsigned char* m_data   = nullptr;
    qint64               m_size   = 0;
    bool                 m_mapped = false;
    QString              m_source;
    QString              m_error;

    quint32 m_wordCount     = 0;
    quint32 m_syllableCount = 0;
    // Segment scoring weights, on the same scale as the word frequencies
    // (written into the header by tools/build_pinyin_dict.py).
    int m_segCost = 0;
    int m_lenCost = 0;

    qint64 m_syllableOffsets = 0;
    qint64 m_keyOffsets      = 0;
    qint64 m_wordOffsets     = 0;
    qint64 m_syllableBlob    = 0;
    qint64 m_keyBlob         = 0;
    qint64 m_wordBlob        = 0;
    qint64 m_freqTable       = 0;
};

/// Process-wide dictionary, loaded on first use. The payload is immutable once
/// parsed, so every editor shares the one instance.
const PinyinDict& sharedPinyinDict();

} // namespace mod::rime
