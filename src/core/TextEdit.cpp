#include "core/TextEdit.h"

#include "core/PdfDocument.h"
#include "core/Pdfium.h"
#include "core/Stamper.h"

#include <QCoreApplication>
#include <QFontDatabase>
#include <QFile>
#include <QFontMetricsF>
#include <QRawFont>
#include <QSettings>
#include <QImage>
#include <QSet>
#include <QTextBoundaryFinder>
#include <QTextOption>

#include <fpdf_edit.h>
#include <fpdf_text.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace yeria::textedit {

// ===================================================================== bidi
namespace {

enum Cls { L, R, N };

Cls classOf(QChar c) {
    switch (c.direction()) {
    case QChar::DirR:
    case QChar::DirAL: return R;
    case QChar::DirL:
    case QChar::DirEN:  // numbers keep their left-to-right order inside Hebrew text
    case QChar::DirAN: return L;
    default: return N;
    }
}

struct Run {
    Cls cls;
    QString text;
};

// Splits into grapheme clusters so marks (e.g. Hebrew vowel points) stay on their letter.
QStringList graphemes(const QString& s) {
    QStringList out;
    QTextBoundaryFinder f(QTextBoundaryFinder::Grapheme, s);
    int start = 0;
    for (int pos = f.toNextBoundary(); pos != -1; pos = f.toNextBoundary()) {
        out << s.mid(start, pos - start);
        start = pos;
    }
    return out;
}

QString reversedRtl(const QString& s) {
    QStringList g = graphemes(s);
    std::reverse(g.begin(), g.end());
    QString out;
    for (QString c : g) {
        if (c.size() == 1 && c[0].hasMirrored()) c[0] = c[0].mirroredChar();
        out += c;
    }
    return out;
}

}  // namespace

QString reorder(const QString& s, bool rtlBase) {
    if (s.isEmpty()) return s;
    bool anyRtl = false;
    for (QChar c : s)
        if (classOf(c) == R) anyRtl = true;
    if (!anyRtl && !rtlBase) return s;

    // runs of equal class (a combining mark joins the run of its base letter)
    QVector<Run> runs;
    for (const QString& g : graphemes(s)) {
        Cls c = classOf(g[0]);
        if (!runs.isEmpty() && runs.last().cls == c) runs.last().text += g;
        else runs.push_back({c, g});
    }
    // neutrals take the direction of the strong text around them, else the base direction
    const Cls base = rtlBase ? R : L;
    for (int i = 0; i < runs.size(); ++i) {
        if (runs[i].cls != N) continue;
        Cls before = i > 0 ? runs[i - 1].cls : base;
        Cls after = i + 1 < runs.size() ? runs[i + 1].cls : base;
        runs[i].cls = before == after && before != N ? before : base;
    }
    QVector<Run> merged;
    for (const Run& r : runs) {
        if (!merged.isEmpty() && merged.last().cls == r.cls) merged.last().text += r.text;
        else merged.push_back(r);
    }
    QString out;
    if (rtlBase) {
        for (int i = merged.size() - 1; i >= 0; --i) out += merged[i].cls == R ? reversedRtl(merged[i].text) : merged[i].text;
    } else {
        for (const Run& r : merged) out += r.cls == R ? reversedRtl(r.text) : r.text;
    }
    return out;
}

bool visualLineIsRtl(const QString& visual) {
    for (int i = visual.size() - 1; i >= 0; --i) {
        Cls c = classOf(visual[i]);
        if (visual[i].direction() == QChar::DirEN || visual[i].direction() == QChar::DirAN) continue;  // digits are weak
        if (c != N) return c == R;
    }
    return false;
}

// ===================================================================== page access
namespace {

struct TextObj {
    int index = -1;
    FPDF_PAGEOBJECT obj = nullptr;
    FPDF_FONT font = nullptr;
    QRectF pdf;   // bounds in PDF user space
    double size = 0;
    FS_MATRIX m{};
    unsigned rgba = 0;
    QString text;  // as stored (visual order)
};

QString objText(FPDF_PAGEOBJECT o, FPDF_TEXTPAGE tp) {
    unsigned long n = FPDFTextObj_GetText(o, tp, nullptr, 0);
    if (n <= 2) return {};
    QVector<ushort> buf(int(n / 2) + 1);
    FPDFTextObj_GetText(o, tp, reinterpret_cast<FPDF_WCHAR*>(buf.data()), n);
    return QString::fromUtf16(reinterpret_cast<const char16_t*>(buf.constData()))
        .remove(QChar(0xFFFE))
        .remove(QChar(0x0002))
        .replace(QChar(0x00AD), QChar('-'));  // PDFium reports some hyphens as soft hyphens
}

QVector<TextObj> textObjects(FPDF_PAGE p, FPDF_TEXTPAGE tp) {
    QVector<TextObj> out;
    const int n = FPDFPage_CountObjects(p);
    for (int i = 0; i < n; ++i) {
        FPDF_PAGEOBJECT o = FPDFPage_GetObject(p, i);
        if (!o || FPDFPageObj_GetType(o) != FPDF_PAGEOBJ_TEXT) continue;
        TextObj t;
        t.index = i;
        t.obj = o;
        t.font = FPDFTextObj_GetFont(o);
        float l, b, r, tt;
        if (!FPDFPageObj_GetBounds(o, &l, &b, &r, &tt)) continue;
        t.pdf = QRectF(QPointF(l, b), QPointF(r, tt)).normalized();
        float fs = 0;
        FPDFTextObj_GetFontSize(o, &fs);
        FPDFPageObj_GetMatrix(o, &t.m);
        t.size = fs * std::sqrt(std::abs(double(t.m.a) * t.m.d - double(t.m.b) * t.m.c));
        unsigned R = 0, G = 0, B = 0, A = 255;
        FPDFPageObj_GetFillColor(o, &R, &G, &B, &A);
        t.rgba = (R << 24) | (G << 16) | (B << 8) | A;
        t.text = objText(o, tp);
        out.push_back(t);
    }
    return out;
}

bool upright(const FS_MATRIX& m) { return std::abs(m.b) < 1e-3 && std::abs(m.c) < 1e-3 && m.a > 0 && m.d > 0; }

QString fontFamily(FPDF_FONT f) {
    char buf[256] = {};
    size_t n = FPDFFont_GetFamilyName(f, buf, sizeof buf);
    QString name = n > 1 ? QString::fromUtf8(buf) : QString();
    if (name.size() > 7 && name[6] == '+') name = name.mid(7);  // subset prefix "ABCDEF+"
    for (const char* suffix : {",Bold", ",Italic", ",BoldItalic", "-Bold", "-Italic", "-BoldItalic", "MT", "PSMT", "-Roman", ",Regular", "-Regular"})
        if (name.endsWith(QLatin1String(suffix))) name.chop(int(strlen(suffix)));
    return name;
}

}  // namespace

TextLine lineAt(PdfDocument& doc, int page, QPointF viewPos) {
    TextLine line;
    YERIA_PDFIUM_LOCK;
    auto core = doc.core();
    FPDF_PAGE p = core->page(page);
    FPDF_TEXTPAGE tp = core->textPage(page);
    if (!p || !tp) return line;
    const PageGeom g = core->geom(page);
    const QVector<TextObj> objs = textObjects(p, tp);
    int hit = -1;
    double bestArea = 1e18;
    for (int i = 0; i < objs.size(); ++i) {
        QRectF v = g.toView(objs[i].pdf);
        if (!v.adjusted(-1.5, -1.5, 1.5, 1.5).contains(viewPos) || objs[i].text.trimmed().isEmpty()) continue;
        double area = v.width() * v.height();
        if (area < bestArea) {
            bestArea = area;
            hit = i;
        }
    }
    if (hit < 0) return line;
    const TextObj& h = objs[hit];

    // the clicked object's neighbours on the same baseline, in the same style
    QVector<const TextObj*> same;
    for (const TextObj& t : objs) {
        if (&t != &h && !(upright(h.m) && upright(t.m))) continue;
        if (t.font != h.font || std::abs(t.size - h.size) > 0.05 || t.rgba != h.rgba || std::abs(t.m.f - h.m.f) > 0.5) continue;
        same.push_back(&t);
    }
    std::sort(same.begin(), same.end(), [](const TextObj* a, const TextObj* b) { return a->pdf.left() < b->pdf.left(); });
    int at = int(std::find(same.begin(), same.end(), &h) - same.begin());
    const double maxGap = h.size * 1.2;
    int first = at, last = at;
    while (first > 0 && same[first]->pdf.left() - same[first - 1]->pdf.right() < maxGap) --first;
    while (last + 1 < same.size() && same[last + 1]->pdf.left() - same[last]->pdf.right() < maxGap) ++last;

    QString visual;
    QRectF pdfRect;
    for (int i = first; i <= last; ++i) {
        const TextObj* t = same[i];
        if (i > first) {
            const double gap = t->pdf.left() - same[i - 1]->pdf.right();
            if (gap > h.size * 0.25 && !visual.endsWith(' ') && !t->text.startsWith(' ')) visual += ' ';
        }
        visual += t->text;
        pdfRect = pdfRect.isNull() ? t->pdf : pdfRect.united(t->pdf);
        line.objects << t->index;
    }
    // Word breaks come from PDFium's text layer (it knows the glyph advances, so letters drawn
    // as separate objects are not mistaken for words); the order comes from the positions on
    // the page (PDFium's own reading order is unreliable for mixed Hebrew/English lines).
    {
        const double mid = (pdfRect.top() + pdfRect.bottom()) / 2, half = std::max(1.0, pdfRect.height() / 4);
        struct Glyph { double x; QString s; };
        QVector<QVector<Glyph>> words(1);
        const int n = FPDFText_CountChars(tp);
        for (int i = 0; i < n; ++i) {
            QChar c(ushort(FPDFText_GetUnicode(tp, i)));
            if (c.unicode() == 0x00AD) c = QChar('-');
            double l, r, b, t;
            const bool box = FPDFText_GetCharBox(tp, i, &l, &r, &b, &t) && r > l;
            const double cx = (l + r) / 2, cy = (b + t) / 2;
            const bool inLine = box && cy > mid - half && cy < mid + half && cx > pdfRect.left() - 1 && cx < pdfRect.right() + 1;
            if (c.isSpace() || FPDFText_IsGenerated(tp, i) == 1 || !inLine || c.unicode() < 32) {
                if (!words.last().isEmpty()) words.push_back({});
                continue;
            }
            if (c.isMark() && !words.last().isEmpty()) words.last().last().s += c;  // vowel points stay on their letter
            else words.last().push_back({cx, QString(c)});
        }
        QVector<QPair<double, QString>> placed;
        for (auto& w : words) {
            if (w.isEmpty()) continue;
            std::sort(w.begin(), w.end(), [](const Glyph& a, const Glyph& b) { return a.x < b.x; });
            QString s;
            for (const Glyph& gl : w) s += gl.s;
            placed.push_back({w.first().x, s});
        }
        std::sort(placed.begin(), placed.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        QStringList parts;
        for (const auto& pw : placed) parts << pw.second;
        const QString fromLayer = parts.join(' ');
        // same letters (in any order: objects may report right-to-left words either way)
        QString a = fromLayer, b = visual;
        a.remove(' ');
        b.remove(' ');
        std::sort(a.begin(), a.end());
        std::sort(b.begin(), b.end());
        if (qEnvironmentVariableIsSet("YERIA_DEBUG_TEXTEDIT"))
            fprintf(stderr, "lineAt: objects=[%s] layer=[%s] n=%d\n", visual.toUtf8().constData(), fromLayer.toUtf8().constData(), int(line.objects.size()));
        if (!fromLayer.isEmpty() && a == b) visual = fromLayer;
    }
    line.page = page;
    line.rtl = visualLineIsRtl(visual);
    line.text = reorder(visual, line.rtl).trimmed();
    line.viewRect = g.toView(pdfRect);
    line.fontSize = h.size;
    line.color = QColor(int(h.rgba >> 24), int((h.rgba >> 16) & 255), int((h.rgba >> 8) & 255));
    line.fontFamily = fontFamily(h.font);
    const int flags = FPDFFont_GetFlags(h.font);
    line.serif = flags & (1 << 1);
    line.italic = flags & (1 << 6);
    line.bold = FPDFFont_GetWeight(h.font) >= 600 || line.fontFamily.contains(QLatin1String("Bold"), Qt::CaseInsensitive);
    return line;
}

// ===================================================================== editing
namespace {

QString tr(const char* s) { return QCoreApplication::translate("TextEdit", s); }

std::u16string wide(const QString& s) { return std::u16string(reinterpret_cast<const char16_t*>(s.utf16()), size_t(s.size())); }

// Tries `visual` with the object's own font. This changes the object in memory: the caller
// reloads the page afterwards (PdfCore::closePage), which discards the trial.
bool fitsOwnFont(FPDF_PAGE p, FPDF_PAGEOBJECT o, FPDF_FONT font, const QVector<TextObj>& all, const QString& visual) {
    if (FPDFFont_GetIsEmbedded(font)) {  // embedded fonts are usually subsets: only glyphs already used are there
        QSet<QChar> have;
        for (const TextObj& t : all)
            if (t.font == font)
                for (QChar c : t.text) have.insert(c);
        for (QChar c : visual)
            if (c != ' ' && !have.contains(c)) return false;  // words are placed apart, no space glyph needed
    }
    QString letters = visual;
    letters.remove(' ');
    std::u16string w = wide(letters);
    if (!FPDFText_SetText(o, reinterpret_cast<FPDF_WIDESTRING>(w.c_str()))) return false;
    FPDF_TEXTPAGE tp = FPDFText_LoadPage(p);
    QString after = objText(o, tp);
    FPDFText_ClosePage(tp);
    // compare the letters only: the text layer may report right-to-left text in another order
    std::sort(after.begin(), after.end());
    std::sort(letters.begin(), letters.end());
    return after == letters;
}

void removeObjects(FPDF_PAGE p, QVector<int> indices) {
    std::sort(indices.begin(), indices.end(), std::greater<int>());
    for (int i : indices) {
        FPDF_PAGEOBJECT o = FPDFPage_GetObject(p, i);
        if (o && FPDFPage_RemoveObject(p, o)) FPDFPageObj_Destroy(o);
    }
}

struct WordStyle {
    FPDF_FONT font = nullptr;
    float fs = 12;
    FS_MATRIX m{};
    unsigned R = 0, G = 0, B = 0, A = 255;
    FPDF_TEXT_RENDERMODE mode = FPDF_TEXTRENDERMODE_UNKNOWN;
};

WordStyle styleOf(FPDF_PAGEOBJECT o) {
    WordStyle st;
    st.font = FPDFTextObj_GetFont(o);
    FPDFTextObj_GetFontSize(o, &st.fs);
    FPDFPageObj_GetMatrix(o, &st.m);
    FPDFPageObj_GetFillColor(o, &st.R, &st.G, &st.B, &st.A);
    st.mode = FPDFTextObj_GetTextRenderMode(o);
    return st;
}

// Replaces the line's objects with one text object per word (visual order, left to right),
// about a space apart, so the font needs no space glyph. Right-to-left lines keep their right
// edge, left-to-right lines their left edge.
void placeWords(FPDF_DOCUMENT d, FPDF_PAGE p, const WordStyle& st, const QString& visual, const TextLine& line, const QRectF& oldPdf) {
    const double scaleX = std::sqrt(double(st.m.a) * st.m.a + double(st.m.b) * st.m.b);
    const double em = st.fs * scaleX;
    // advance widths from the font (in page units); PDFium measures word gaps from them
    auto advance = [&](QChar c) {
        float w = 0;
        return FPDFFont_GetGlyphWidth(st.font, c.unicode(), st.fs, &w) ? double(w) * scaleX : -1.0;
    };
    double space = advance(' ');
    if (space < 0.15 * em || space > 0.6 * em) space = 0.278 * em;
    QVector<FPDF_PAGEOBJECT> made;
    double x = st.m.e, left = 1e9, right = -1e9;
    for (const QString& word : visual.split(' ', Qt::SkipEmptyParts)) {
        FPDF_PAGEOBJECT o = FPDFPageObj_CreateTextObj(d, st.font, st.fs);
        if (!o) continue;
        std::u16string w = wide(word);
        FPDFText_SetText(o, reinterpret_cast<FPDF_WIDESTRING>(w.c_str()));
        FS_MATRIX wm = st.m;
        wm.e = float(x);
        FPDFPageObj_SetMatrix(o, &wm);
        FPDFPageObj_SetFillColor(o, st.R, st.G, st.B, st.A);
        if (st.mode != FPDF_TEXTRENDERMODE_UNKNOWN) FPDFTextObj_SetTextRenderMode(o, st.mode);
        float l, b, r, t;
        if (FPDFPageObj_GetBounds(o, &l, &b, &r, &t)) {
            left = std::min(left, double(l));
            right = std::max(right, double(r));
            double adv = 0;
            for (QChar c : word) adv += std::max(0.0, advance(c));
            const double ink = r - x;
            // trust the font's advance unless it is clearly off (then: ink plus a little)
            x = (adv > ink * 0.8 && adv < ink * 3 + em) ? x + adv + space : r + space + 0.05 * em;
        }
        made << o;
    }
    removeObjects(p, line.objects);
    const double dx = made.isEmpty() ? 0 : line.rtl ? oldPdf.right() - right : oldPdf.left() - left;
    if (line.rtl) std::reverse(made.begin(), made.end());  // content in reading order, as text extractors expect
    for (FPDF_PAGEOBJECT o : made) {
        if (std::abs(dx) > 0.01) FPDFPageObj_Transform(o, 1, 0, 0, 1, dx, 0);
        FPDFPage_InsertObject(p, o);
    }
}

// Text that is drawn letter by letter (no joining or mark placement needed).
bool simpleScript(const QString& s) {
    for (QChar c : s) {
        if (c.isMark()) return false;
        switch (c.script()) {
        case QChar::Script_Common:
        case QChar::Script_Latin:
        case QChar::Script_Hebrew:
        case QChar::Script_Cyrillic:
        case QChar::Script_Greek: break;
        default: return false;
        }
    }
    return true;
}

// The font file of an installed family (TrueType/OpenType, not collections), from the registry.
QByteArray installedFontFile(const QString& family, bool bold, bool italic) {
    static QHash<QString, QByteArray> cache;
    const QString key = family + (bold ? "|b" : "|") + (italic ? "i" : "");
    if (cache.contains(key)) return cache.value(key);
    QByteArray data;
    const QString style = bold && italic ? QStringLiteral(" Bold Italic") : bold ? QStringLiteral(" Bold") : italic ? QStringLiteral(" Italic") : QString();
    const QString fontsDir = qEnvironmentVariable("WINDIR", QStringLiteral("C:\\Windows")) + QStringLiteral("\\Fonts\\");
    for (const char* hive : {"HKEY_LOCAL_MACHINE", "HKEY_CURRENT_USER"}) {
        QSettings reg(QString::fromLatin1(hive) + QStringLiteral("\\SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Fonts"), QSettings::NativeFormat);
        for (const QString& name : {family + style + " (TrueType)", family + style + " (OpenType)", family + style}) {
            QString file = reg.value(name).toString();
            if (file.isEmpty() || file.endsWith(QLatin1String(".ttc"), Qt::CaseInsensitive)) continue;
            if (!file.contains(':')) file = fontsDir + file;
            QFile f(file);
            if (f.size() > 0 && f.size() < 40 * 1024 * 1024 && f.open(QIODevice::ReadOnly)) data = f.readAll();
            if (!data.isEmpty()) break;
        }
        if (!data.isEmpty()) break;
    }
    cache.insert(key, data);
    return data;
}

// An installed font that has every letter of `text`, closest to the line's own font.
struct FontChoice {
    QString family, key;
    bool bold = false, italic = false;
    QByteArray data;
};

FontChoice chooseFont(const TextLine& line, const QString& text) {
    QStringList families;
    if (!line.fontFamily.isEmpty()) families << line.fontFamily;
    families << (line.serif ? QStringLiteral("Times New Roman") : QStringLiteral("Arial"));
    families << (line.serif ? QStringLiteral("Arial") : QStringLiteral("Times New Roman"));
    for (const QString& fam : families) {
        for (bool styled : {true, false}) {
            if (!styled && !line.bold && !line.italic) continue;
            const bool b = styled && line.bold, i = styled && line.italic;
            QFont qf(fam);
            qf.setBold(b);
            qf.setItalic(i);
            QRawFont raw = QRawFont::fromFont(qf);
            if (!raw.isValid() || raw.familyName().compare(fam, Qt::CaseInsensitive) != 0) continue;
            bool covers = true;
            for (QChar c : text)
                if (c != ' ' && !raw.supportsCharacter(c)) covers = false;
            if (!covers) continue;
            FontChoice fc{fam, fam + (b ? "|b" : "|") + (i ? "i" : ""), b, i, installedFontFile(fam, b, i)};
            if (!fc.data.isEmpty()) return fc;
        }
    }
    return {};
}

// Embeds the chosen font into the document (once per document).
FPDF_FONT loadFont(PdfCore& core, const FontChoice& fc) {
    if (FPDF_FONT f = core.editFonts.value(fc.key)) return f;
    FPDF_FONT f = FPDFText_LoadFont(core.doc, reinterpret_cast<const uint8_t*>(fc.data.constData()), uint32_t(fc.data.size()),
                                    FPDF_FONT_TRUETYPE, /*cid=*/1);
    if (f) core.editFonts.insert(fc.key, f);
    return f;
}

}  // namespace

EditResult replaceLine(PdfDocument& doc, const TextLine& line, const QString& newTextIn) {
    if (!line.valid()) return EditResult::Failed;
    const QString newText = newTextIn.trimmed();
    if (newText == line.text) return EditResult::SameFont;
    const QString visual = logicalToVisual(newText, line.rtl);
    auto core = doc.core();

    // ---- 1. keep the document's own font when it can show every character
    bool sameFont = false;
    {
        YERIA_PDFIUM_LOCK;
        FPDF_PAGE p = core->page(line.page);
        FPDF_TEXTPAGE tp = core->textPage(line.page);
        if (!p || !tp) return EditResult::Failed;
        FPDF_PAGEOBJECT first = FPDFPage_GetObject(p, line.objects.first());
        if (!first || FPDFPageObj_GetType(first) != FPDF_PAGEOBJ_TEXT) return EditResult::Failed;
        sameFont = newText.isEmpty() || fitsOwnFont(p, first, FPDFTextObj_GetFont(first), textObjects(p, tp), visual);
        core->closePage(line.page);  // drop the trial edit
    }
    const QRectF oldPdf = core->geom(line.page).toPdf(line.viewRect);
    if (sameFont) {
        doc.checkpoint(tr("Edit text"));
        YERIA_PDFIUM_LOCK;
        FPDF_PAGE p = core->page(line.page);
        if (newText.isEmpty()) removeObjects(p, line.objects);
        else placeWords(doc.handle(), p, styleOf(FPDFPage_GetObject(p, line.objects.first())), visual, line, oldPdf);
        FPDFPage_GenerateContent(p);
        core->closePage(line.page);
        doc.notifyPageChanged(line.page);
        return EditResult::SameFont;
    }

    // ---- 2. real text in a similar installed font (stays editable)
    if (simpleScript(newText)) {
        const FontChoice fc = chooseFont(line, newText);
        if (!fc.data.isEmpty()) {
            doc.checkpoint(tr("Edit text"));  // before embedding the font, so undo leaves no trace of it
            YERIA_PDFIUM_LOCK;
            FPDF_PAGE p = core->page(line.page);
            WordStyle st = styleOf(FPDFPage_GetObject(p, line.objects.first()));
            st.font = loadFont(*core, fc);
            if (!st.font) return EditResult::Failed;
            placeWords(doc.handle(), p, st, visual, line, oldPdf);
            FPDFPage_GenerateContent(p);
            core->closePage(line.page);
            doc.notifyPageChanged(line.page);
            return EditResult::NewFont;
        }
    }

    // ---- 3. scripts that need shaping (Arabic, vowel points ...): drawn by Qt, which shapes them
    QFont font(QFontDatabase::hasFamily(line.fontFamily) ? line.fontFamily
               : line.serif                               ? QStringLiteral("Times New Roman")
                                                          : QStringLiteral("Arial"));
    font.setBold(line.bold);
    font.setItalic(line.italic);
    QImage probe(1, 1, QImage::Format_ARGB32);  // a 72 dpi device: one pixel per point
    probe.setDotsPerMeterX(int(72 / 0.0254));
    probe.setDotsPerMeterY(int(72 / 0.0254));
    QFont measure = font;
    measure.setPointSizeF(line.fontSize);
    QFontMetricsF fm(measure, &probe);
    const double width = fm.horizontalAdvance(newText) + 2;
    double baseline;
    {
        YERIA_PDFIUM_LOCK;
        FPDF_PAGE p = core->page(line.page);
        FPDF_PAGEOBJECT first = FPDFPage_GetObject(p, line.objects.first());
        FS_MATRIX m{};
        FPDFPageObj_GetMatrix(first, &m);
        baseline = core->geom(line.page).toView(QPointF(m.e, m.f)).y();
    }
    const double left = line.rtl ? line.viewRect.right() - width + 1 : line.viewRect.left() - 1;
    StampItem it;
    it.page = line.page;
    it.viewRect = QRectF(left, baseline - fm.ascent(), width, fm.ascent() + fm.descent());
    const double size = line.fontSize;
    const QColor color = line.color;
    const bool rtl = line.rtl;
    it.paint = [newText, font, size, color, rtl](QPainter& p, const QSizeF& sz) {
        p.setFont(stampFont(font, size));
        p.setPen(color);
        p.setLayoutDirection(rtl ? Qt::RightToLeft : Qt::LeftToRight);
        QTextOption opt(Qt::AlignTop | (rtl ? Qt::AlignRight : Qt::AlignLeft));
        opt.setWrapMode(QTextOption::NoWrap);
        opt.setTextDirection(rtl ? Qt::RightToLeft : Qt::LeftToRight);
        p.drawText(QRectF(QPointF(0, 0), sz), newText, opt);
    };
    if (!applyStamps(doc, {it}, tr("Edit text"))) return EditResult::Failed;
    {
        YERIA_PDFIUM_LOCK;
        FPDF_PAGE p = core->page(line.page);
        removeObjects(p, line.objects);
        FPDFPage_GenerateContent(p);
        core->closePage(line.page);
    }
    doc.notifyPageChanged(line.page);
    return EditResult::NewFont;
}

}  // namespace yeria::textedit
