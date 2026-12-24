#include "core/TrueType.h"

#include <QMap>
#include <QVector>

#include <algorithm>
#include <cstring>

namespace yeria::ttf {

namespace {

quint16 u16(const QByteArray& d, int o) { return o + 2 <= d.size() ? quint16((uchar(d[o]) << 8) | uchar(d[o + 1])) : 0; }
qint16 s16(const QByteArray& d, int o) { return qint16(u16(d, o)); }
quint32 u32(const QByteArray& d, int o) { return (quint32(u16(d, o)) << 16) | u16(d, o + 2); }

void put16(QByteArray& d, int o, quint16 v) {
    d[o] = char(v >> 8);
    d[o + 1] = char(v & 0xFF);
}
void put32(QByteArray& d, int o, quint32 v) {
    put16(d, o, quint16(v >> 16));
    put16(d, o + 2, quint16(v & 0xFFFF));
}

struct Table {
    quint32 offset = 0, length = 0;
};

QMap<QByteArray, Table> tables(const QByteArray& d) {
    QMap<QByteArray, Table> t;
    const int n = u16(d, 4);
    for (int i = 0; i < n; ++i) {
        const int rec = 12 + i * 16;
        if (rec + 16 > d.size()) break;
        Table tb;
        tb.offset = u32(d, rec + 8);
        tb.length = u32(d, rec + 12);
        if (quint64(tb.offset) + tb.length <= quint64(d.size())) t.insert(d.mid(rec, 4), tb);
    }
    return t;
}

void readCmap4(const QByteArray& d, int sub, QHash<uint, int>& out) {
    const int segX2 = u16(d, sub + 6);
    const int ends = sub + 14, starts = ends + segX2 + 2, deltas = starts + segX2, ranges = deltas + segX2;
    for (int s = 0; s < segX2 / 2; ++s) {
        const uint end = u16(d, ends + s * 2), start = u16(d, starts + s * 2);
        const qint16 delta = s16(d, deltas + s * 2);
        const int ro = u16(d, ranges + s * 2);
        if (start > end || end == 0xFFFF && start == 0xFFFF) continue;
        for (uint c = start; c <= end && c != 0xFFFF; ++c) {
            int g;
            if (ro == 0) g = (c + delta) & 0xFFFF;
            else {
                const int at = ranges + s * 2 + ro + int(c - start) * 2;
                g = u16(d, at);
                if (g) g = (g + delta) & 0xFFFF;
            }
            if (g) out.insert(c, g);
        }
    }
}

void readCmap12(const QByteArray& d, int sub, QHash<uint, int>& out) {
    const quint32 groups = u32(d, sub + 12);
    for (quint32 i = 0; i < groups && i < 100000; ++i) {
        const int g = sub + 16 + int(i) * 12;
        const quint32 start = u32(d, g), end = u32(d, g + 4), glyph = u32(d, g + 8);
        for (quint32 c = start; c <= end && c - start < 70000; ++c) out.insert(c, int(glyph + (c - start)));
    }
}

}  // namespace

int Font::glyphFor(uint u) const { return cmap.value(u, 0); }

int Font::advance(int glyph) const {
    if (advances.isEmpty()) return 0;
    return glyph >= 0 && glyph < advances.size() ? advances[glyph] : advances.last();
}

Font parse(const QByteArray& data) {
    Font f;
    f.data = data;
    if (data.size() < 12) return f;
    const quint32 tag = u32(data, 0);
    if (tag != 0x00010000 && tag != 0x74727565 /* 'true' */) return f;  // TrueType outlines only
    const auto t = tables(data);
    if (!t.contains("head") || !t.contains("hhea") || !t.contains("hmtx") || !t.contains("maxp") || !t.contains("cmap") || !t.contains("glyf") ||
        !t.contains("loca"))
        return f;
    const int head = int(t["head"].offset);
    f.unitsPerEm = u16(data, head + 18);
    f.xMin = s16(data, head + 36);
    f.yMin = s16(data, head + 38);
    f.xMax = s16(data, head + 40);
    f.yMax = s16(data, head + 42);
    const int hhea = int(t["hhea"].offset);
    f.ascent = s16(data, hhea + 4);
    f.descent = s16(data, hhea + 6);
    const int nMetrics = u16(data, hhea + 34);
    f.numGlyphs = u16(data, int(t["maxp"].offset) + 4);
    const int hmtx = int(t["hmtx"].offset);
    for (int i = 0; i < nMetrics && i < f.numGlyphs; ++i) f.advances << u16(data, hmtx + i * 4);
    if (t.contains("OS/2")) {
        const int os2 = int(t["OS/2"].offset);
        const int version = u16(data, os2);
        f.right = fontRight(quint16(u16(data, os2 + 8)));
        f.ascent = s16(data, os2 + 68);
        f.descent = s16(data, os2 + 70);
        f.capHeight = version >= 2 ? s16(data, os2 + 88) : int(f.ascent * 0.7);
    }
    if (f.capHeight <= 0) f.capHeight = int(f.ascent * 0.7);
    if (t.contains("post")) {
        const int post = int(t["post"].offset);
        f.italicAngle = s16(data, post + 4) + u16(data, post + 6) / 65536.0;
        f.fixedPitch = u32(data, post + 12) != 0;
    }
    if (t.contains("name")) {  // the PostScript name (name id 6)
        const int nm = int(t["name"].offset);
        const int count = u16(data, nm + 2), strings = nm + u16(data, nm + 4);
        for (int i = 0; i < count; ++i) {
            const int r = nm + 6 + i * 12;
            const int id = u16(data, r + 6);
            if (id != 6 && id != 1) continue;
            const int platform = u16(data, r), len = u16(data, r + 8), off = strings + u16(data, r + 10);
            if (off + len > data.size()) continue;
            QString& target = id == 6 ? f.postScriptName : f.familyName;
            if (platform == 3) {
                const int lang = u16(data, r + 4);
                if (!target.isEmpty() && lang != 0x409) continue;  // English (US) first
                QString s;
                for (int k = 0; k + 1 < len; k += 2) s += QChar(u16(data, off + k));
                target = s;
            } else if (platform == 1 && target.isEmpty()) {
                target = QString::fromLatin1(data.mid(off, len));
            }
        }
    }
    // cmap: Unicode (3,1) or (3,10); else symbol (3,0)
    const int cmap = int(t["cmap"].offset);
    const int n = u16(data, cmap + 2);
    int uni = -1, uni32 = -1, sym = -1;
    for (int i = 0; i < n; ++i) {
        const int r = cmap + 4 + i * 8;
        const int platform = u16(data, r), enc = u16(data, r + 2);
        const int sub = cmap + int(u32(data, r + 4));
        const int format = u16(data, sub);
        if (platform == 3 && enc == 1 && format == 4) uni = sub;
        else if (platform == 3 && enc == 10 && format == 12) uni32 = sub;
        else if (platform == 3 && enc == 0 && format == 4) sym = sub;
    }
    if (uni32 >= 0) readCmap12(data, uni32, f.cmap);
    else if (uni >= 0) readCmap4(data, uni, f.cmap);
    else if (sym >= 0) {
        readCmap4(data, sym, f.cmap);
        f.symbolic = true;
    }
    f.valid = !f.cmap.isEmpty() && !f.advances.isEmpty() && f.unitsPerEm > 0;
    return f;
}

QByteArray subset(const Font& font, QSet<int> keep, bool renumber) {
    if (font.right == FontRight::WholeOnly) return font.data;  // (its maker allows only the whole font)
    const QByteArray& d = font.data;
    const auto t = tables(d);
    const int head = int(t["head"].offset);
    const bool longLoca = s16(d, head + 50) == 1;
    const int loca = int(t["loca"].offset), glyf = int(t["glyf"].offset);
    const int n = font.numGlyphs;
    auto glyphRange = [&](int g, quint32* start, quint32* end) {
        if (longLoca) {
            *start = u32(d, loca + g * 4);
            *end = u32(d, loca + (g + 1) * 4);
        } else {
            *start = quint32(u16(d, loca + g * 2)) * 2;
            *end = quint32(u16(d, loca + (g + 1) * 2)) * 2;
        }
    };
    keep.insert(0);  // .notdef
    // composite glyphs need their parts
    QVector<int> todo(keep.begin(), keep.end());
    while (!todo.isEmpty()) {
        const int g = todo.takeLast();
        if (g < 0 || g >= n) continue;
        quint32 s, e;
        glyphRange(g, &s, &e);
        if (e <= s || s16(d, glyf + int(s)) >= 0) continue;  // simple glyph
        int p = glyf + int(s) + 10;
        for (int guard = 0; guard < 64; ++guard) {
            const quint16 flags = u16(d, p), part = u16(d, p + 2);
            if (!keep.contains(part)) {
                keep.insert(part);
                todo.push_back(part);
            }
            p += 4 + ((flags & 1) ? 4 : 2);
            if (flags & 8) p += 2;
            else if (flags & 0x40) p += 4;
            else if (flags & 0x80) p += 8;
            if (!(flags & 0x20)) break;
        }
    }
    // the glyphs to write: all (the unused ones empty) or, renumbered, only the kept ones
    QVector<int> order;
    QHash<int, int> newId;
    if (renumber) {
        order = QVector<int>(keep.begin(), keep.end());
        order.erase(std::remove_if(order.begin(), order.end(), [&](int g) { return g < 0 || g >= n; }), order.end());
        std::sort(order.begin(), order.end());  // 0 (.notdef) stays first
        for (int i = 0; i < order.size(); ++i) newId.insert(order[i], i);
    } else {
        for (int g = 0; g < n; ++g) order << g;
    }
    auto gid = [&](int g) { return renumber ? newId.value(g, 0) : g; };
    const int count = int(order.size());
    // the new glyf and loca (long)
    QByteArray newGlyf, newLoca;
    newLoca.resize((count + 1) * 4);
    for (int i = 0; i < count; ++i) {
        const int g = order[i];
        put32(newLoca, i * 4, quint32(newGlyf.size()));
        if (!keep.contains(g)) continue;
        quint32 st, e;
        glyphRange(g, &st, &e);
        if (e <= st) continue;
        const int at = int(newGlyf.size());
        QByteArray one = d.mid(glyf + int(st), int(e - st));
        // without the hinting instructions (most of a hinted glyph's bytes; readers draw the
        // outlines without them just as well at any size on screen and in print)
        const int contours = s16(one, 0);
        if (contours >= 0 && one.size() >= 12 + contours * 2) {
            const int il = 10 + contours * 2;
            const int len = u16(one, il);
            if (len && il + 2 + len <= one.size()) {
                one.remove(il + 2, len);
                put16(one, il, 0);
            }
        }
        newGlyf += one;
        if (renumber && s16(newGlyf, at) < 0) {  // a composite glyph: its parts have new numbers
            int q = at + 10;
            for (int guard = 0; guard < 64 && q + 4 <= newGlyf.size(); ++guard) {
                const quint16 flags = u16(newGlyf, q);
                put16(newGlyf, q + 2, quint16(gid(u16(newGlyf, q + 2))));
                q += 4 + ((flags & 1) ? 4 : 2);
                if (flags & 8) q += 2;
                else if (flags & 0x40) q += 4;
                else if (flags & 0x80) q += 8;
                if (!(flags & 0x20)) break;
            }
        }
        while (newGlyf.size() % 4) newGlyf += char(0);
    }
    put32(newLoca, count * 4, quint32(newGlyf.size()));
    // the tables to write
    // (no "name": a PDF names the font itself, and the name table of a big font is large)
    static const QList<QByteArray> wanted{"OS/2", "cmap", "cvt ", "fpgm", "glyf", "head", "hhea", "hmtx", "loca", "maxp", "post", "prep"};
    QMap<QByteArray, QByteArray> out;
    for (const QByteArray& tag : wanted) {
        if (!t.contains(tag)) continue;
        if (tag == "glyf") out.insert(tag, newGlyf);
        else if (tag == "hmtx" && renumber) {
            // every glyph with its own advance and left side bearing
            const int hm = int(t["hmtx"].offset);
            const int nMetrics = u16(d, int(t["hhea"].offset) + 34);
            QByteArray h(count * 4, 0);
            for (int i = 0; i < count; ++i) {
                const int g = order[i];
                const int adv = u16(d, hm + std::min(g, nMetrics - 1) * 4);
                const int lsb = g < nMetrics ? u16(d, hm + g * 4 + 2) : u16(d, hm + nMetrics * 4 + (g - nMetrics) * 2);
                put16(h, i * 4, quint16(adv));
                put16(h, i * 4 + 2, quint16(lsb));
            }
            out.insert(tag, h);
        }
        else if (tag == "loca") out.insert(tag, newLoca);
        else out.insert(tag, d.mid(int(t[tag].offset), int(t[tag].length)));
    }
    // post: version 3 (no glyph names); cmap: only the kept letters (big fonts have thousands)
    if (out.contains("post") && out["post"].size() >= 32) {
        QByteArray p = out["post"].left(32);
        put32(p, 0, 0x00030000);
        out["post"] = p;
    }
    {
        QList<QPair<uint, int>> map;
        for (auto it = font.cmap.cbegin(); it != font.cmap.cend(); ++it)
            if (it.key() <= 0xFFFF && keep.contains(it.value())) map << qMakePair(it.key(), gid(it.value()));
        std::sort(map.begin(), map.end());
        // format 4, one segment per letter, then the closing 0xFFFF segment
        const int segs = int(map.size()) + 1;
        QByteArray sub(16 + segs * 8, 0);
        put16(sub, 0, 4);
        put16(sub, 2, quint16(sub.size()));
        put16(sub, 6, quint16(segs * 2));
        int es = 0;
        while ((2 << es) <= segs) ++es;
        put16(sub, 8, quint16((1 << es) * 2));
        put16(sub, 10, quint16(es));
        put16(sub, 12, quint16(segs * 2 - (1 << es) * 2));
        const int ends = 14, starts = ends + segs * 2 + 2, deltas = starts + segs * 2, ranges = deltas + segs * 2;
        for (int i = 0; i < segs; ++i) {
            const uint c = i < map.size() ? map[i].first : 0xFFFF;
            const int g = i < map.size() ? map[i].second : 1;
            put16(sub, ends + i * 2, quint16(c));
            put16(sub, starts + i * 2, quint16(c));
            put16(sub, deltas + i * 2, quint16((g - int(c)) & 0xFFFF));
            put16(sub, ranges + i * 2, 0);
        }
        QByteArray cm(12, 0);
        put16(cm, 2, 1);                             // one subtable
        put16(cm, 4, 3);                             // Windows
        put16(cm, 6, font.symbolic ? 0 : 1);         // symbol or Unicode BMP
        put32(cm, 8, 12);
        if (!map.isEmpty()) out["cmap"] = cm + sub;
    }
    if (renumber) {
        if (out.contains("maxp")) put16(out["maxp"], 4, quint16(count));
        if (out.contains("hhea")) put16(out["hhea"], 34, quint16(count));
    }
    if (out.contains("head")) {
        QByteArray h = out["head"];
        put16(h, 50, 1);   // long loca
        put32(h, 8, 0);    // checksum adjustment
        out["head"] = h;
    }
    // write the file
    const int numTables = out.size();
    int entrySelector = 0;
    while ((2 << entrySelector) <= numTables) ++entrySelector;
    const int searchRange = (1 << entrySelector) * 16;
    QByteArray f;
    f.resize(12 + numTables * 16);
    put32(f, 0, 0x00010000);
    put16(f, 4, quint16(numTables));
    put16(f, 6, quint16(searchRange));
    put16(f, 8, quint16(entrySelector));
    put16(f, 10, quint16(numTables * 16 - searchRange));
    int i = 0;
    for (auto it = out.cbegin(); it != out.cend(); ++it, ++i) {
        QByteArray body = it.value();
        const quint32 length = quint32(body.size());
        while (body.size() % 4) body += char(0);
        quint32 sum = 0;
        for (int k = 0; k < body.size(); k += 4) sum += u32(body, k);
        const int rec = 12 + i * 16;
        f.replace(rec, 4, it.key());
        put32(f, rec + 4, sum);
        put32(f, rec + 8, quint32(f.size()));
        put32(f, rec + 12, length);
        f += body;
    }
    return f;
}

}  // namespace yeria::ttf
