#!/usr/bin/env python3
"""Python replica of port/src/rime/PinyinDict.cpp, run against the real payload.

Purpose: verify the C++ port's parsing offsets, binary search, beam search and
candidate ordering without a native Qt toolchain. Mirrors the C++ literally so a
disagreement points at a real bug in one of the two.
"""
import struct
import sys

MAGIC = b"PNPYDICT"
HEADER = 28
kBeam = 8
kMaxSegment = 10
kPieceTop = 24


def u32(b, o):
    return struct.unpack_from("<I", b, o)[0]


def u16(b, o):
    return struct.unpack_from("<H", b, o)[0]


def utf8_len(s):
    return sum(1 for c in s if (c & 0xC0) != 0x80)


class Dict:
    def __init__(self, path):
        with open(path, "rb") as f:
            self.data = f.read()
        d = self.data
        assert d[:8] == MAGIC, "magic mismatch: %r" % d[:8]
        ver = u32(d, 8)
        assert ver == 2, "version %d" % ver
        self.n_words = u32(d, 12)
        self.n_syll = u32(d, 16)
        self.seg_cost = u32(d, 20)
        self.len_cost = u32(d, 24)

        cur = HEADER
        self.syll_off = cur
        cur += (self.n_syll + 1) * 4
        self.key_off = cur
        cur += (self.n_words + 1) * 4
        self.word_off = cur
        cur += (self.n_words + 1) * 4

        syll_bytes = u32(d, self.syll_off + self.n_syll * 4)
        key_bytes = u32(d, self.key_off + self.n_words * 4)
        word_bytes = u32(d, self.word_off + self.n_words * 4)

        self.syll_blob = cur
        cur += syll_bytes
        self.key_blob = cur
        cur += key_bytes
        self.word_blob = cur
        cur += word_bytes
        self.freq = cur

        expected = self.freq + self.n_words * 2
        assert expected <= len(d), "corrupt: expected %d got %d" % (expected, len(d))
        self.expected = expected

    def _slice(self, table, blob, i):
        a = u32(self.data, table + i * 4)
        b = u32(self.data, table + (i + 1) * 4)
        if b <= a:
            return b""
        return self.data[blob + a : blob + b]

    def key_at(self, i):
        return self._slice(self.key_off, self.key_blob, i)

    def word_at(self, i):
        return self._slice(self.word_off, self.word_blob, i)

    def freq_at(self, i):
        return u16(self.data, self.freq + i * 2)

    def lower_bound(self, prefix):
        lo, hi = 0, self.n_words
        n = len(prefix)
        while lo < hi:
            mid = lo + (hi - lo) // 2
            key = self.key_at(mid)
            cl = min(len(key), n)
            cmpv = (key[:cl] > prefix[:cl]) - (key[:cl] < prefix[:cl]) if cl else 0
            if cmpv < 0 or (cmpv == 0 and len(key) < n):
                lo = mid + 1
            else:
                hi = mid
        return lo

    def prefix_range(self, prefix):
        start = self.lower_bound(prefix)
        n = len(prefix)
        stop = start
        while stop < self.n_words:
            k = self.key_at(stop)
            if len(k) < n or k[:n] != prefix:
                break
            stop += 1
        return start, stop

    def prefix_matches(self, key, mx):
        begin, end = self.prefix_range(key)
        hits = []
        for i in range(begin, end):
            w = self.word_at(i)
            if not w:
                continue
            hits.append((self.freq_at(i), w, self.key_at(i)))
        hits.sort(key=lambda t: -t[0])
        return [{"word": w.decode(), "key": k.decode(), "freq": f, "source": "prefix"} for f, w, k in hits[:mx]]

    def segmentations(self, key, mx):
        n = len(key)
        if n < 2 or n > 64:
            return []
        pool = [{"score": 0.0, "prev": -1, "word": b"", "sig": 0}]
        dp = [[] for _ in range(n + 1)]
        dp[0].append(0)

        for pos in range(n):
            if not dp[pos]:
                continue
            limit = min(kMaxSegment, n - pos)
            hits = []
            for ln in range(1, limit + 1):
                piece = key[pos : pos + ln]
                begin = self.lower_bound(piece)
                piece_hits = []
                for i in range(begin, self.n_words):
                    k = self.key_at(i)
                    if k != piece:
                        break
                    w = self.word_at(i)
                    if w:
                        piece_hits.append((self.freq_at(i), w, k))
                if not piece_hits:
                    continue
                # Cap per piece: a common syllable has hundreds of homophones,
                # but only the most frequent can win a path. Aborting the whole
                # enumeration here used to kill longer pieces at this position.
                piece_hits.sort(key=lambda t: -t[0])
                hits.extend(piece_hits[:kPieceTop])
            if not hits:
                continue
            for f, w, k in hits:
                nxt = pos + len(k)
                if nxt > n:
                    continue
                gain = f - self.seg_cost - self.len_cost * utf8_len(w)
                multi = utf8_len(w) >= 2
                for idx in dp[pos]:
                    node = {
                        "score": pool[idx]["score"] + gain,
                        "prev": idx,
                        "word": w,
                        "sig": (pool[idx]["sig"] * 1315423911 + (hash_str(w) if multi else 0) + 1) if multi else pool[idx]["sig"],
                    }
                    pool.append(node)
                    dp[nxt].append(len(pool) - 1)
                bucket = dp[nxt]
                if len(bucket) > kBeam:
                    bucket.sort(key=lambda i: -pool[i]["score"])
                    kept, seen = [], set()
                    for i in bucket:
                        sig = pool[i]["sig"]
                        if sig != 0 and sig in seen:
                            continue
                        if sig != 0:
                            seen.add(sig)
                        kept.append(i)
                        if len(kept) >= kBeam:
                            break
                    dp[nxt] = kept

        finals = sorted(dp[n], key=lambda i: -pool[i]["score"])
        out = []
        emitted = 0
        accepted = set()
        floor = pool[finals[0]]["score"] - self.seg_cost * 0.5 if finals else 0.0
        for i in finals:
            if emitted >= kBeam or pool[i]["score"] < floor:
                break
            word = b""
            sig = ""
            cur, guard = i, 0
            while cur >= 0 and guard < 64:
                node = pool[cur]
                if node["prev"] < 0:
                    break
                if utf8_len(node["word"]) >= 2:
                    sig = node["word"].decode() + "/" + sig
                word = node["word"] + word
                cur = node["prev"]
                guard += 1
            if not word:
                continue
            w = word.decode()
            if any(x["word"] == w for x in out):
                continue
            if sig:
                if sig in accepted:
                    continue
                accepted.add(sig)
            out.append(
                {
                    "word": w,
                    "key": key.decode(),
                    "freq": int(max(0.0, min(65535.0, pool[i]["score"]))),
                    "source": "segment",
                }
            )
            emitted += 1
            if len(out) >= mx:
                break
        return out

    def candidates(self, raw, mx=0):
        lowered = "".join(c for c in raw.lower() if "a" <= c <= "z")
        if not lowered:
            return []
        key = lowered.encode()
        limit = mx if mx > 0 else 40
        quota = max(1, limit * 3 // 4)
        seen, out = set(), []

        def take(src, q):
            added = 0
            for it in src:
                if added >= q:
                    break
                if not it["word"] or it["word"] in seen:
                    continue
                seen.add(it["word"])
                out.append(it)
                added += 1

        pre = self.prefix_matches(key, limit)
        take(pre, quota)
        segs = self.segmentations(key, limit)
        take(segs, limit - len(out))
        if len(out) < limit:
            take(pre, limit - len(out))
        return out


def hash_str(b):
    # Qt's qHash(QString) is seed-dependent; only stability within a run matters
    # for the signature, so a plain byte hash is an equivalent stand-in.
    h = 0
    for ch in b:
        h = (h * 31 + ch) & 0xFFFFFFFFFFFFFFFF
    return h


def main():
    path = sys.argv[1] if len(sys.argv) > 1 else "resource/share/pinyin.dict"
    d = Dict(path)
    print("words=%d syllables=%d segCost=%d lenCost=%d payload=%d expected=%d"
          % (d.n_words, d.n_syll, d.seg_cost, d.len_cost, len(d.data), d.expected))
    assert d.expected == len(d.data), "header walk disagrees with file size"

    for probe in ("wo", "nihao", "woxihuanni", "zhongguo", "xian", "beijingdaxue"):
        cands = d.candidates(probe)
        print("\n%s -> %d" % (probe, len(cands)))
        for c in cands[:10]:
            print("   %-10s %-8s %5d %s" % (c["word"], c["key"], c["freq"], c["source"]))

    # Prefix range must be a contiguous block of the sorted key table.
    for probe in (b"wo", b"ni", b"zhong"):
        a, b = d.prefix_range(probe)
        assert all(d.key_at(i).startswith(probe) for i in range(a, b)), probe
        print("\nrange %s = [%d,%d) all match" % (probe.decode(), a, b))

    # lowerBound must be the first index >= prefix.
    for probe in (b"a", b"wo", b"zzzz", b"woaini"):
        i = d.lower_bound(probe)
        ok = i == 0 or d.key_at(i - 1) < probe
        ok = ok and (i >= d.n_words or d.key_at(i) >= probe)
        assert ok, (probe, i)
    print("\nlowerBound ordering OK")


main()
