// SPDX-License-Identifier: GPL-3.0-only
/*
 * Copyright (C) 2022-present, PenUniverse.
 * This file is part of the PenMods open source project.
 */

#include "PinyinDict.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <QVariantMap>

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <queue>
#include <vector>

namespace mod::rime {

// The generated translation unit provides strong definitions when the platform
// embeds the payload. These weak ones keep the unit tests and the builds that
// ship no dictionary linkable.
__attribute__((weak)) const unsigned char* pinyinDictData() { return nullptr; }
__attribute__((weak)) qint64               pinyinDictSize() { return 0; }

namespace {

constexpr char    kMagic[8]   = {'P', 'N', 'P', 'Y', 'D', 'I', 'C', 'T'};
constexpr quint32 kVersion    = 2;
// magic(8) + version/nWords/nSyllables/segCost/lenCost (5 * 4 bytes)
constexpr int kHeaderBytes = 28;

quint32 readU32(const unsigned char* p) {
    return static_cast<quint32>(p[0]) | (static_cast<quint32>(p[1]) << 8) | (static_cast<quint32>(p[2]) << 16) |
           (static_cast<quint32>(p[3]) << 24);
}

quint16 readU16(const unsigned char* p) {
    return static_cast<quint16>(p[0]) | (static_cast<quint16>(p[1]) << 8);
}

struct Hit {
    QByteArray word;
    QByteArray key;
    quint16    freq = 0;
};

/// Code point count, not byte count: a CJK character is three bytes, so using
/// the byte length would over-penalise long words in the segmentation score.
int utf8Length(const QByteArray& text) {
    int count = 0;
    for (char c : text) {
        if ((static_cast<unsigned char>(c) & 0xC0) != 0x80) ++count;
    }
    return count;
}

/// Keep the max most frequent hits. A heap avoids sorting a huge prefix range.
void keepTop(std::vector<Hit>* hits, int max) {
    if (max <= 0 || static_cast<int>(hits->size()) <= max) return;
    auto worse = [](const Hit& a, const Hit& b) { return a.freq > b.freq; };
    std::priority_queue<Hit, std::vector<Hit>, decltype(worse)> heap(worse);
    for (const Hit& hit : *hits) {
        if (static_cast<int>(heap.size()) < max) {
            heap.push(hit);
        } else if (hit.freq > heap.top().freq) {
            heap.pop();
            heap.push(hit);
        }
    }
    hits->clear();
    while (!heap.empty()) {
        hits->push_back(heap.top());
        heap.pop();
    }
    std::sort(hits->begin(), hits->end(), [](const Hit& a, const Hit& b) { return a.freq > b.freq; });
}

} // namespace

PinyinDict::~PinyinDict() {
    if (m_mapped && m_data) m_file.unmap(const_cast<unsigned char*>(m_data));
}

QString PinyinDict::normalizeKey(const QString& key) {
    QString lowered = key.toLower();
    lowered.remove(QRegularExpression(QStringLiteral("[^a-z]")));
    return lowered;
}

bool PinyinDict::mapFile(const QString& path) {
    // Always reopen: a previous loose-file attempt may have left a different
    // file open, and mapping it again would silently load the wrong dictionary.
    m_file.close();
    m_file.setFileName(path);
    if (!m_file.open(QIODevice::ReadOnly)) {
        m_error = QStringLiteral("无法打开 %1: %2").arg(path, m_file.errorString());
        return false;
    }
    m_size     = m_file.size();
    m_data     = m_file.map(0, m_size);
    m_mapped   = m_data != nullptr;
    const bool ok = adopt(m_data, m_size, path);
    if (!ok) {
        if (m_mapped && m_data) m_file.unmap(const_cast<unsigned char*>(m_data));
        m_mapped = false;
        m_data   = nullptr;
        m_size   = 0;
        m_file.close();
    }
    return ok;
}

bool PinyinDict::adopt(const unsigned char* data, qint64 size, const QString& source) {
    if (!data || size < kHeaderBytes) {
        m_error = QStringLiteral("词典文件太小: %1 字节").arg(size);
        return false;
    }
    if (std::memcmp(data, kMagic, sizeof(kMagic)) != 0) {
        m_error = QStringLiteral("词典魔数不匹配: %1").arg(source);
        return false;
    }
    const quint32 version = readU32(data + 8);
    if (version != kVersion) {
        m_error = QStringLiteral("词典版本 %1 不受支持").arg(version);
        return false;
    }
    m_wordCount     = readU32(data + 12);
    m_syllableCount = readU32(data + 16);
    m_segCost       = static_cast<int>(readU32(data + 20));
    m_lenCost       = static_cast<int>(readU32(data + 24));

    qint64 cursor    = kHeaderBytes;
    m_syllableOffsets = cursor;
    cursor += (static_cast<qint64>(m_syllableCount) + 1) * 4;
    m_keyOffsets = cursor;
    cursor += (static_cast<qint64>(m_wordCount) + 1) * 4;
    m_wordOffsets = cursor;
    cursor += (static_cast<qint64>(m_wordCount) + 1) * 4;

    const quint32 syllableBytes = readU32(data + m_syllableOffsets + static_cast<qint64>(m_syllableCount) * 4);
    const quint32 keyBytes      = readU32(data + m_keyOffsets + static_cast<qint64>(m_wordCount) * 4);
    const quint32 wordBytes     = readU32(data + m_wordOffsets + static_cast<qint64>(m_wordCount) * 4);

    m_syllableBlob = cursor;
    cursor += syllableBytes;
    m_keyBlob = cursor;
    cursor += keyBytes;
    m_wordBlob = cursor;
    cursor += wordBytes;
    m_freqTable = cursor;

    const qint64 expected = m_freqTable + static_cast<qint64>(m_wordCount) * 2;
    if (m_wordCount == 0 || expected > size) {
        m_error = QStringLiteral("词典结构损坏（期望 %1 字节，实际 %2）").arg(expected).arg(size);
        return false;
    }

    m_data   = data;
    m_size   = size;
    m_source = source;
    m_error.clear();
    return true;
}

bool PinyinDict::load(const QString& path) {
    if (m_data) return true;
    m_error.clear();
    if (!QFileInfo::exists(path)) {
        m_error = QStringLiteral("找不到词典 %1").arg(path);
        return false;
    }
    return mapFile(path);
}

bool PinyinDict::load() {
    if (m_data) return true;
    m_error.clear();

    // A loose file wins so the dictionary stays replaceable without rebuilding
    // the library; the embedded payload is the normal case on YDP03X.
    const QString override = qEnvironmentVariable("PENMODS_PINYIN_DICT");
    QStringList   loose;
    if (!override.isEmpty()) loose << override;
    loose << QStringLiteral("/userdisk/PenMods/share/pinyin.dict")
          << QStringLiteral("/userdata/PenMods/share/pinyin.dict");
    if (auto* app = QCoreApplication::instance()) {
        loose << app->applicationDirPath() + QStringLiteral("/share/pinyin.dict");
    }
    for (const QString& path : loose) {
        if (!QFileInfo::exists(path)) continue;
        if (load(path)) return true;
        // Keep the reason but let the embedded payload have a turn.
    }

    const unsigned char* embedded = pinyinDictData();
    const qint64         embeddedSize = pinyinDictSize();
    if (embedded && embeddedSize > 0) {
        if (adopt(embedded, embeddedSize, QStringLiteral("built-in"))) return true;
        return false;
    }
    if (m_error.isEmpty()) m_error = QStringLiteral("没有内置拼音词典，也没有找到 loose 词典");
    return false;
}

QByteArray PinyinDict::keyAt(quint32 index) const {
    if (!m_data || index >= m_wordCount) return QByteArray();
    const unsigned char* table = m_data + m_keyOffsets;
    const quint32        begin = readU32(table + index * 4);
    const quint32        end   = readU32(table + (index + 1) * 4);
    if (end <= begin) return QByteArray();
    return QByteArray(reinterpret_cast<const char*>(m_data + m_keyBlob + begin), static_cast<int>(end - begin));
}

QByteArray PinyinDict::wordAt(quint32 index) const {
    if (!m_data || index >= m_wordCount) return QByteArray();
    const unsigned char* table = m_data + m_wordOffsets;
    const quint32        begin = readU32(table + index * 4);
    const quint32        end   = readU32(table + (index + 1) * 4);
    if (end <= begin) return QByteArray();
    return QByteArray(reinterpret_cast<const char*>(m_data + m_wordBlob + begin), static_cast<int>(end - begin));
}

quint16 PinyinDict::freqAt(quint32 index) const {
    if (!m_data || index >= m_wordCount) return 0;
    return readU16(m_data + m_freqTable + index * 2);
}

quint32 PinyinDict::lowerBound(const QByteArray& prefix) const {
    quint32 lo = 0;
    quint32 hi = m_wordCount;
    const int n = prefix.size();
    while (lo < hi) {
        const quint32 mid    = lo + (hi - lo) / 2;
        const quint32 table  = static_cast<quint32>(m_keyOffsets);
        const quint32 begin  = readU32(m_data + table + mid * 4);
        const quint32 end    = readU32(m_data + table + (mid + 1) * 4);
        const quint32 len    = end - begin;
        const quint32 cmpLen = std::min<quint32>(len, static_cast<quint32>(n));
        const int     cmp    = cmpLen > 0 ? std::memcmp(m_data + m_keyBlob + begin, prefix.constData(), cmpLen) : 0;
        if (cmp < 0 || (cmp == 0 && len < static_cast<quint32>(n))) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo;
}

void PinyinDict::prefixRange(const QByteArray& prefix, quint32* begin, quint32* end) const {
    const quint32 start = lowerBound(prefix);
    const int     n     = prefix.size();
    quint32       stop  = start;
    while (stop < m_wordCount) {
        const QByteArray key = keyAt(stop);
        if (key.size() < n || std::memcmp(key.constData(), prefix.constData(), n) != 0) break;
        ++stop;
    }
    *begin = start;
    *end   = stop;
}

void PinyinDict::appendPrefixMatches(const QByteArray& key, int max, QVariantList* out) const {
    quint32 begin = 0;
    quint32 end   = 0;
    prefixRange(key, &begin, &end);
    if (end == begin) return;

    std::vector<Hit> hits;
    hits.reserve(static_cast<size_t>(std::min<quint32>(end - begin, 8192)));
    for (quint32 i = begin; i < end; ++i) {
        Hit hit;
        hit.word = wordAt(i);
        if (hit.word.isEmpty()) continue;
        hit.key  = keyAt(i);
        hit.freq = freqAt(i);
        hits.push_back(std::move(hit));
    }
    keepTop(&hits, max);

    for (const Hit& hit : hits) {
        QVariantMap item;
        item.insert(QStringLiteral("word"), QString::fromUtf8(hit.word));
        item.insert(QStringLiteral("key"), QString::fromUtf8(hit.key));
        item.insert(QStringLiteral("freq"), static_cast<int>(hit.freq));
        item.insert(QStringLiteral("source"), QStringLiteral("prefix"));
        out->append(item);
        if (out->size() >= max) return;
    }
}

// Whole-key segmentation: split "woxihuanni" into 我/喜欢/你, scoring each piece
// by its frequency and penalising long words, keeping the best few paths with a
// beam search.
void PinyinDict::appendSegmentations(const QByteArray& key, int max, QVariantList* out) const {
    const int n = key.size();
    if (n < 2 || n > 64) return;

    struct Node {
        double     score = 0.0;
        int        prev  = -1;
        QByteArray word;
        // Hash over this split's multi-character words; swapping one character
        // for a homophone keeps the hash, so those variants collapse together.
        quint64 sig = 0;
    };
    constexpr int kBeam       = 8;
    constexpr int kMaxSegment = 10;
    // Homophones per piece kept for the beam. Only the most frequent ones can
    // win, and an unbounded piece would let one common syllable flood the beam.
    constexpr int kPieceTop = 24;

    std::vector<Node>                pool;
    std::vector<std::vector<int>>    dp(static_cast<size_t>(n) + 1);
    pool.push_back(Node{0.0, -1, QByteArray(), 0});
    dp[0].push_back(0);

    for (int pos = 0; pos < n; ++pos) {
        if (dp[static_cast<size_t>(pos)].empty()) continue;
        const int        limit = std::min(kMaxSegment, n - pos);
        std::vector<Hit> hits;
        // Enumerate every prefix of the rest, i.e. every dictionary key that
        // could start here, with one exact lookup each.
        for (int len = 1; len <= limit; ++len) {
            const QByteArray piece = key.mid(pos, len);
            const quint32    begin = lowerBound(piece);
            std::vector<Hit> pieceHits;
            for (quint32 i = begin; i < m_wordCount; ++i) {
                const QByteArray k = keyAt(i);
                if (k != piece) break;
                Hit hit;
                hit.key  = k;
                hit.word = wordAt(i);
                hit.freq = freqAt(i);
                if (!hit.word.isEmpty()) pieceHits.push_back(std::move(hit));
            }
            if (pieceHits.empty()) continue;
            // A common syllable owns hundreds of homophones ("yi" has 934), but
            // only the most frequent ones can win a path. Cap per piece rather
            // than aborting the enumeration: breaking out here used to stop
            // longer pieces at the same position, so keys like "pinyinzhichi"
            // produced no candidates at all.
            keepTop(&pieceHits, kPieceTop);
            hits.insert(hits.end(), pieceHits.begin(), pieceHits.end());
        }
        if (hits.empty()) continue;

        for (const Hit& hit : hits) {
            const int next = pos + hit.key.size();
            if (next > n) continue;
            // Same scale as tools/build_pinyin_dict.py: a piece contributes
            // log P(word), i.e. freq - segCost (segCost = scale * log(total)),
            // minus a per-character length penalty. Without the segCost term
            // splitting into more short words would score higher and the
            // candidate strip would fill up with fragments.
            const double gain = static_cast<double>(hit.freq) - static_cast<double>(m_segCost) -
                                static_cast<double>(m_lenCost) * utf8Length(hit.word);
            const bool multiChar = utf8Length(hit.word) >= 2;
            for (int index : dp[static_cast<size_t>(pos)]) {
                Node node;
                node.score = pool[static_cast<size_t>(index)].score + gain;
                node.prev  = index;
                node.word  = hit.word;
                // Only multi-character words join the signature, so 我喜欢你 and
                // 我喜欢呢 end up with the same one.
                const quint64 wordHash = multiChar ? qHash(QString::fromUtf8(hit.word)) : 0;
                node.sig               = multiChar
                                             ? (pool[static_cast<size_t>(index)].sig * 1315423911ULL + wordHash + 1)
                                             : pool[static_cast<size_t>(index)].sig;
                pool.push_back(node);
                auto& bucket = dp[static_cast<size_t>(next)];
                bucket.push_back(static_cast<int>(pool.size()) - 1);
            }
            // Truncate by signature: keep only the highest scoring path per
            // signature, otherwise all eight beam slots hold "我喜欢X" and the
            // other splits (我/喜欢/你) never survive.
            auto& bucket = dp[static_cast<size_t>(next)];
            if (static_cast<int>(bucket.size()) > kBeam) {
                std::sort(bucket.begin(), bucket.end(), [&pool](int a, int b) {
                    return pool[static_cast<size_t>(a)].score > pool[static_cast<size_t>(b)].score;
                });
                std::vector<int> kept;
                QSet<quint64>    seen;
                for (int index : bucket) {
                    const quint64 sig = pool[static_cast<size_t>(index)].sig;
                    if (sig != 0 && seen.contains(sig)) continue;
                    if (sig != 0) seen.insert(sig);
                    kept.push_back(index);
                    if (static_cast<int>(kept.size()) >= kBeam) break;
                }
                bucket.swap(kept);
            }
        }
    }

    auto& finals = dp[static_cast<size_t>(n)];
    std::sort(finals.begin(), finals.end(), [&pool](int a, int b) {
        return pool[static_cast<size_t>(a)].score > pool[static_cast<size_t>(b)].score;
    });

    int emitted = 0;
    // Multi-character combinations already accepted. Replacing a single
    // character with a homophone (我喜欢你 / 我喜欢呢) adds no information, while a
    // different multi-character word (今天天气 / 今天天启) does.
    QSet<QString> acceptedSignatures;
    // Drop paths far below the best one (窝气还你 for "woxihuanni"): half a
    // segCost away is not the same order of magnitude.
    const double floorScore =
            finals.empty() ? 0.0 : pool[static_cast<size_t>(finals.front())].score - m_segCost * 0.5;
    for (int index : finals) {
        if (emitted >= kBeam) break;
        if (pool[static_cast<size_t>(index)].score < floorScore) break;
        QByteArray word;
        QString    signature;
        int        cursor = index;
        int        guard  = 0;
        while (cursor >= 0 && guard++ < 64) {
            const Node& node = pool[static_cast<size_t>(cursor)];
            if (node.prev < 0) break;
            if (utf8Length(node.word) >= 2) signature.prepend(QString::fromUtf8(node.word) + QLatin1Char('/'));
            word.prepend(node.word);
            cursor = node.prev;
        }
        if (word.isEmpty()) continue;
        bool duplicate = false;
        for (const QVariant& existing : *out) {
            if (existing.toMap().value(QStringLiteral("word")).toString() == QString::fromUtf8(word)) {
                duplicate = true;
                break;
            }
        }
        if (duplicate) continue;
        if (!signature.isEmpty()) {
            if (acceptedSignatures.contains(signature)) continue;
            acceptedSignatures.insert(signature);
        }
        QVariantMap item;
        item.insert(QStringLiteral("word"), QString::fromUtf8(word));
        item.insert(QStringLiteral("key"), QString::fromUtf8(key));
        // freq is only a reference value for QML / the command line: clamp the
        // segmentation total back into 0..65535.
        item.insert(QStringLiteral("freq"),
                    static_cast<int>(std::max(
                            0.0, std::min(65535.0, pool[static_cast<size_t>(index)].score))));
        item.insert(QStringLiteral("source"), QStringLiteral("segment"));
        out->append(item);
        ++emitted;
        if (out->size() >= max) return;
    }
}

QVariantList PinyinDict::candidates(const QString& rawKey, int max) const {
    QVariantList out;
    if (!m_data) return out;
    const QString lowered = normalizeKey(rawKey);
    if (lowered.isEmpty()) return out;
    const QByteArray key   = lowered.toUtf8();
    const int        limit = max > 0 ? max : 40;

    // Prefix matches get limit entries but only ever fill the first 3/4: the
    // rest of the slots must stay free for whole-key segmentations, otherwise
    // the most common prefix words push out every sentence-length candidate.
    const int prefixQuota = std::max(1, limit * 3 / 4);

    QSet<QString> seen;
    auto          take = [&out, &seen, limit](const QVariantList& src, int quota) {
        int added = 0;
        for (const QVariant& item : src) {
            if (added >= quota) break;
            const QString word = item.toMap().value(QStringLiteral("word")).toString();
            if (word.isEmpty() || seen.contains(word)) continue;
            seen.insert(word);
            out.append(item);
            ++added;
        }
    };

    QVariantList prefixHits;
    appendPrefixMatches(key, limit, &prefixHits);
    take(prefixHits, prefixQuota);

    QVariantList segments;
    appendSegmentations(key, limit, &segments);
    take(segments, limit - out.size());

    // Fill any slots still free with the remaining prefix matches.
    if (out.size() < limit) take(prefixHits, limit - out.size());
    return out;
}

namespace {
// Holds the process-wide dictionary. Kept in a wrapper because PinyinDict is
// neither copyable nor movable; a function-local static of this type still gets
// C++11's thread-safe initialisation.
struct SharedDict {
    PinyinDict dict;

    SharedDict() {
        if (!dict.load()) {
            spdlog::warn("Pinyin dictionary unavailable: {}", dict.error().toStdString());
        } else {
            spdlog::info(
                "Pinyin dictionary loaded from {} ({} words)",
                dict.source().toStdString(),
                dict.wordCount()
            );
        }
    }
};
} // namespace

const PinyinDict& sharedPinyinDict() {
    static const SharedDict shared;
    return shared.dict;
}

} // namespace mod::rime
