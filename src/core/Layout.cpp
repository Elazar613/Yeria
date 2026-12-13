#include "core/Layout.h"

#include "core/PdfDocument.h"
#include "core/Pdfium.h"
#include "core/TextEdit.h"

#include <QHash>
#include <QRegularExpression>

#include <fpdf_edit.h>
#include <fpdf_text.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace yeria::layout {

namespace {

struct Glyph {
    QString s;
    double left = 0, right = 0;  // loose box (advance), PDF space
    double top = 0, bottom = 0;
    double baseline = 0;
    double size = 0;
    bool bold = false, italic = false;
    bool space = false;
    int word = 0;  // words as PDFium's text layer separates them (it knows the glyph advances)
};

QImage toImage(FPDF_BITMAP bmp) {
    if (!bmp) return {};
    const int w = FPDFBitmap_GetWidth(bmp), h = FPDFBitmap_GetHeight(bmp), stride = FPDFBitmap_GetStride(bmp);
    const uchar* src = static_cast<const uchar*>(FPDFBitmap_GetBuffer(bmp));
    switch (FPDFBitmap_GetFormat(bmp)) {
    case FPDFBitmap_Gray: return QImage(src, w, h, stride, QImage::Format_Grayscale8).copy();
    case FPDFBitmap_BGR: {
        QImage out(w, h, QImage::Format_RGB32);
        for (int y = 0; y < h; ++y) {
            const uchar* s = src + y * stride;
            QRgb* d = reinterpret_cast<QRgb*>(out.scanLine(y));
            for (int x = 0; x < w; ++x) d[x] = qRgb(s[x * 3 + 2], s[x * 3 + 1], s[x * 3]);
        }
        return out;
    }
    case FPDFBitmap_BGRx: return QImage(src, w, h, stride, QImage::Format_RGB32).copy();
    case FPDFBitmap_BGRA: return QImage(src, w, h, stride, QImage::Format_ARGB32).copy();
    default: return {};
    }
}

QVector<Glyph> glyphs(FPDF_TEXTPAGE tp) {
    QVector<Glyph> out;
    const int n = FPDFText_CountChars(tp);
    out.reserve(n);
    char name[128];
    int word = 0;
    for (int i = 0; i < n; ++i) {
        const unsigned u = FPDFText_GetUnicode(tp, i);
        if (u == 0 || u == 0xFFFE || u == 0xFFFF || u == '\r' || u == '\n' || u == ' ' || u == 0xA0 || u == '\t' ||
            FPDFText_IsGenerated(tp, i) == 1) {
            ++word;  // a word ends here
            continue;
        }
        const QString s = QString::fromUcs4(reinterpret_cast<const char32_t*>(&u), 1);
        if (s.isEmpty() || (s[0].unicode() < 32 && s[0] != '\t')) continue;
        if (s[0].isMark() && !out.isEmpty()) {  // vowel points and accents stay on their letter
            out.last().s += s;
            continue;
        }
        FS_RECTF r;
        double ox = 0, oy = 0;
        if (!FPDFText_GetLooseCharBox(tp, i, &r) || !FPDFText_GetCharOrigin(tp, i, &ox, &oy)) continue;
        Glyph g;
        g.s = s;
        g.space = s[0].isSpace();
        g.word = word;
        g.left = std::min(r.left, r.right);
        g.right = std::max(r.left, r.right);
        g.top = std::max(r.top, r.bottom);
        g.bottom = std::min(r.top, r.bottom);
        // the line position comes from the box: the origin is not reliable in every file
        // (some writers place glyphs through matrices that leave it at the line start)
        g.baseline = g.bottom + (g.top - g.bottom) * 0.22;
        Q_UNUSED(oy);
        g.size = FPDFText_GetFontSize(tp, i);
        // the reported size is before the text matrix: writers like Qt use size 1 with a scaled
        // matrix, or a large size with a small one
        FS_MATRIX m{};
        if (FPDFText_GetMatrix(tp, i, &m)) {
            const double scale = std::sqrt(std::abs(double(m.a) * m.d - double(m.b) * m.c));
            if (scale > 0) g.size *= scale;
        }
        if (g.size > (g.top - g.bottom) * 3 || g.size < (g.top - g.bottom) * 0.3) g.size = (g.top - g.bottom) / 1.15;
        int flags = 0;
        const unsigned long len = FPDFText_GetFontInfo(tp, i, name, sizeof name, &flags);
        const QString fontName = len > 1 ? QString::fromUtf8(name) : QString();
        g.bold = FPDFText_GetFontWeight(tp, i) >= 600 || fontName.contains(QLatin1String("Bold"), Qt::CaseInsensitive) ||
                 fontName.contains(QLatin1String("Black"), Qt::CaseInsensitive);
        g.italic = (flags & (1 << 6)) || fontName.contains(QLatin1String("Italic"), Qt::CaseInsensitive) ||
                   fontName.contains(QLatin1String("Oblique"), Qt::CaseInsensitive);
        if (g.size <= 0) g.size = std::max(1.0, g.top - g.bottom);
        out.push_back(g);
    }
    return out;
}

// Glyphs on one baseline, left to right, split where a wide gap separates columns.
QVector<Line> buildLines(QVector<Glyph> gs, const PageGeom& geom) {
    QVector<Line> lines;
    std::sort(gs.begin(), gs.end(), [](const Glyph& a, const Glyph& b) { return a.baseline > b.baseline; });
    int i = 0;
    while (i < gs.size()) {
        const double y0 = gs[i].baseline;
        double maxSize = gs[i].size;
        int j = i + 1;
        while (j < gs.size() && std::abs(gs[j].baseline - y0) < 0.35 * std::max(maxSize, gs[j].size)) {
            maxSize = std::max(maxSize, gs[j].size);
            ++j;
        }
        QVector<Glyph> row(gs.begin() + i, gs.begin() + j);
        i = j;
        std::sort(row.begin(), row.end(), [](const Glyph& a, const Glyph& b) { return a.left < b.left; });
        // split into segments at big gaps (columns, tab stops)
        int k = 0;
        while (k < row.size()) {
            int e = k + 1;
            double right = row[k].right;
            while (e < row.size() && row[e].left - right < 2.5 * std::max(row[e].size, row[e - 1].size)) {
                right = std::max(right, row[e].right);
                ++e;
            }
            QString visual;
            double prevRight = -1e9, sizeSum = 0, boldW = 0, italicW = 0, count = 0;
            QRectF pdf;
            QHash<int, int> sizes;
            for (int m = k; m < e; ++m) {
                const Glyph& g = row[m];
                if (g.space) {
                    if (!visual.isEmpty() && !visual.endsWith(' ')) visual += ' ';
                    prevRight = std::max(prevRight, g.right);
                    continue;
                }
                // a new word, or a gap far wider than any letter spacing
                const bool newWord = m > k && (row[m - 1].word != g.word || g.left - prevRight > 0.6 * g.size);
                if (!visual.isEmpty() && !visual.endsWith(' ') && newWord) visual += ' ';
                visual += g.s;
                prevRight = std::max(prevRight, g.right);
                const QRectF gr(QPointF(g.left, g.bottom), QPointF(g.right, g.top));
                pdf = pdf.isNull() ? gr : pdf.united(gr);
                sizeSum += g.size;
                boldW += g.bold;
                italicW += g.italic;
                ++count;
                sizes[int(std::lround(g.size * 2))]++;
            }
            k = e;
            if (count == 0) continue;
            Line l;
            l.rtl = textedit::visualLineIsRtl(visual);
            l.text = textedit::visualToLogical(visual, l.rtl).simplified();
            if (l.text.isEmpty()) continue;
            if (qEnvironmentVariableIsSet("YERIA_DEBUG_LAYOUT"))
                fprintf(stderr, "line: rtl=%d visual=[%s] text=[%s]\n", int(l.rtl), visual.toUtf8().constData(), l.text.toUtf8().constData());
            l.rect = geom.toView(pdf);
            l.baseline = geom.toView(QPointF(pdf.left(), y0)).y();
            int bestKey = 0, bestCount = -1;
            for (auto it = sizes.cbegin(); it != sizes.cend(); ++it)
                if (it.value() > bestCount) {
                    bestCount = it.value();
                    bestKey = it.key();
                }
            l.size = bestKey / 2.0;
            l.bold = boldW > count / 2;
            l.italic = italicW > count / 2;
            lines.push_back(l);
        }
    }
    std::sort(lines.begin(), lines.end(), [](const Line& a, const Line& b) {
        if (std::abs(a.baseline - b.baseline) > 0.5 * std::min(a.size, b.size)) return a.baseline < b.baseline;
        return a.rect.left() < b.rect.left();
    });
    return lines;
}

const QRegularExpression& bulletRe() {
    static const QRegularExpression re(QStringLiteral("^([\\x{2022}\\x{25CF}\\x{25CB}\\x{25AA}\\x{25A0}\\x{25E6}\\x{00B7}\\x{2013}\\x{2014}*\\-])\\s+"));
    return re;
}
const QRegularExpression& numberRe() {
    static const QRegularExpression re(QStringLiteral("^(\\d{1,3}|[a-zA-Z]|[\\x{05D0}-\\x{05EA}]{1,2})[.)]\\s+"));
    return re;
}

QVector<Block> buildBlocks(const QVector<Line>& lines) {
    QVector<Block> blocks;
    double spacing = 0;       // baseline to baseline in the current block
    double lastBaseline = 0;  // of the current block's last line
    for (const Line& l : lines) {
        QString text = l.text;
        Block::Kind kind = Block::Kind::Paragraph;
        bool ordered = false;
        if (auto m = bulletRe().match(text); m.hasMatch()) {
            kind = Block::Kind::ListItem;
            text = text.mid(m.capturedLength());
        } else if (auto m2 = numberRe().match(text); m2.hasMatch()) {
            kind = Block::Kind::ListItem;
            ordered = true;
            text = text.mid(m2.capturedLength());
        }
        if (!blocks.isEmpty() && kind == Block::Kind::Paragraph) {
            Block& b = blocks.last();
            const double gap = l.baseline - lastBaseline;
            const bool sameStyle = std::abs(l.size - b.size) <= 0.12 * b.size && l.bold == b.bold && l.rtl == b.rtl;
            const bool close = gap > 0.5 * b.size && gap <= 1.8 * b.size && (spacing == 0 || std::abs(gap - spacing) <= 0.35 * spacing);
            const bool overlaps = l.rect.right() > b.rect.left() && l.rect.left() < b.rect.right();
            if (b.kind != Block::Kind::Image && sameStyle && close && overlaps) {
                if (spacing == 0) spacing = gap;
                lastBaseline = l.baseline;
                b.text += ' ' + text;
                b.rect = b.rect.united(l.rect);
                continue;
            }
        }
        Block b;
        b.kind = kind;
        b.ordered = ordered;
        b.text = text;
        b.rect = l.rect;
        b.size = l.size;
        b.bold = l.bold;
        b.italic = l.italic;
        b.rtl = l.rtl;
        blocks.push_back(b);
        spacing = 0;
        lastBaseline = l.baseline;
    }
    return blocks;
}

}  // namespace

QVector<Page> analyze(PdfDocument& doc, const QList<int>& pagesIn, const Options& opt) {
    QList<int> pages = pagesIn;
    if (pages.isEmpty())
        for (int i = 0; i < doc.pageCount(); ++i) pages << i;
    QVector<Page> out;
    for (int pg : std::as_const(pages)) {
        Page page;
        YERIA_PDFIUM_LOCK;
        auto core = doc.core();
        FPDF_PAGE p = core->page(pg);
        FPDF_TEXTPAGE tp = core->textPage(pg);
        if (!p || !tp) {
            out.push_back(page);
            continue;
        }
        const PageGeom geom = core->geom(pg);
        page.size = geom.viewSize();
        page.blocks = buildBlocks(buildLines(glyphs(tp), geom));
        if (opt.images) {
            const bool hasText = !page.blocks.isEmpty();
            const double pageArea = page.size.width() * page.size.height();
            const int n = FPDFPage_CountObjects(p);
            for (int i = 0; i < n; ++i) {
                FPDF_PAGEOBJECT o = FPDFPage_GetObject(p, i);
                if (FPDFPageObj_GetType(o) != FPDF_PAGEOBJ_IMAGE) continue;
                float l, b, r, t;
                if (!FPDFPageObj_GetBounds(o, &l, &b, &r, &t)) continue;
                const QRectF vr = geom.toView(QRectF(QPointF(l, b), QPointF(r, t)).normalized());
                if (vr.width() < opt.minImageSize || vr.height() < opt.minImageSize) continue;
                // a scanned page with a text layer: the text is the content, the scan is not
                if (hasText && vr.width() * vr.height() > pageArea * 0.8) continue;
                FPDF_BITMAP bmp = FPDFImageObj_GetRenderedBitmap(core->doc, p, o);
                QImage img = toImage(bmp);
                if (bmp) FPDFBitmap_Destroy(bmp);
                if (img.isNull()) continue;
                const int maxW = int(vr.width() * 150 / 72);  // about 150 dpi is plenty for documents
                if (img.width() > maxW * 1.3 && maxW > 0) img = img.scaledToWidth(maxW, Qt::SmoothTransformation);
                Block blk;
                blk.kind = Block::Kind::Image;
                blk.rect = vr;
                blk.image = img;
                page.blocks.push_back(blk);
            }
            std::stable_sort(page.blocks.begin(), page.blocks.end(), [](const Block& a, const Block& b) { return a.rect.top() < b.rect.top() - 2; });
        }
        out.push_back(page);
    }
    // headings: clearly larger than running text, or a short bold line
    const double body = bodySize(out);
    for (Page& page : out)
        for (Block& b : page.blocks) {
            if (b.kind != Block::Kind::Paragraph || b.text.size() > 200 || body <= 0) continue;
            if (b.size >= body * 1.6) b.level = 1;
            else if (b.size >= body * 1.3) b.level = 2;
            else if (b.size >= body * 1.12 || (b.bold && b.size >= body * 0.95 && b.text.size() < 90 && !b.text.endsWith('.')))
                b.level = 3;
            if (b.level) b.kind = Block::Kind::Heading;
        }
    return out;
}

double bodySize(const QVector<Page>& pages) {
    QHash<int, qint64> weight;  // half points -> characters
    for (const Page& p : pages)
        for (const Block& b : p.blocks)
            if (b.kind != Block::Kind::Image) weight[int(std::lround(b.size * 2))] += b.text.size();
    int best = 0;
    qint64 bestW = -1;
    for (auto it = weight.cbegin(); it != weight.cend(); ++it)
        if (it.value() > bestW) {
            bestW = it.value();
            best = it.key();
        }
    return best / 2.0;
}

}  // namespace yeria::layout
