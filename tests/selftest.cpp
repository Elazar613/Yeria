// Yeria self test: exercises the core library end to end on real PDFs.
// Usage: yeria-selftest <input.pdf> <output-folder>
#include "core/Details.h"
#include "core/ComposeDoc.h"
#include <QTextDocument>
#include "core/ComposeMarks.h"
#include "core/PreSend.h"
#include "core/Drawing.h"
#include "core/Compose.h"
#include "core/Accessibility.h"
#include "core/Compare.h"
#include "core/Convert.h"
#include "core/FolderSearch.h"
#include "core/FormDetect.h"
#include "core/Exporter.h"
#include "core/Layout.h"
#include "core/McpServer.h"
#include "core/PageEdit.h"
#include "core/Ocr.h"
#include "core/PdfA.h"
#include "core/PdfDocument.h"
#include "core/Proof.h"
#include "core/Pdfium.h"
#include "core/QpdfTools.h"
#include "core/Redactor.h"
#include "core/RenderWorker.h"
#include "core/Signer.h"
#include "core/TextEdit.h"
#include "core/Tools.h"
#include "core/TrueType.h"
#include "core/FontRights.h"

#include <qpdf/Buffer.hh>
#include <qpdf/QPDF.hh>
#include <qpdf/QPDFObjectHandle.hh>
#include <QTemporaryDir>
#include <QProcess>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QFontDatabase>
#include <QRawFont>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QJsonObject>
#include <QPageSize>
#include <QPainter>
#include <QPdfWriter>
#include <fpdf_edit.h>
#include <fpdf_transformpage.h>
#include <QtCore/private/qzipreader_p.h>

#include <fpdf_annot.h>
#include <QtCore/private/qzipwriter_p.h>

#include <cstdio>
#include <windows.h>

using namespace yeria;

static int g_fail = 0;
static void check(bool ok, const QString& what) {
    QByteArray b = QStringLiteral("[%1] %2\n").arg(ok ? "ok  " : "FAIL", what).toUtf8();
    fwrite(b.constData(), 1, size_t(b.size()), stdout);
    fflush(stdout);
    if (!ok) ++g_fail;
}

static QByteArray readAll(const QString& p) {
    QFile f(p);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

// Proof-reading marks: written, read back, changed and removed; `kind` says which document
static void testProof(PdfDocument& d, const QString& kind) {
    using namespace yeria::proof;
    d.setAuthor(QStringLiteral("בודק"));
    bool soundBefore = false;
    const int saidBefore = int(qpdftools::check(d.saveToBytes(), d.password(), &soundBefore).size());
    const auto lines = layout::pageLines(d, 0);
    if (lines.size() < 6) return check(false, "proof: lines of the page, " + kind);
    auto word = [&](int line, int w) { return lines[line].words.value(w); };
    const int had = int(comments(d, 0).size());
    // from the bottom of the page to its top, so that the order in the file is not the order on the page
    Mark ins;
    ins.kind = Kind::Insert;
    ins.page = 0;
    const QRectF gapA = word(5, 1).rect, gapB = word(5, 2).rect;
    ins.caret = QPointF((std::max(gapA.left(), gapB.left()) + std::min(gapA.right(), gapB.right())) / 2, gapA.center().y());
    ins.lineHeight = gapA.height();
    ins.text = QStringLiteral(" מילה חסרה");  // with its space
    check(add(d, ins) >= 0, "proof: insert, " + kind);
    Mark del;
    del.kind = Kind::Strike;
    del.page = 0;
    del.rects = {word(3, 0).rect};
    check(add(d, del) >= 0, "proof: delete, " + kind);
    Mark rep;
    rep.kind = Kind::Replace;
    rep.page = 0;
    rep.rects = {word(1, 1).rect};
    rep.caret = QPointF(word(1, 1).rect.left(), word(1, 1).rect.center().y());
    rep.lineHeight = word(1, 1).rect.height();
    rep.text = QStringLiteral("שורה א\nשורה ב");
    rep.rich = QStringLiteral("<body><p dir=\"rtl\"><span style=\"font-weight:bold\">שורה א</span></p></body>");
    check(add(d, rep) >= 0, "proof: replace, " + kind);

    auto mine = [&] {
        QVector<Comment> l;
        for (const Comment& c : comments(d, 0))
            if (c.kind == Kind::Insert || c.kind == Kind::Strike || c.kind == Kind::Replace) l << c;
        return l;
    };
    // the document as another program would open it
    const QByteArray bytes = d.saveToBytes();
    PdfDocument::OpenStatus st;
    auto again = PdfDocument::fromData(bytes, d.password(), &st);
    bool sound = false;
    const QStringList said = qpdftools::check(bytes, d.password(), &sound);
    check(again && (sound || (!soundBefore && said.size() == saidBefore)), "proof: the saved file is sound, " + kind + QStringLiteral(" ") + said.join(QStringLiteral("; ")).left(200));
    QVector<Comment> l = again ? comments(*again, 0) : QVector<Comment>();
    l.erase(std::remove_if(l.begin(), l.end(), [](const Comment& c) { return c.kind != Kind::Insert && c.kind != Kind::Strike && c.kind != Kind::Replace; }), l.end());
    check(l.size() == 3 && l[0].kind == Kind::Replace && l[1].kind == Kind::Strike && l[2].kind == Kind::Insert, QStringLiteral("proof: in the order of the page (%1), ").arg(l.size()) + kind);
    if (l.size() != 3) return;
    check(l[0].text == rep.text && l[0].rich == rep.rich && l[0].parts.size() == 1 && l[0].marked == word(1, 1).text && l[0].author == QStringLiteral("בודק") && l[0].when.isValid(),
          "proof: the replacement as it was written [" + l[0].marked + "], " + kind);
    check(l[1].marked == word(3, 0).text && l[1].text.isEmpty(), "proof: the deleted word [" + l[1].marked + "], " + kind);
    check(l[2].text == ins.text && (d.pageRotation(0) == 2 || (l[2].before == word(5, 1).text && l[2].after == word(5, 2).text)), "proof: inserted between [" + l[2].before + "] and [" + l[2].after + "], " + kind);

    // a new text, without the formatting; a reply; a tick
    l = mine();
    check(setText(d, 0, l[0].index, QStringLiteral("נוסח אחר"), {}) && reply(d, 0, l[0].index, QStringLiteral("תודה רבה")) >= 0 && setDone(d, 0, l[0].index, true), "proof: edit, reply, tick, " + kind);
    l = mine();
    check(l.size() == 3 && l[0].text == QStringLiteral("נוסח אחר") && l[0].rich.isEmpty() && l[0].done && l[0].replies.size() == 1 && l[0].replies[0].text == QStringLiteral("תודה רבה"),
          "proof: edited, answered and ticked, " + kind);
    check(setDone(d, 0, l[0].index, false) && !mine()[0].done, "proof: the tick is taken off, " + kind);
    check(setColor(d, 0, l[0].index, Qt::darkGreen) && std::abs(mine()[0].color.green() - 128) < 3 && mine()[0].color.red() < 3, "proof: another colour, " + mine()[0].color.name() + ", " + kind);
    check(d.undo() && mine()[0].color.green() < 120 && mine().size() == 3, "proof: one step back, " + kind);
    // removed with its strike-out, reply and tick, and its words are not left in the file
    for (int guard = 0; guard < 3 && !mine().isEmpty(); ++guard) d.removeAnnotation(0, mine().first().index);
    check(int(comments(d, 0).size()) == had, "proof: all of it is removed, " + kind);
    int left = 0;
    for (const auto& a : d.annotations(0)) left += a.contents.contains(QStringLiteral("תודה")) || a.replyTo >= 0;
    check(left == 0, "proof: no reply is left behind, " + kind);
    if (!d.isEncrypted() && d.signatureCount() == 0) {  // (a signed file keeps every earlier state)
        QByteArray hex, words = d.saveToBytes();
        const QString t = QStringLiteral("תודה רבה");
        for (QChar c : t) hex += char(c.unicode() >> 8), hex += char(c.unicode() & 255);
        check(!words.contains(hex) && !words.toLower().contains(hex.toHex()), "proof: the deleted words are not in the file, " + kind);
    }
}

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    QGuiApplication app(argc, argv);
    app.setApplicationName("Yeria");
    app.setOrganizationName("Yeria");
    if (argc < 3) {
        printf("usage: yeria-selftest <input.pdf> <outdir>\n");
        return 2;
    }
    initPdfium();
    QString in = QString::fromLocal8Bit(argv[1]);
    QDir out(QString::fromLocal8Bit(argv[2]));
    out.mkpath(".");
    if (in == "--sample") {  // generate a Hebrew/English test document (used by CI)
        QString body;
        for (int i = 1; i <= 60; ++i)
            body += QStringLiteral("שורה %1: מדינת ישראל - טופס בדיקה עם טקסט בעברית. Line %1: sample English text for testing.\n").arg(i);
        auto sample = tools::textToPdf(body, QFont("Arial", 12), QSizeF(595, 842), 56);
        QString err;
        check(sample && sample->saveAs(out.filePath("sample.pdf"), &err), "generate sample.pdf " + err);
        in = out.filePath("sample.pdf");
    }

    PdfDocument::OpenStatus st;
    auto doc = PdfDocument::open(in, {}, &st);
    check(doc != nullptr, "open " + in);
    if (!doc) return 1;
    const int pages = doc->pageCount();
    check(pages > 0, QStringLiteral("page count %1").arg(pages));
    QImage img = doc->render(0, 1.0);
    check(!img.isNull(), QStringLiteral("render page 1 (%1x%2)").arg(img.width()).arg(img.height()));
    QString text = doc->pageText(0);
    check(!text.isEmpty(), QStringLiteral("extract text (%1 chars)").arg(text.size()));

    {
        using textedit::turnBrackets;
        const QStringList in{QStringLiteral("ישראל (P(."), QStringLiteral("ישראל )P)."), QStringLiteral("(א) (ב)"), QStringLiteral("א) ב) ג)"), QStringLiteral(")4 נק'("), QStringLiteral("(א (ב) ג)")};
        const QStringList want{QStringLiteral("ישראל (P)."), QStringLiteral("ישראל (P)."), QStringLiteral("(א) (ב)"), QStringLiteral("א) ב) ג)"), QStringLiteral("(4 נק')"), QStringLiteral("(א (ב) ג)")};
        for (int i = 0; i < in.size(); ++i) check(turnBrackets(in[i]) == want[i], "brackets: " + in[i] + " -> " + turnBrackets(in[i]));
    }

    {  // a Hebrew header on the right stays on the right, an English one on the left
        auto hf = PdfDocument::fromData(doc->saveToBytes(), {}, &st);
        tools::HeaderFooterOptions o;
        o.headerRight = QStringLiteral("כותרתימין");
        o.headerLeft = QStringLiteral("LeftHeader");
        o.footerLeft = QStringLiteral("כותרתשמאל");
        tools::addHeaderFooter(*hf, o);
        const double middle = hf->pageSize(0).width() / 2;
        auto side = [&](const QString& w) {
            const auto hits = hf->search(w, false, false);
            return hits.isEmpty() || hits.first().rects.isEmpty() ? 0 : hits.first().rects.first().center().x() > middle ? 1 : -1;
        };
        check(side(o.headerRight) == 1 && side(o.headerLeft) == -1 && side(o.footerLeft) == -1,
              QStringLiteral("headers on their sides: %1 %2 %3").arg(side(o.headerRight)).arg(side(o.headerLeft)).arg(side(o.footerLeft)));
    }

    // ---- proof-reading, also on a turned page and in a protected document
    {
        const QByteArray plain = doc->saveToBytes();
        auto d = PdfDocument::fromData(plain, {}, &st);
        testProof(*d, "plain");
        auto turned = PdfDocument::fromData(plain, {}, &st);
        turned->rotatePages({0}, 1);
        turned->rotatePages({0}, 1);
        testProof(*turned, "upside down page");
        qpdftools::EncryptOptions eo;
        eo.userPassword = QStringLiteral("a");
        eo.ownerPassword = QStringLiteral("b");
        auto locked = PdfDocument::fromData(qpdftools::encrypt(plain, {}, eo).data, "b", &st);
        check(locked != nullptr, "proof: open the protected document");
        if (locked) testProof(*locked, "protected");
    }

    // ---- annotations
    check(doc->addNote(0, {50, 50}, QStringLiteral("הערה בעברית"), Qt::yellow), "add note");
    check(doc->addShape(0, FPDF_ANNOT_SQUARE, QRectF(60, 100, 120, 60), Qt::red, QColor(), 2), "add rectangle");
    check(doc->addInk(0, {{{100, 200}, {150, 220}, {200, 210}}}, Qt::blue, 2), "add ink");
    auto rects = doc->textRects(0, 0, std::min(20, doc->charCount(0)));
    if (!rects.isEmpty()) check(doc->addMarkup(0, FPDF_ANNOT_HIGHLIGHT, rects, Qt::yellow), "add highlight");
    int annots = 0;
    for (const auto& a : doc->annotations(0))
        if (a.subtype != FPDF_ANNOT_LINK && a.subtype != FPDF_ANNOT_WIDGET && a.subtype != FPDF_ANNOT_POPUP) ++annots;
    check(annots >= 3, QStringLiteral("annotations on page 1: %1").arg(annots));
    check(doc->undo() && doc->redo(), "undo/redo");

    // ---- stamping (Hebrew text)
    tools::TextStyle ts;
    ts.font.setPointSizeF(14);
    ts.color = Qt::darkBlue;
    {
        // a text box is a layer above the page: it can be moved and edited again
        auto inkIn = [&](const QRectF& r) {
            const QImage img = doc->render(0, 1.0, true);
            int n = 0;
            for (int y = int(r.top()); y < int(r.bottom()) && y < img.height(); ++y)
                for (int x = int(r.left()); x < int(r.right()) && x < img.width(); ++x) {
                    const QColor c = img.pixelColor(x, y);
                    if (c.blue() > c.red() + 40) ++n;  // dark blue text
                }
            return n;
        };
        const QRectF first(300, 40, 250, 40), second(300, 300, 250, 40);
        const int before = int(doc->annotations(0).size());
        const int idx = tools::addTextBox(*doc, 0, first, QStringLiteral("שלום עולם — Hello"), ts);
        check(idx >= 0 && doc->annotations(0).size() == before + 1, "add Hebrew text box");
        const auto infos = doc->annotations(0);
        const AnnotInfo box = infos.value(idx);
        tools::TextStyle back;
        check(box.contents == QStringLiteral("שלום עולם — Hello") && tools::decodeTextStyle(box.layer, &back) && back.color == ts.color,
              "the text box keeps its text and style");
        check(inkIn(first) > 30, QStringLiteral("the text box is drawn where it was put (%1)").arg(inkIn(first)));
        check(doc->setAnnotationRect(0, idx, second) && inkIn(second) > 30 && inkIn(first) == 0, "the text box moves");
        const int again = tools::addTextBox(*doc, 0, second, QStringLiteral("טקסט חדש"), back, idx);
        check(again >= 0 && doc->annotations(0).size() == before + 1 && doc->annotations(0).value(again).contents == QStringLiteral("טקסט חדש"),
              "the text box is edited in place");
        check(!doc->search(QStringLiteral("חדש"), false, false).isEmpty(), "search finds words typed in a text box");
        {  // everything Yeria puts on the page turns, and stays what it is (text stays text)
            tools::TextStyle ts;
            const QRectF own(300, 500, 150, 30);
            const int tb = tools::addTextBox(*doc, 0, own, QStringLiteral("מסובב"), ts);
            const int t1 = tools::turnLayer(*doc, 0, tb, 30);
            const AnnotInfo ti = doc->annotations(0).value(t1);
            const QRectF back = tools::layerOwnRect(ti.layer, ti.rect);
            check(t1 >= 0 && ti.rect.height() > own.height() * 2 && std::abs(back.width() - own.width()) < 1 &&
                      std::abs(tools::layerRotation(ti.layer) - 30) < 0.01 && ti.contents == QStringLiteral("מסובב"),
                  QStringLiteral("a text box turns (box %1x%2, its own %3x%4)").arg(ti.rect.width()).arg(ti.rect.height()).arg(back.width()).arg(back.height()));
            const int t2 = tools::turnLayer(*doc, 0, t1, -30);
            check(t2 >= 0 && std::abs(doc->annotations(0).value(t2).rect.height() - own.height()) < 1, "and turns back straight");
            QImage pic(80, 40, QImage::Format_RGB32);
            pic.fill(Qt::blue);
            const int im = tools::addImageLayer(*doc, 0, QRectF(100, 300, 80, 40), pic);
            const QImage got = doc->annotationImage(0, im);
            const int im2 = tools::turnLayer(*doc, 0, im, 90);
            const AnnotInfo ii = doc->annotations(0).value(im2);
            check(!got.isNull() && im2 >= 0 && std::abs(ii.rect.width() - 40) < 1 && std::abs(ii.rect.height() - 80) < 1 && tools::isImageLayer(ii.layer),
                  "a picture turns a quarter (its pixels kept)");
            tools::ShapeStyle ws;
            ws.stroke = Qt::transparent;
            ws.fill = Qt::white;
            ws.width = 0;
            const int wo = tools::addShapeLayer(*doc, 0, QRectF(50, 50, 100, 20), ws);
            const int wo2 = tools::turnLayer(*doc, 0, wo, 45);
            tools::ShapeStyle back2;
            check(wo2 >= 0 && tools::decodeShapeLayer(doc->annotations(0).value(wo2).layer, &back2) && back2.fill == QColor(Qt::white) &&
                      std::abs(back2.rotation - 45) < 0.01,
                  "the eraser's white box turns");
            for (int k : {wo2, im2, t2}) doc->removeAnnotation(0, k);
        }
        {  // an arrow is a layer: its ends move with it, and it is drawn again in another colour
            const int n0 = int(doc->annotations(0).size());
            check(tools::addLine(*doc, 0, QPointF(100, 700), QPointF(200, 650), Qt::black, 2, true) && int(doc->annotations(0).size()) == n0 + 1,
                  "an arrow is added as a layer");
            const AnnotInfo ar = doc->annotations(0).last();
            tools::LineShape ln;
            check(tools::decodeLineLayer(ar.layer, ar.rect, &ln) && QLineF(ln.a, QPointF(100, 700)).length() < 0.5 && ln.arrow,
                  "the arrow's ends are known");
            doc->setAnnotationRect(0, ar.index, ar.rect.translated(30, 0));
            const AnnotInfo moved = doc->annotations(0).value(ar.index);
            tools::LineShape ln2;
            check(tools::decodeLineLayer(moved.layer, moved.rect, &ln2) && QLineF(ln2.a, QPointF(130, 700)).length() < 0.5, "moved, its ends move with it");
            ln2.color = Qt::red;
            ln2.b = QPointF(260, 600);
            const int again = tools::addLineLayer(*doc, 0, ln2, ar.index);
            tools::LineShape ln3;
            check(again >= 0 && int(doc->annotations(0).size()) == n0 + 1 && tools::decodeLineLayer(doc->annotations(0).value(again).layer, doc->annotations(0).value(again).rect, &ln3) &&
                      ln3.color == QColor(Qt::red) && QLineF(ln3.b, QPointF(260, 600)).length() < 0.5 && !tools::isTextLayer(doc->annotations(0).value(again).layer),
                  "its end dragged and its colour changed, it is the same one arrow");
        }
        {
            tools::TextStyle ltr;
            ltr.direction = Qt::LeftToRight;
            tools::TextStyle back2;
            const int li = tools::addTextBox(*doc, 0, QRectF(300, 600, 120, 30), QStringLiteral("abc"), ltr);
            check(li >= 0 && tools::decodeTextStyle(doc->annotations(0).value(li).layer, &back2) && back2.direction == Qt::LeftToRight &&
                      tools::TextStyle().direction == Qt::RightToLeft,
                  "a text box keeps its writing direction (right to left unless chosen)");
        }
        // a picture is a layer too: added, moved, described for screen readers
        {
            QImage pic(120, 60, QImage::Format_RGB32);
            pic.fill(QColor(20, 40, 200));
            const QRectF at(60, 500, 120, 60), moved(60, 600, 120, 60);
            const int n = int(doc->annotations(0).size());
            check(tools::addImage(*doc, 0, at, pic) && int(doc->annotations(0).size()) == n + 1, "add a picture as a layer");
            const int pi = n;
            const AnnotInfo pinfo = doc->annotations(0).value(pi);
            check(pinfo.layer == tools::imageLayerTag() && !tools::isTextLayer(pinfo.layer), "the picture layer is marked as a picture");
            tools::TextStyle none;
            check(!tools::decodeTextStyle(pinfo.layer, &none), "a picture is not taken for a text box");
            check(inkIn(at) > 1000, QStringLiteral("the picture is drawn (%1)").arg(inkIn(at)));
            check(doc->setAnnotationRect(0, pi, moved) && inkIn(moved) > 1000 && inkIn(at) < 50, "the picture moves");
            check(doc->setAnnotationContents(0, pi, QStringLiteral("לוגו החברה")) && doc->annotations(0).value(pi).contents == QStringLiteral("לוגו החברה"),
                  "the picture gets a description");
            doc->removeAnnotation(0, pi);
        }
        const QSizeF fit = tools::textBoxSize(QStringLiteral("Hello world"), ts);
        check(fit.width() > 60 && fit.width() < 150 && fit.height() > 14 && fit.height() < 30,
              QStringLiteral("text box size %1 x %2").arg(fit.width()).arg(fit.height()));
    }
    tools::WatermarkOptions wm;
    wm.text = QStringLiteral("טיוטה");
    check(tools::addWatermark(*doc, wm), "watermark");
    tools::HeaderFooterOptions hf;
    hf.footerCenter = QStringLiteral("עמוד {page} מתוך {pages}");
    check(tools::addHeaderFooter(*doc, hf), "page numbers");
    QString err;
    check(doc->saveAs(out.filePath("edited.pdf"), &err), "save edited.pdf " + err);

    // ---- reopen saved file
    auto re = PdfDocument::open(out.filePath("edited.pdf"), {}, &st);
    check(re && re->pageCount() == pages, "reopen edited.pdf");
    if (re) check(re->pageText(0).contains(QStringLiteral("עמוד")) || re->pageText(0).contains(QStringLiteral("דומע")), "footer text is extractable");

    // ---- page operations
    auto ops = PdfDocument::open(in, {}, &st);
    ops->rotatePages({0}, 1);
    ops->insertBlankPage(0, {595, 842});
    check(ops->pageCount() == pages + 1, "insert blank page");
    ops->deletePages({0});
    check(ops->pageCount() == pages, "delete page");
    if (pages > 1) check(ops->movePages({pages - 1}, 0), "move page");
    auto ex = ops->extractPages({0});
    check(ex && ex->pageCount() == 1, "extract page");
    check(ops->saveAs(out.filePath("ops.pdf"), &err), "save ops.pdf");

    // ---- redaction
    auto red = PdfDocument::open(in, {}, &st);
    QString word;
    for (const QString& w : red->pageText(0).split(QRegularExpression("\\s+"), Qt::SkipEmptyParts))
        if (w.size() >= 4) {
            word = w;
            break;
        }
    if (!word.isEmpty()) {
        auto hits = red->search(word, false, false);
        QMap<int, QVector<QRectF>> marks;
        for (const auto& h : hits) {
            marks[h.page] += h.rects;
            for (const QRectF& r : h.rects)
                printf("    hit p%d [%.0f,%.0f %.0fx%.0f]\n", h.page + 1, r.x(), r.y(), r.width(), r.height());
        }
        RedactionResult rr;
        check(applyRedactions(*red, marks, RedactMode::RemoveObjects, Qt::black, &rr), QStringLiteral("redact \"%1\" (%2 hits)").arg(word).arg(hits.size()));
        check(red->search(word, false, false).isEmpty(), "redacted word is gone from text layer");
        red->saveAs(out.filePath("redacted.pdf"), &err);
        QByteArray raw = readAll(out.filePath("redacted.pdf"));
        check(!raw.isEmpty(), "save redacted.pdf");
    }

    // ---- copies of a redacted word: tags, bookmark, details, thumbnail, private data, form value, comment
    {
        const QByteArray content = "/P <</MCID 0>> BDC BT /F1 14 Tf 72 700 Td (SECRETA 312345678) Tj ET EMC\nBT /F1 14 Tf 72 600 Td (Public) Tj ET";
        const QByteArray pdf =
            "%PDF-1.7\n1 0 obj <</Type/Catalog/Pages 2 0 R/MarkInfo<</Marked true>>/StructTreeRoot 6 0 R/Outlines 8 0 R/AcroForm<</Fields[11 0 R 14 0 R]>>>> endobj\n"
            "2 0 obj <</Type/Pages/Kids[3 0 R]/Count 1>> endobj\n"
            "3 0 obj <</Type/Page/Parent 2 0 R/MediaBox[0 0 612 792]/StructParents 0/Resources<</Font<</F1 5 0 R>>>>/Contents 4 0 R"
            "/PieceInfo<</X<</Private(SECRETA)>>>>/Thumb 10 0 R/Annots[11 0 R 12 0 R 13 0 R 14 0 R]>> endobj\n"
            "4 0 obj <</Length " + QByteArray::number(content.size()) + ">>\nstream\n" + content + "\nendstream endobj\n"
            "5 0 obj <</Type/Font/Subtype/Type1/BaseFont/Helvetica/Encoding/WinAnsiEncoding>> endobj\n"
            "6 0 obj <</Type/StructTreeRoot/K 7 0 R/ParentTree<</Nums[0[7 0 R]]>>>> endobj\n"
            "7 0 obj <</Type/StructElem/S/P/P 6 0 R/Pg 3 0 R/K 0/ActualText(Name: SECRETA)>> endobj\n"
            "8 0 obj <</Type/Outlines/First 9 0 R/Last 9 0 R/Count 1>> endobj\n"
            "9 0 obj <</Title(About SECRETA 312-345678)/Parent 8 0 R/Dest[3 0 R/Fit]>> endobj\n"
            "10 0 obj <</Width 7/Height 1/ColorSpace/DeviceGray/BitsPerComponent 8/Length 7>>\nstream\nSECRETA\nendstream endobj\n"
            "11 0 obj <</Type/Annot/Subtype/Widget/FT/Tx/T(id)/V(SECRETA in a field)/Rect[60 690 300 720]/P 3 0 R/F 4>> endobj\n"
            "12 0 obj <</Type/Annot/Subtype/Highlight/Rect[60 690 300 720]/QuadPoints[60 720 300 720 60 690 300 690]/C[1 1 0]/Contents(SECRETA in a comment)/Popup 13 0 R/F 4>> endobj\n"
            "13 0 obj <</Type/Annot/Subtype/Popup/Rect[400 100 500 200]/Parent 12 0 R>> endobj\n"
            "14 0 obj <</Type/Annot/Subtype/Widget/FT/Tx/T(other)/V(stays)/Rect[60 400 300 420]/P 3 0 R/F 4>> endobj\n"
            "15 0 obj <</Title(SECRETA letter)/Author(Dana)>> endobj\n"
            "trailer <</Root 1 0 R/Info 15 0 R/Size 16>>\n%%EOF\n";
        auto d = PdfDocument::fromData(pdf, {}, &st);
        check(d != nullptr, "open the document with hidden copies");
        if (d) {
            QMap<int, QVector<QRectF>> marks;
            for (const auto& h : d->search("SECRETA 312345678", false, false)) marks[h.page] += h.rects;
            RedactionResult rr;
            check(!marks.isEmpty() && applyRedactions(*d, marks, RedactMode::RemoveObjects, Qt::black, &rr), "redact it");
            // everything in the file, unpacked
            QPDF q;
            const QByteArray saved = d->saveToBytes();
            q.processMemoryFile("redacted", saved.constData(), size_t(saved.size()));
            std::string all;
            for (auto& o : q.getAllObjects()) {
                all += o.unparseResolved() + "\n";
                if (o.isStream()) {
                    auto b = o.getStreamData(qpdf_dl_generalized);
                    all.append(reinterpret_cast<const char*>(b->getBuffer()), b->getSize());
                }
            }
            check(all.find("SECRET") == std::string::npos && all.find("345678") == std::string::npos, "no copy of the redacted words is left in the file");
            check(all.find("(stays)") != std::string::npos && all.find("(id)") == std::string::npos,
                  "a field elsewhere stays, the covered field is gone");
            check(d->pageText(0).contains("Public"), "the rest of the page stays");
        }
    }

    // ---- a picture blacked out in part: its old pixels are not left in the file, wherever it is listed
    for (bool inherited : {false, true}) {
        QByteArray pixels;
        while (pixels.size() < 2000) pixels += "IMGSECRETPIXELS!";
        pixels.truncate(2000);
        const QByteArray res = "/Resources<</Font<</F1 5 0 R>>/XObject<</Im0 6 0 R>>>>";
        const QByteArray content = "q 400 0 0 80 60 650 cm /Im0 Do Q BT /F1 14 Tf 72 680 Td (SECRETA) Tj 200 -300 Td (Public) Tj ET";
        const QByteArray pdf = "%PDF-1.7\n1 0 obj <</Type/Catalog/Pages 2 0 R>> endobj\n2 0 obj <</Type/Pages/Kids[3 0 R]/Count 1" + (inherited ? res : QByteArray()) +
                               ">> endobj\n3 0 obj <</Type/Page/Parent 2 0 R/MediaBox[0 0 612 792]" + (inherited ? QByteArray() : res) + "/Contents 4 0 R>> endobj\n4 0 obj <</Length " +
                               QByteArray::number(content.size()) + ">>\nstream\n" + content + "\nendstream endobj\n5 0 obj <</Type/Font/Subtype/Type1/BaseFont/Helvetica>> endobj\n"
                               "6 0 obj <</Type/XObject/Subtype/Image/Width 100/Height 20/ColorSpace/DeviceGray/BitsPerComponent 8/Length 2000>>\nstream\n" + pixels +
                               "\nendstream endobj\ntrailer <</Root 1 0 R/Size 7>>\n%%EOF\n";
        auto d = PdfDocument::fromData(pdf, {}, &st);
        QMap<int, QVector<QRectF>> marks;
        if (d)
            for (const auto& h : d->search("SECRETA", false, false)) marks[h.page] += h.rects;
        const bool ok = d && !marks.isEmpty() && applyRedactions(*d, marks, RedactMode::RemoveObjects, Qt::black);
        std::string all;
        if (ok) {
            QPDF q;
            const QByteArray saved = d->saveToBytes();
            q.processMemoryFile("redacted", saved.constData(), size_t(saved.size()));
            for (auto& o : q.getAllObjects())
                if (o.isStream()) {
                    auto b = o.getStreamData(qpdf_dl_generalized);
                    all.append(reinterpret_cast<const char*>(b->getBuffer()), b->getSize());
                }
        }
        check(ok && all.find("IMGSECRET") == std::string::npos && all.find("SECRETA") == std::string::npos && d->pageText(0).contains("Public"),
              inherited ? "blacked-out picture (listed for all pages): the old pixels are gone" : "blacked-out picture: the old pixels are gone");
    }

    // ---- the order of a mixed line: from how it is written to how it is drawn, and back
    for (const auto& [logical, visual] : std::initializer_list<std::pair<const char16_t*, const char16_t*>>{
             {u"שאלה מספר 1: (4 נק׳) כאשר A=0", u"A=0 רשאכ (׳קנ 4) :1 רפסמ הלאש"},
             {u"ביום 01/02/2026 בשעה 12:30", u"12:30 העשב 01/02/2026 םויב"},
             {u"הנחה של 50% (עד 1,000 ₪)", u"(₪ 1,000 דע) 50% לש החנה"},
             {u"הנגדים R1 ו-R2 (ראו איור 3)", u"(3 רויא ואר) R2-ו R1 םידגנה"},
             {u"סעיף (א) וסעיף (2)", u"(2) ףיעסו (א) ףיעס"},
             {u"טלפון 03-1234567.", u".03-1234567 ןופלט"},
             {u"מתח הקבל – Vc [V]", u"Vc [V] – לבקה חתמ"},
             {u"נגד (ראו R2) ומתח", u"חתמו (R2 ואר) דגנ"}}) {
        const QString l = QString::fromUtf16(logical), v = QString::fromUtf16(visual);
        const QString lv = textedit::logicalToVisual(l, true), vl = textedit::visualToLogical(v, true);
        check(lv == v, "drawn: " + l + (lv == v ? QString() : " -> " + lv));
        check(vl == l, "read: " + v + (vl == l ? QString() : " -> " + vl));
    }

    check(textedit::turnBrackets(QStringLiteral("סעיף )4 נק'( וגם )ב(")) == QStringLiteral("סעיף (4 נק') וגם (ב)"), "brackets the wrong way round are turned");
    for (const char16_t* same : {u"א) שלום (הערה", u"(א) שלום (ב)", u"1) אחת 2) שתיים", u"f(x) = (a) ו-(b)"})
        check(textedit::turnBrackets(QString::fromUtf16(same)) == QString::fromUtf16(same), "brackets left alone: " + QString::fromUtf16(same));

    // ---- Hebrew is read, found and copied as it is seen: brackets, colons and numbers on their right side
    {
        auto d = tools::textToPdf(QStringLiteral("שאלה מספר 1: (4 נק׳) כאשר A=0"), QFont("Arial", 12), QSizeF(595, 842), 56);
        const QString t = d->readableText(0);
        check(t.contains(QStringLiteral("מספר 1:")) && t.contains(QStringLiteral("(4 נק׳)")) && t.contains(QStringLiteral("A=0")), "Hebrew is read as it is seen: " + t.simplified());
        for (const char16_t* q : {u"שאלה מספר 1", u"(4 נק')", u"A=0"})
            check(!d->search(QString::fromUtf16(q), false, false).isEmpty(), "found: " + QString::fromUtf16(q));
    }

    // ---- signs that a font keeps under ordinary letters: read by the font's table or by their shape,
    // found, brought to Word, and not lost when a word beside them is edited
    {
        // Times New Roman, whole, as a "formula font": its ohm, tau, plus-minus, infinity, arrow and "A" say they are X x ! 3 " A
        QFile times("C:/Windows/Fonts/times.ttf");
        const QByteArray ttf = times.open(QIODevice::ReadOnly) ? times.readAll() : QByteArray();
        const QRawFont raw(ttf, 100);
        if (raw.isValid()) {
            const QString signs = QStringLiteral("\u03A9\u03C4\u00B1\u221E\u2192A"), letters = QStringLiteral("Xx!3\"A");
            QByteArray hex, map;
            for (int i = 0; i < signs.size(); ++i) {
                const QByteArray g = QByteArray::number(raw.glyphIndexesForString(signs.mid(i, 1)).value(0), 16).rightJustified(4, '0');
                hex += "<" + g + "> Tj 14 0 Td ";
                map += "<" + g + "> <" + QByteArray::number(letters[i].unicode(), 16).rightJustified(4, '0') + "> ";
            }
            const QByteArray cmap = "/CIDInit /ProcSet findresource begin 12 dict begin begincmap /CMapName /X def /CMapType 2 def 1 begincodespacerange <0000> <FFFF> endcodespacerange 6 beginbfchar " +
                                    map + "endbfchar endcmap end end";
            const QByteArray content = "BT /F1 12 Tf 72 700 Td (The value of) Tj 72 0 Td /F2 12 Tf " + hex + "ET BT /F1 12 Tf 236 700 Td (is given) Tj ET\n"
                                       "BT /F3 12 Tf 72 660 Td (W t \\245) Tj ET BT /F1 12 Tf 72 620 Td (X marks the 3 places) Tj ET\n";
            auto stream = [](const QByteArray& d, const QByteArray& more = {}) { return "<</Length " + QByteArray::number(d.size()) + more + ">>\nstream\n" + d + "\nendstream"; };
            QList<QByteArray> objs{"<</Type/Catalog/Pages 2 0 R>>", "<</Type/Pages/Kids[3 0 R]/Count 1>>",
                                   "<</Type/Page/Parent 2 0 R/MediaBox[0 0 612 792]/Contents 4 0 R/Resources<</Font<</F1 5 0 R/F2 6 0 R/F3 11 0 R>>>>>>", stream(content),
                                   "<</Type/Font/Subtype/Type1/BaseFont/Helvetica/Encoding/WinAnsiEncoding>>",
                                   "<</Type/Font/Subtype/Type0/BaseFont/AAAAAA+TestMath/Encoding/Identity-H/DescendantFonts[7 0 R]/ToUnicode 10 0 R>>",
                                   "<</Type/Font/Subtype/CIDFontType2/BaseFont/AAAAAA+TestMath/CIDSystemInfo<</Registry(Adobe)/Ordering(Identity)/Supplement 0>>/CIDToGIDMap/Identity/DW 700/FontDescriptor 8 0 R>>",
                                   "<</Type/FontDescriptor/FontName/AAAAAA+TestMath/Flags 4/FontBBox[-500 -300 1500 1000]/ItalicAngle 0/Ascent 900/Descent -200/CapHeight 700/StemV 80/FontFile2 9 0 R>>",
                                   stream(ttf, "/Length1 " + QByteArray::number(ttf.size())), stream(cmap),
                                   "<</Type/Font/Subtype/Type1/BaseFont/Symbol>>"};
            QByteArray pdf = "%PDF-1.7\n";
            for (int i = 0; i < objs.size(); ++i) pdf += QByteArray::number(i + 1) + " 0 obj\n" + objs[i] + "\nendobj\n";
            pdf += "trailer <</Root 1 0 R/Size 12>>\n%%EOF\n";
            auto d = PdfDocument::fromData(pdf, {}, &st);
            QString t = d ? d->readableText(0) : QString();
            t.remove(' ');
            check(t.contains(signs), "signs are read by their shape: " + t.simplified());
            check(t.contains(QStringLiteral("Xmarksthe3places")), "ordinary letters are left alone");
            check(d && !d->search(QStringLiteral("\u03A9"), true, false).isEmpty() && !d->search(QStringLiteral("\u221E"), false, false).isEmpty(), "signs are found");
            const QString docx = out.filePath("signs.docx");
            check(d && convert::pdfToDocx(*d, docx, &err), "signs to Word " + err);
            const QString body = QString::fromUtf8(QZipReader(docx).fileData("word/document.xml"));
            check(body.contains(QStringLiteral("\u03A9")) && body.contains(QStringLiteral("\u2192")), "the signs are in the Word file");
            // a word more in the line: the signs stay signs, and what follows moves along
            if (d) {
                textedit::ReplaceOptions ro;
                auto para = textedit::paragraphAt(*d, 0, QPointF(90, 792 - 703));
                check(para.valid() && para.text.contains(QStringLiteral("\u03A9")), "signs are seen while editing: " + para.text);
                QString text = para.text;
                text.replace(QStringLiteral("The value"), QStringLiteral("The new value"));
                textedit::replaceParagraph(*d, para, text);
                QString after;
                for (const layout::Line& l : layout::pageLines(*d, 0)) after += l.text;
                after.remove(' ');
                check(after.contains(QStringLiteral("Thenewvalueof") + signs + QStringLiteral("isgiven")), "a word added beside signs: " + after.simplified());
            }
        }
    }
    // a file that lies about its digits (its "3" and "4" say they are "1") is read as it looks
    if (QFile::exists(QStringLiteral("testdata/pdfs/gov_id_procedure.pdf"))) {
        auto d = PdfDocument::open(QStringLiteral("testdata/pdfs/gov_id_procedure.pdf"), {}, &st);
        const QString t = d ? d->readableText(0) : QString();
        check(t.contains(QStringLiteral("לסעיף 24 לחוק")) && t.contains(QStringLiteral("1.13.0001")) && t.contains(QStringLiteral("1.4.3.")), "digits are read as they are drawn");
        const QString once = convert::pdfToMarkdown(*d), twice = convert::pdfToMarkdown(*PdfDocument::open(QStringLiteral("testdata/pdfs/gov_id_procedure.pdf"), {}, &st));
        check(once == twice && !once.isEmpty(), "the same file gives the same result every time");
    }
    // recognized text: a year that is joined to a Hebrew word is not turned around
    {
        QImage img(1000, 200, QImage::Format_RGB32);
        img.fill(Qt::white);
        QPainter pt(&img);
        QFont f("Arial");
        f.setPixelSize(48);
        pt.setFont(f);
        QTextOption o(Qt::AlignRight | Qt::AlignAbsolute);
        o.setTextDirection(Qt::RightToLeft);
        pt.drawText(QRectF(20, 60, 960, 90), QStringLiteral("חוק חדש משנת תשע\"ב-2012 לאזרח"), o);
        pt.end();
        const QString png = out.filePath("year.png");
        img.save(png);
        QString e;
        auto d = tools::imagesToPdf({png}, QSizeF(500, 100), 0, &e);
        if (d && defaultOcrLanguage().contains("heb")) {
            ocrDocument(*d, {0}, defaultOcrLanguage(), 200, {}, &e);
            const QString t = d->readableText(0);
            check(t.contains(QStringLiteral("2012")) && !t.contains(QStringLiteral("2102")), "a year in recognized Hebrew: " + t.simplified() + e);
        }
    }
    // Hebrew from an old Mac: the letters, the punctuation, the digits and the brackets are under other codes
    {
        // "(a book, 1948)." in Hebrew, drawn from the left: . ) 1948 , r p s (
        const QByteArray content = "BT /F1 12 Tf 72 700 Td (\\256\\2501948 \\254\\370\\364\\361\\251) Tj 0 -20 Td (\\372\\351\\370\\341\\362\\340 \\355\\351\\354\\351\\356 \\344\\341\\370\\344) Tj 0 -20 Td (\\372\\351\\370\\341\\362\\340 \\355\\351\\354\\351\\356 \\344\\341\\370\\344) Tj ET\n";
        const QByteArray pdf = "%PDF-1.7\n1 0 obj <</Type/Catalog/Pages 2 0 R>> endobj\n2 0 obj <</Type/Pages/Kids[3 0 R]/Count 1>> endobj\n"
                               "3 0 obj <</Type/Page/Parent 2 0 R/MediaBox[0 0 612 792]/Contents 4 0 R/Resources<</Font<</F1 5 0 R>>>>>> endobj\n4 0 obj <</Length " +
                               QByteArray::number(content.size()) + ">>\nstream\n" + content +
                               "\nendstream endobj\n5 0 obj <</Type/Font/Subtype/Type1/BaseFont/Helvetica/Encoding/MacRomanEncoding>> endobj\ntrailer <</Root 1 0 R/Size 6>>\n%%EOF\n";
        auto d = PdfDocument::fromData(pdf, {}, &st);
        const QString t = d ? d->readableText(0) : QString();
        check(t.contains(QStringLiteral("(ספר, 1948).")) && t.contains(QStringLiteral("הרבה מילים")), "old Mac Hebrew: " + t.simplified());
        check(d && !d->search(QStringLiteral("הרבה מילים"), false, false).isEmpty(), "old Mac Hebrew is found");
    }
    // replacing in many lines of a page at once
    {
        auto d = tools::textToPdf(QStringLiteral("שורה ראשונה עם כלב\nשורה שנייה עם כלב וכלב\nשורה שלישית בלי\nשורה רביעית עם כלב"), QFont("Arial", 12), QSizeF(595, 842), 56);
        const int n = textedit::replaceAll(*d, QStringLiteral("כלב"), QStringLiteral("כלב גדול"), {});
        const QString t = d->readableText(0);
        check(n == 4 && t.count(QStringLiteral("כלב גדול")) == 4 && !t.contains(QStringLiteral("גדול גדול")), QStringLiteral("replace all, several lines (%1): ").arg(n) + t.simplified());
        check(d->undo() && !d->readableText(0).contains(QStringLiteral("גדול")), "one undo takes all of it back");
    }

    // fonts whose maker does not allow them inside files
    {
        check(fontRight(quint16(0x0002)) == FontRight::Forbidden && fontRight(quint16(0x0200)) == FontRight::Forbidden && fontRight(quint16(0x0008)) == FontRight::Free &&
                  fontRight(quint16(0x0004)) == FontRight::Free && fontRight(quint16(0x000A)) == FontRight::Free && fontRight(quint16(0x0100)) == FontRight::WholeOnly,
              "what a font allows is read");
        // Arial under another name, that says "do not embed" (or: only whole)
        QFile f("C:/Windows/Fonts/arial.ttf");
        QByteArray data = f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
        const int tables = data.size() > 12 ? quint8(data[4]) << 8 | quint8(data[5]) : 0;
        int os2 = 0;
        for (int i = 0; i < tables; ++i)
            if (data.mid(12 + i * 16, 4) == "OS/2") os2 = int(quint8(data[12 + i * 16 + 8]) << 24 | quint8(data[12 + i * 16 + 9]) << 16 | quint8(data[12 + i * 16 + 10]) << 8 | quint8(data[12 + i * 16 + 11]));
        if (os2) {
            auto with = [&](char high, char low) {
                QByteArray d = data;
                d[os2 + 8] = high;
                d[os2 + 9] = low;
                d.replace(QByteArray("\0A\0r\0i\0a\0l", 10), QByteArray("\0Q\0z\0i\0a\0l", 10));
                d.replace("Arial", "Qzial");
                return d;
            };
            check(ttf::parse(with(0, 2)).right == FontRight::Forbidden && ttf::parse(with(1, 0)).right == FontRight::WholeOnly && ttf::parse(data).right != FontRight::Forbidden, "the right of a font file");
            const ttf::Font whole = ttf::parse(with(1, 0));
            check(ttf::subset(whole, {5, 6}).size() == whole.data.size(), "a font that may only be embedded whole is not cut");
            const int id = QFontDatabase::addApplicationFontFromData(with(0, 2));
            if (id >= 0 && QFontDatabase::applicationFontFamilies(id).contains("Qzial")) {
                check(fontRight(QFont("Qzial")) == FontRight::Forbidden && embeddable(QFont("Qzial")).family() == "Arial", "a forbidden font is replaced");
                auto d = tools::textToPdf(QStringLiteral("no such font inside"), QFont("Qzial", 12), QSizeF(595, 842), 56);
                const QString file = out.filePath("font.pdf");
                d->saveAs(file);
                check(!readAll(file).contains("Qzial"), "a forbidden font is not in the file");
                QFontDatabase::removeApplicationFont(id);
            } else check(false, "the test font could not be installed");
        }
    }

    // an open book: the side of the binding from the words or from the file, two pages and a cover as it asks
    {
        const auto he = tools::textToPdf(QStringLiteral("ספר עברי עם כמה מילים בעברית and some English words בתוך הטקסט"), QFont("Arial", 12), QSizeF(595, 842), 56);
        const auto en = tools::textToPdf(QStringLiteral("An English book with enough words in it to know which way it is read"), QFont("Arial", 12), QSizeF(595, 842), 56);
        check(he->book(false).rtl && !en->book(true).rtl, "a Hebrew book is bound on the right, an English one on the left");
        const QByteArray pdf = "%PDF-1.7\n1 0 obj <</Type/Catalog/Pages 2 0 R/PageLayout/TwoPageRight/ViewerPreferences<</Direction/R2L>>>> endobj\n"
                               "2 0 obj <</Type/Pages/Kids[3 0 R]/Count 1>> endobj\n3 0 obj <</Type/Page/Parent 2 0 R/MediaBox[0 0 612 792]>> endobj\ntrailer <</Root 1 0 R/Size 4>>\n%%EOF\n";
        const auto d = PdfDocument::fromData(pdf, {}, &st);
        const PdfDocument::Book b = d ? d->book(false) : PdfDocument::Book();
        check(b.rtl && b.twoPages && b.cover, "a file that asks for two pages with a cover");
    }

    // the same word twice in a Hebrew line keeps its own place: in "R = 2 , R = 8" the first R is the left one
    {
        auto d = tools::textToPdf(QStringLiteral("יש שם big cats and big dogs ביחד"), QFont("Arial", 12), QSizeF(595, 842), 56);
        QVector<double> at;
        for (const layout::Line& l : layout::pageLines(*d, 0))
            for (const layout::WordBox& w : l.words)
                if (w.text == QLatin1String("big")) at << w.rect.left();
        check(at.size() == 2 && at[0] < at[1], QStringLiteral("repeated letters in a Hebrew line are in their places (%1: %2, %3) ").arg(at.size()).arg(at.value(0)).arg(at.value(1)) + d->readableText(0));
    }

    // ---- to Word: a drawing and a fraction are pictures, lists keep their own letters and numbers
    {
        const QByteArray content =
            "BT /F1 12 Tf 72 740 Td (b. The second item of the list) Tj 0 -20 Td (c. The third item of the list) Tj 0 -30 Td (7. A list that begins at seven) Tj ET\n"
            "1 w 100 600 m 140 600 l 150 610 l 160 590 l 170 610 l 180 590 l 190 600 l 240 600 l 240 540 l 100 540 l 100 600 l S\n"
            "BT /F1 10 Tf 155 615 Td (10 k) Tj ET\n"
            "BT /F1 12 Tf 300 460 Td (V =) Tj 32 9 Td (R1) Tj 0 -18 Td (R2) Tj ET 328 463 m 350 463 l S\n"
            "BT /F1 12 Tf 72 400 Td (A line of ordinary text that ends the page.) Tj ET\n";
        const QByteArray pdf = "%PDF-1.7\n1 0 obj <</Type/Catalog/Pages 2 0 R>> endobj\n2 0 obj <</Type/Pages/Kids[3 0 R]/Count 1>> endobj\n"
                               "3 0 obj <</Type/Page/Parent 2 0 R/MediaBox[0 0 612 792]/Contents 4 0 R/Resources<</Font<</F1 5 0 R>>>>>> endobj\n4 0 obj <</Length " +
                               QByteArray::number(content.size()) + ">>\nstream\n" + content +
                               "\nendstream endobj\n5 0 obj <</Type/Font/Subtype/Type1/BaseFont/Helvetica/Encoding/WinAnsiEncoding>> endobj\ntrailer <</Root 1 0 R/Size 6>>\n%%EOF\n";
        auto d = PdfDocument::fromData(pdf, {}, &st);
        const QString docx = out.filePath("drawing.docx");
        check(d && convert::pdfToDocx(*d, docx, &err), "drawing, fraction and lists to Word " + err);
        QZipReader zip(docx);
        const QString body = QString::fromUtf8(zip.fileData("word/document.xml")), lists = QString::fromUtf8(zip.fileData("word/numbering.xml"));
        int pictures = 0;
        for (const auto& f : zip.fileInfoList()) pictures += f.filePath.startsWith("word/media/");
        check(pictures == 2 && !body.contains("10 k") && !body.contains(">R1<") && body.contains("ordinary text"), QStringLiteral("the drawing and the fraction are pictures (%1)").arg(pictures));
        check(lists.contains("lowerLetter") && lists.contains("<w:start w:val=\"2\"/>") && lists.contains("<w:start w:val=\"7\"/>"), "lists begin where they began (b, 7)");
    }

    // ---- editing one word leaves the rest of the page as it is drawn: letter spacing, colours, other fonts
    {
        const QByteArray content =
            "BT /F1 12 Tf 4 Tc 72 720 Td (Spaced letters) Tj 0 Tc ( follow) Tj ET\n"
            "/Sep cs 0 scn 72 600 100 40 re B\n"                       // white in a colour space of its own
            "BT /F1 12 Tf 1 0 0 1 72 560 Tm [(Change) -300 (this) -300 (word)] TJ 80 Tz ( and keep) Tj 100 Tz ( these) Tj 0 -20 Td (Next line) Tj ET\n";
        const QByteArray pdf =
            "%PDF-1.7\n1 0 obj <</Type/Catalog/Pages 2 0 R>> endobj\n2 0 obj <</Type/Pages/Kids[3 0 R]/Count 1>> endobj\n"
            "3 0 obj <</Type/Page/Parent 2 0 R/MediaBox[0 0 612 792]/Contents 4 0 R/Resources<</Font<</F1 5 0 R>>/ColorSpace<</Sep[/Separation/Spot/DeviceGray"
            "<</FunctionType 2/Domain[0 1]/C0[1]/C1[0]/N 1>>]>>>>>> endobj\n4 0 obj <</Length " + QByteArray::number(content.size()) + ">>\nstream\n" + content +
            "\nendstream endobj\n5 0 obj <</Type/Font/Subtype/Type1/BaseFont/Helvetica/Encoding/WinAnsiEncoding>> endobj\ntrailer <</Root 1 0 R/Size 6>>\n%%EOF\n";
        auto d = PdfDocument::fromData(pdf, {}, &st);
        check(d && pagecontent::unmatchedPages(*d).isEmpty(), "the page's content is followed");
        if (d) {
            const QImage was = d->render(0, 2.0);
            bool refused = false;
            QObject::connect(d.get(), &PdfDocument::editRefused, d.get(), [&] { refused = true; });
            const auto line = textedit::lineAt(*d, 0, QPointF(90, 792 - 564), true);
            QString t = line.text;
            t.replace("word", "text");
            check(line.valid() && t != line.text && textedit::replaceLine(*d, line, t) != textedit::EditResult::Failed && !refused, "change a word");
            const QImage now = d->render(0, 2.0);
            int elsewhere = 0;
            for (int y = 0; y < was.height(); ++y)
                for (int x = 0; x < was.width(); ++x)
                    if ((y < 2 * (792 - 580) || y > 2 * (792 - 552)) && std::abs(qGray(was.pixel(x, y)) - qGray(now.pixel(x, y))) > 60) ++elsewhere;
            check(elsewhere == 0, QStringLiteral("the rest of the page is as it was (%1 points differ)").arg(elsewhere));
            check(d->pageText(0).contains("text") && !d->pageText(0).contains("word") && d->undo() && d->pageText(0).contains("word"), "the word changed, and undo brings it back");
            // moving, and taking letters out of the middle of a text
            const int n = int(d->pageObjects(0).size());
            check(n > 4 && d->translatePageObject(0, 1, QPointF(0, 30)) && d->pageObjects(0).size() == n, "move a text object");
            QMap<int, QVector<QRectF>> marks;
            for (const auto& h : d->search("etters", false, false)) marks[0] += h.rects;
            check(applyRedactions(*d, marks, RedactMode::RemoveObjects, Qt::black) && d->pageText(0).contains("Spaced") && !d->pageText(0).contains("etter"),
                  "blacking out letters leaves the letters beside them: " + d->pageText(0).simplified().left(60));
        }
    }

    // ---- encryption
    qpdftools::EncryptOptions eo;
    eo.userPassword = "1234";
    eo.ownerPassword = "owner-secret";
    auto enc = qpdftools::encrypt(readAll(in), {}, eo);
    check(enc.ok(), "encrypt AES-256 " + enc.error);
    auto encDoc = PdfDocument::fromData(enc.data, {}, &st);
    check(!encDoc && st == PdfDocument::OpenStatus::PasswordRequired, "encrypted file needs password");
    encDoc = PdfDocument::fromData(enc.data, "1234", &st);
    check(encDoc != nullptr, "open with user password");
    auto dec = qpdftools::decrypt(enc.data, "owner-secret");
    check(dec.ok(), "decrypt with owner password");
    auto opt = qpdftools::optimize(readAll(in), {}, {});
    check(opt.ok(), QStringLiteral("optimize %1 -> %2 bytes").arg(readAll(in).size()).arg(opt.data.size()));
    int removed = 0;
    auto san = qpdftools::sanitize(readAll(in), {}, {}, &removed);
    check(san.ok(), QStringLiteral("sanitize (%1 removed)").arg(removed));

    // ---- signatures
    QString pfx = out.filePath("test-id.pfx");
    QFile::remove(pfx);
    check(Certificate::createSelfSigned(QStringLiteral("ישראל ישראלי"), "test@example.com", "Yeria Test", "1234", 2, pfx, &err), "create self-signed ID " + err);
    Certificate cert = Certificate::fromPfx(pfx, "wrong", &err);
    check(cert.isNull(), "wrong PIN rejected");
    err.clear();
    cert = Certificate::fromPfx(pfx, "1234", &err);
    check(!cert.isNull(), "open ID with PIN " + err);
    if (!cert.isNull()) {
        SignOptions so;
        so.page = 0;
        so.viewRect = QRectF(350, 700, 200, 60);
        so.reason = QStringLiteral("אני מאשר");
        so.location = QStringLiteral("ירושלים");
        QByteArray signedBytes = signPdf(readAll(out.filePath("edited.pdf")), cert, so, &err);
        check(!signedBytes.isEmpty(), "sign (PAdES, visible) " + err);
        QFile f(out.filePath("signed.pdf"));
        f.open(QIODevice::WriteOnly);
        f.write(signedBytes);
        f.close();
        auto vs = verifySignatures(signedBytes);
        check(vs.size() == 1 && vs[0].integrityOk, "verify: integrity " + (vs.isEmpty() ? QString() : vs[0].error));
        check(!vs.isEmpty() && vs[0].coversWholeDocument, "verify: covers whole document");
        check(!vs.isEmpty() && !vs[0].certificateTrusted, "verify: self-signed reported as not trusted");
        // content hidden in the only place a signature does not cover: beside its own digits
        {
            QByteArray forged = signedBytes;
            const qsizetype lt = forged.indexOf("/Contents <", forged.lastIndexOf("/ByteRange")) + 10;
            const qsizetype gt = forged.indexOf('>', lt);
            const QByteArray hidden = "> /Evil (pay Mallory) ";
            check(lt > 10 && gt - lt > 2000 && forged.mid(gt - 200, 200).count('0') == 200, "the signature has room to hide in");
            forged.replace(gt + 1 - hidden.size(), hidden.size(), hidden);
            auto vf = verifySignatures(forged);
            check(vf.isEmpty() || !vf[0].integrityOk, "content hidden beside the signature is detected");
        }
        // second signature (incremental) keeps the first valid
        so.viewRect = QRectF(50, 700, 200, 60);
        so.pades = false;
        QByteArray twice = signPdf(signedBytes, cert, so, &err);
        check(!twice.isEmpty(), "second signature " + err);
        auto vs2 = verifySignatures(twice);
        check(vs2.size() == 2 && vs2[0].integrityOk && vs2[1].integrityOk, "both signatures valid");
        check(vs2.size() == 2 && !vs2[0].coversWholeDocument && vs2[1].coversWholeDocument, "first signature reports later changes");
        QFile f2(out.filePath("signed-twice.pdf"));
        f2.open(QIODevice::WriteOnly);
        f2.write(twice);
        f2.close();
        auto sd = PdfDocument::fromData(twice, {}, &st);
        check(sd && sd->signatureCount() == 2, "PDFium sees 2 signatures");
        if (sd) {  // comments are added after the signatures, which stay whole
            testProof(*sd, "signed");
            proof::Mark mk;
            mk.kind = proof::Kind::Strike;
            mk.page = 0;
            mk.rects = {QRectF(60, 60, 80, 12)};
            const bool put = proof::add(*sd, mk) >= 0;
            auto vs3 = verifySignatures(sd->saveToBytes());
            check(put && vs3.size() == 2 && vs3[0].integrityOk && vs3[1].integrityOk, "both signatures are valid after comments were added");
        }
        // a contract is signed by both sides, on its signature lines: YERIA_SIGN="in.pdf|out.pdf|page|x1 y1|x2 y2"
        if (const QStringList job = qEnvironmentVariable("YERIA_SIGN").split('|'); job.size() == 5) {
            QByteArray doc = readAll(job[0]);
            for (int k = 0; k < 2; ++k) {
                const QString id = out.filePath(QStringLiteral("side-%1.pfx").arg(k));
                QFile::remove(id);
                const QString name = k == 0 ? QStringLiteral("שר האוצר והקינוחים") : QStringLiteral("נציבת המכרות");
                Certificate::createSelfSigned(name, "test@example.com", k == 0 ? QStringLiteral("ממלכת אפרסמונה") : QStringLiteral("הרפובליקה של צפון-שם"), "1234", 2, id, &err);
                SignOptions o;
                o.page = job[2].toInt();
                o.viewRect = QRectF(job[3 + k].section(' ', 0, 0).toDouble(), job[3 + k].section(' ', 1).toDouble(), 150, 44);
                o.reason = QStringLiteral("חתימה על ההסכם");
                doc = signPdf(doc, Certificate::fromPfx(id, "1234", &err), o, &err);
            }
            QFile f3(job[1]);
            f3.open(QIODevice::WriteOnly);
            f3.write(doc);
            const auto v = verifySignatures(doc);
            printf("       signed: %d signatures, whole: %d %d\n", int(v.size()), v.value(0).integrityOk, v.value(1).integrityOk);
        }
        // tamper
        QByteArray tampered = signedBytes;
        // change one byte inside the signed range (the header comment, harmless for parsing)
        tampered[3] = tampered[3] == '1' ? '2' : '1';
        auto vt = verifySignatures(tampered);
        check(!vt.isEmpty() && !vt[0].integrityOk, "tampered document detected");
    }

    // ---- the tool server: a link out of the allowed folder leads nowhere
    {
        QTemporaryDir box;
        QDir b(box.path());
        b.mkpath("allowed");
        b.mkpath("private");
        QFile::copy(in, b.filePath("private/a.pdf"));
        QFile::copy(in, b.filePath("allowed/a.pdf"));
        QProcess link;
        link.start("cmd.exe", {"/c", "mklink", "/J", QDir::toNativeSeparators(b.filePath("allowed/link")), QDir::toNativeSeparators(b.filePath("private"))});
        link.waitForFinished(10000);
        McpServer server;
        server.setAllowedRoots({b.filePath("allowed")});
        auto fails = [&](const QString& path) { return server.callTool("pdf_info", {{"path", path}}).value("isError").toBool(); };
        check(!fails(b.filePath("allowed/a.pdf")), "tool server: a file in the allowed folder opens");
        check(QFileInfo::exists(b.filePath("allowed/link/a.pdf")) && fails(b.filePath("allowed/link/a.pdf")), "tool server: a link out of the folder is refused");
        check(fails(b.filePath("allowed/../private/a.pdf")), "tool server: .. is refused");
        QDir().rmdir(b.filePath("allowed/link"));
    }

    // ---- OCR
    auto langs = ocrLanguages();
    QStringList tags;
    for (const auto& l : langs) tags << l.tag;
    if (langs.isEmpty()) printf("[skip] no OCR languages available\n");
    else check(true, "OCR languages: " + tags.join(", "));
    if (!langs.isEmpty()) {
        QImage page = doc->render(0, 200.0 / 72.0, false);
        const QString ocrTag = defaultOcrLanguage().isEmpty() ? (tags.contains("he") ? "he" : tags.first()) : defaultOcrLanguage();
        auto lines = ocrImage(page, ocrTag, &err);
        check(!lines.isEmpty(), QStringLiteral("OCR recognized %1 lines %2").arg(lines.size()).arg(err));
        if (!lines.isEmpty()) {
            QByteArray b = ("    first line: " + lines.first().text + "\n").toUtf8();
            fwrite(b.constData(), 1, size_t(b.size()), stdout);
        }
        for (const QString& t : tags) {  // the other engine too (Windows OCR tags have no "tess:" prefix)
            if (t.startsWith("tess:") || t == ocrTag) continue;
            QString e2;
            auto l2 = ocrImage(page, t, &e2);
            check(!l2.isEmpty(), QStringLiteral("Windows OCR (%1): %2 lines %3").arg(t).arg(l2.size()).arg(e2));
            break;
        }
        // make a "scan": page image -> PDF, then OCR it
        QString png = out.filePath("scan.png");
        page.save(png);
        auto scan = tools::imagesToPdf({png}, {}, 0, &err);
        check(scan && scan->charCount(0) == 0, "image-only PDF has no text");
        int words = 0;
        if (scan) {
            bool ocrOk = ocrDocument(*scan, {0}, ocrTag, 200, {}, &err, &words);
            check(ocrOk && words > 0, QStringLiteral("OCR text layer: %1 words").arg(words));
            check(scan->charCount(0) > 0, QStringLiteral("scan now searchable (%1 chars)").arg(scan->charCount(0)));
            if (ocrTag.contains("heb") || ocrTag.startsWith("he")) {
                const int heHits = scan->search(QStringLiteral("ישראל"), false, false).size();
                check(heHits > 0, QStringLiteral("Hebrew search in OCR layer finds \"ישראל\" (%1 hits)").arg(heHits));
            }
            scan->saveAs(out.filePath("ocr.pdf"), &err);
        }
    }

    // ---- MCP
    McpServer mcp;
    mcp.setAllowedRoots({out.absolutePath()});
    QJsonObject init = mcp.handle({{"jsonrpc", "2.0"}, {"id", 1}, {"method", "initialize"}, {"params", QJsonObject{{"protocolVersion", "2025-06-18"}}}});
    check(init["result"].toObject()["serverInfo"].toObject()["name"].toString() == "yeria", "MCP initialize");
    QJsonObject list = mcp.handle({{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/list"}});
    check(list["result"].toObject()["tools"].toArray().size() > 15, "MCP tools/list");
    QJsonObject denied = mcp.callTool("pdf_info", {{"path", QCoreApplication::applicationFilePath()}});
    check(denied["isError"].toBool(), "MCP blocks paths outside allowed roots");
    QJsonObject info = mcp.callTool("pdf_info", {{"path", out.filePath("edited.pdf")}});
    check(!info["isError"].toBool(), "MCP pdf_info inside root");
    QJsonObject over = mcp.callTool("pdf_rotate", {{"path", out.filePath("edited.pdf")}, {"angle", 90}, {"output", out.filePath("edited.pdf")}});
    check(over["isError"].toBool(), "MCP refuses to overwrite without permission");

    // ---- form building
    {
        using qpdftools::FieldKind;
        auto base = PdfDocument::open(in, {}, &st);
        QByteArray bytes = base->saveToBytes();
        auto add = [&](FieldKind k, const QString& name, QRectF r, const QString& value, QStringList opts = {}) {
            qpdftools::FieldSpec s;
            s.kind = k;
            s.page = 0;
            s.rect = r;
            s.name = name;
            s.value = value;
            s.options = opts;
            s.alignment = 2;
            auto res = qpdftools::addField(bytes, {}, s);
            check(res.ok(), "add form field " + name + " " + res.error);
            if (res.ok()) bytes = res.data;
        };
        add(FieldKind::Text, "Name", QRectF(300, 700, 200, 22), "Hello");
        add(FieldKind::Text, QStringLiteral("שם"), QRectF(300, 670, 200, 22), QStringLiteral("שלום"));
        add(FieldKind::CheckBox, "Agree", QRectF(300, 640, 16, 16), "1");
        add(FieldKind::Radio, "Gender", QRectF(300, 610, 16, 16), "1");
        add(FieldKind::Radio, "Gender", QRectF(330, 610, 16, 16), "");
        add(FieldKind::ComboBox, "City", QRectF(300, 580, 150, 22), "", {QStringLiteral("ירושלים"), "Haifa"});
        add(FieldKind::ListBox, "Items", QRectF(300, 500, 150, 60), "", {"One", "Two", "Three"});
        auto fields = qpdftools::listFields(bytes, {});
        check(fields.size() == 7, QStringLiteral("form widgets listed: %1").arg(fields.size()));
        int radios = 0;
        for (const auto& f : fields) radios += f.kind == FieldKind::Radio && f.name == "Gender";
        check(radios == 2, "two radio buttons share one group");

        auto fd = PdfDocument::fromData(bytes, {}, &st);
        check(fd != nullptr, "reopen document with new fields");
        if (fd) {
            QSet<int> types;
            {
                YERIA_PDFIUM_LOCK;
                auto core = fd->core();
                FPDF_PAGE pg = core->page(0);
                for (int i = 0; i < FPDFPage_GetAnnotCount(pg); ++i) {
                    FPDF_ANNOTATION a = FPDFPage_GetAnnot(pg, i);
                    if (FPDFAnnot_GetSubtype(a) == FPDF_ANNOT_WIDGET) types.insert(FPDFAnnot_GetFormFieldType(core->form, a));
                    FPDFPage_CloseAnnot(a);
                }
            }
            check(types.contains(FPDF_FORMFIELD_TEXTFIELD) && types.contains(FPDF_FORMFIELD_CHECKBOX) &&
                      types.contains(FPDF_FORMFIELD_RADIOBUTTON) && types.contains(FPDF_FORMFIELD_COMBOBOX) &&
                      types.contains(FPDF_FORMFIELD_LISTBOX),
                  QStringLiteral("PDFium sees all field types (%1 kinds)").arg(types.size()));
            // the checked box draws a check mark
            QImage pg = fd->render(0, 2.0, true);
            PageGeom g = fd->pageGeom(0);
            QRect box = QRectF(g.toView(QRectF(302, 642, 12, 12)).topLeft() * 2, g.toView(QRectF(302, 642, 12, 12)).size() * 2).toRect();
            int dark = 0;
            for (int y = box.top(); y <= box.bottom(); ++y)
                for (int x = box.left(); x <= box.right(); ++x)
                    if (qGray(pg.pixel(x, y)) < 100) ++dark;
            check(dark > 10, QStringLiteral("check box appearance is drawn (%1 dark px)").arg(dark));
            check(fd->saveAs(out.filePath("forms.pdf"), &err), "save forms.pdf " + err);
        }
        QString removed;
        auto rm = qpdftools::removeFieldAt(bytes, {}, 0, QPointF(308, 648), &removed);
        check(rm.ok() && removed == "Agree" && qpdftools::listFields(rm.data, {}).size() == 6, "delete a form field: " + removed);
        auto rm2 = qpdftools::removeFieldAt(rm.data, {}, 0, QPointF(338, 618), &removed);
        check(rm2.ok() && qpdftools::listFields(rm2.data, {}).size() == 5, "delete one radio button, keep its group");
    }

    // ---- editing existing text
    {
        using namespace textedit;
        const QString shalom = QStringLiteral("שלום"), visShalom = QStringLiteral("םולש");
        check(reorder(visShalom, true) == shalom, "bidi: Hebrew word");
        check(reorder(QStringLiteral("Hello ") + visShalom, true) == shalom + QStringLiteral(" Hello"), "bidi: Hebrew line with English");
        const QString logical = QStringLiteral("שורה 12: טקסט (בדיקה) Hello World");
        check(reorder(reorder(logical, true), true) == logical, "bidi: conversion is reversible");
        check(visualLineIsRtl(QStringLiteral("Hello ") + visShalom) && !visualLineIsRtl(QStringLiteral("Hello world")), "bidi: line direction");

        auto ed = PdfDocument::open(in, {}, &st);
        auto hits = ed->search(QStringLiteral("ישראל"), false, false);
        check(!hits.isEmpty(), "find a Hebrew line to edit");
        if (!hits.isEmpty()) {
            const QRectF hr = hits.first().rects.first();
            TextLine line = lineAt(*ed, hits.first().page, hr.center(), true);  // (the whole line, as when a paragraph is edited)
            check(line.valid() && line.text.contains(QStringLiteral("ישראל")), "pick the line under the mouse: " + line.text.left(40));
            check(line.rtl, "the picked Hebrew line reads right to left");
            // 1. only letters the embedded font already has: the original font is kept
            QString t1 = line.text;
            t1.replace(QStringLiteral("ישראל"), QStringLiteral("לארשי"));
            check(replaceLine(*ed, line, t1) == EditResult::SameFont, "edit with the document's own font");
            check(ed->pageText(line.page).contains(QStringLiteral("לארשי")), "edited text is in the page");
            // 2. letters the subset does not have: the line is redrawn with an installed font
            TextLine line2 = lineAt(*ed, hits.first().page, hr.center(), true);
            check(line2.valid(), "pick the edited line again");
            if (line2.valid()) {
                QString t2 = line2.text + QStringLiteral(" ZQX ץ");
                check(replaceLine(*ed, line2, t2) == EditResult::NewFont, "edit that needs another font");
                check(ed->pageText(line2.page).contains(QStringLiteral("ZQX")), "redrawn text is extractable");
                TextLine line3 = lineAt(*ed, hits.first().page, hr.center(), true);  // (only the new words are in the new font)
                check(line3.valid() && line3.text.contains(QStringLiteral("ZQX")), "a line in the new font can be edited again: " + line3.text.left(50));
                check(line3.text == t2, "the edited line reads back exactly as typed: [" + line3.text + "]");
                if (line3.valid()) check(replaceLine(*ed, line3, line3.text + QStringLiteral(" OK")) != EditResult::Failed, "edit it again");
            }
            check(ed->saveAs(out.filePath("textedit.pdf"), &err), "save textedit.pdf " + err);
            check(QFileInfo(out.filePath("textedit.pdf")).size() < QFileInfo(in).size() + 150 * 1024,
                  QStringLiteral("file size after editing: %1 KB").arg(QFileInfo(out.filePath("textedit.pdf")).size() / 1024));
            check(ed->undo() && ed->undo() && ed->undo(), "undo text edits");
            check(ed->pageText(hits.first().page) == PdfDocument::open(in, {}, &st)->pageText(hits.first().page), "undo restores the original text");

            // Arabic needs letter joining: it is typeset by Qt and must stay editable
            TextLine al = lineAt(*ed, hits.first().page, hr.center());
            if (al.valid()) {
                check(replaceLine(*ed, al, al.text + QStringLiteral(" مرحبا ARB")) == EditResult::NewFont, "edit with Arabic text");
                check(ed->pageText(hits.first().page).contains(QStringLiteral("ARB")), "Arabic line text is extractable");
            }
        }
    }

    // ---- editing a whole paragraph
    {
        using namespace textedit;
        QString body;
        for (int i = 0; i < 6; ++i) body += QStringLiteral("זוהי פסקה ארוכה בעברית שנועדה לבדוק עריכה של כמה שורות יחד. ");
        body += QStringLiteral("סוף.\n\nשורה נפרדת אחרי הפסקה.");
        auto pd = tools::textToPdf(body, QFont("Arial", 12), QSizeF(595, 842), 72);
        check(pd != nullptr, "create a paragraph document");
        if (pd) {
            auto first = pd->search(QStringLiteral("זוהי"), false, false);
            check(!first.isEmpty(), "find the paragraph");
            if (!first.isEmpty()) {
                const QPointF at = first.first().rects.first().center();
                Paragraph para = paragraphAt(*pd, 0, at);
                pd->saveAs(out.filePath("paragraph-orig.pdf"));
                check(para.lines.size() >= 3, QStringLiteral("paragraph found: %1 lines").arg(para.lines.size()));
                check(para.rtl && para.text.startsWith(QStringLiteral("זוהי פסקה")) && para.text.endsWith(QStringLiteral("סוף.")),
                      "paragraph text in reading order: " + para.text.left(30) + " ... " + para.text.right(20));
                check(!para.text.contains(QStringLiteral("נפרדת")), "the separate line is not part of the paragraph");
                QString t;
                for (int i = 0; i < 4; ++i) t += QStringLiteral("טקסט חדש לגמרי שמחליף את הפסקה ונשבר לשורות מחדש. ");
                check(replaceParagraph(*pd, para, t.trimmed()) == EditResult::NewFont, "replace the paragraph");
                const QString pt = pd->pageText(0);
                check(pt.contains(QStringLiteral("לגמרי")) && !pt.contains(QStringLiteral("שנועדה")), "new paragraph text replaced the old one");
                check(pt.contains(QStringLiteral("נפרדת")), "the separate line is untouched");
                auto again = pd->search(QStringLiteral("טקסט"), false, false);
                if (!again.isEmpty()) {
                    Paragraph p2 = paragraphAt(*pd, 0, again.first().rects.first().center());
                    QString a = p2.text, b = t.trimmed();
                    a.remove(' ');
                    b.remove(' ');
                    check(p2.lines.size() >= 2 && a == b, QStringLiteral("the new paragraph can be edited again (%1 lines)").arg(p2.lines.size()));
                    check(p2.alignRight && para.alignRight, "Hebrew paragraph stays right-aligned");
                }
                check(pd->saveAs(out.filePath("paragraph.pdf"), &err), "save paragraph.pdf " + err);
            }
        }
    }

    // ---- a designer's file: each page also holds the next page, clipped away; letter-spaced lines
    if (QFile::exists(QStringLiteral("corpus/mail/mail-05.pdf"))) {
        auto md = PdfDocument::open(QStringLiteral("corpus/mail/mail-05.pdf"), {}, &st);
        const QString m = md ? convert::pdfToMarkdown(*md) : QString();
        check(m.contains(QStringLiteral("לאחר מאמצים רבים אוגדו חברות")) && !m.contains(QStringLiteral("ת ל הל")) &&
                  m.count(QStringLiteral("## חשוב לדעת")) == 1,
              "conversion reads only what is seen on each page, letter-spaced words whole");
        if (md) {
            QSet<int> pages;
            for (const auto& h : md->search(QStringLiteral("חשוב לדעת"), false, false)) pages << h.page;
            check(pages == QSet<int>{4}, "search finds words only on the page where they are seen");
        }
    }

    // ---- old Hebrew fonts (letters where à..ú are), letters printed twice (fake bold), letter-spaced lines
    if (QFile::exists(QStringLiteral("corpus/local/D1F5AF9048-2851.pdf"))) {
        auto od = PdfDocument::open(QStringLiteral("corpus/local/D1F5AF9048-2851.pdf"), {}, &st);
        const QString m = od ? convert::pdfToMarkdown(*od) : QString();
        check(m.contains(QStringLiteral("בבא קמא")) && m.contains(QStringLiteral("לעיל")) && !m.contains(QStringLiteral("ìéòì")), "old Hebrew fonts are read as Hebrew");
        check(od && !od->search(QStringLiteral("לעיל"), false, false).isEmpty() && !od->search(QStringLiteral("משפט"), false, false).isEmpty(),
              "search finds Hebrew words written in old Hebrew fonts");
    }
    if (QFile::exists(QStringLiteral("testdata/pdfs/gov_medical.pdf"))) {
        auto gm = PdfDocument::open(QStringLiteral("testdata/pdfs/gov_medical.pdf"), {}, &st);
        const QString m = gm ? convert::pdfToMarkdown(*gm) : QString();
        check(m.contains(QStringLiteral("מדינת ישראל")) && !m.contains(QStringLiteral("מ מ ד ד")), "letters printed twice are read once");
    }
    if (QFile::exists(QStringLiteral("corpus/mail/mail-12.pdf"))) {
        auto ml = PdfDocument::open(QStringLiteral("corpus/mail/mail-12.pdf"), {}, &st);
        const QString m = ml ? convert::pdfToMarkdown(*ml) : QString();
        check(m.contains(QStringLiteral("בכסלו")) && m.contains(QStringLiteral("13/11/2026")), "a line with a space after every letter is read as words");
    }

    // ---- a footer typed on the page: on every page with its number, changed in one place
    {
        QString many;
        for (int i = 0; i < 120; ++i) many += QStringLiteral("שורה %1 של מסמך ארוך\n").arg(i);
        auto hd = tools::textToPdf(many, QFont("Arial", 12), QSizeF(595, 842), 72);
        check(hd && hd->pageCount() >= 2, "a document of a few pages");
        if (hd) {
            const int n = hd->pageCount();
            tools::TextStyle st;
            st.group = QStringLiteral("pending");
            const int added = tools::addRepeatedText(*hd, 0, QRectF(36, 800, 523, 24), QStringLiteral("עמוד {page} מתוך {pages}"), st);
            check(added == n && !hd->search(QStringLiteral("עמוד %1 מתוך %1").arg(n), false, false).isEmpty(),
                  QStringLiteral("the footer is on all %1 pages, each with its number").arg(n));
            tools::TextStyle got;
            const AnnotInfo f0 = hd->annotations(0).last();
            check(tools::decodeTextStyle(f0.layer, &got) && got.repeat == QStringLiteral("עמוד {page} מתוך {pages}") && !got.group.isEmpty(),
                  "the footer remembers how it was typed");
            hd->beginUndoGroup(QStringLiteral("x"));
            tools::removeRepeated(*hd, got.group, 0);
            tools::addRepeatedText(*hd, 0, f0.rect, QStringLiteral("דף {page}"), got);
            hd->endUndoGroup();
            int boxes = 0;
            for (int p = 0; p < n; ++p) boxes += int(hd->annotations(p).size());
            check(boxes == n && !hd->search(QStringLiteral("דף %1").arg(n), false, false).isEmpty() && hd->search(QStringLiteral("מתוך"), false, false).isEmpty(),
                  "changed on one page, every page changes");
            check(hd->undo() && !hd->search(QStringLiteral("מתוך"), false, false).isEmpty(), "one undo takes the change back");
            // a watermark: a turned layer on every page, there only where its words are
            tools::WatermarkOptions wo;
            wo.text = QStringLiteral("סודי");
            const int before = int(hd->annotations(0).size());
            check(tools::addWatermarkLayers(*hd, wo) == n && int(hd->annotations(0).size()) == before + 1, "the watermark is a layer on every page");
            const AnnotInfo w = hd->annotations(0).last();
            tools::TextStyle ws;
            check(tools::decodeTextStyle(w.layer, &ws) && ws.watermark && std::abs(ws.rotation + 45) < 0.01 && !hd->search(QStringLiteral("סודי"), false, false).isEmpty(),
                  "turned 45 degrees, and found by search");
            check(tools::layerContains(w.layer, w.rect, w.rect.center()) && !tools::layerContains(w.layer, w.rect, w.rect.topLeft() + QPointF(3, 3)),
                  "it is grabbed on its words, not in the empty corners of its box");
        }
    }

    // ---- a value in a table: the bold title above it is not part of it; changing one digit keeps
    // the document's font and size, and the cell beside it (on the same line) does not move
    {
        using namespace textedit;
        const QString cp = out.filePath("cells-src.pdf");
        {
            QPdfWriter w(cp);
            w.setResolution(72);
            w.setPageSize(QPageSize(QPageSize::A4));
            w.setPageMargins(QMarginsF(0, 0, 0, 0));
            QPainter p(&w);
            QFont b("Arial", 12);
            b.setBold(true);
            p.setFont(b);
            p.drawText(QPointF(400, 100), QStringLiteral("פלאפון"));
            p.drawText(QPointF(330, 100), QStringLiteral("מגדר"));
            QFont f("Arial", 12);
            p.setFont(f);
            p.drawText(QPointF(400, 118), QStringLiteral("0500000003"));
            p.drawText(QPointF(372, 118), QStringLiteral("זכר"));
            p.drawText(QPointF(300, 160), QStringLiteral("שעה 07:04"));
        }
        auto cd = PdfDocument::open(cp, {}, &st);
        auto ph = cd ? cd->search(QStringLiteral("0500000003"), false, false) : QVector<SearchHit>();
        check(!ph.isEmpty(), "find the phone number in the table");
        if (!ph.isEmpty()) {
            Paragraph para = paragraphAt(*cd, 0, ph.first().rects.first().center());
            check(para.lines.size() == 1 && !para.text.contains(QStringLiteral("פלאפון")),
                  "a value in a table is not joined to the bold title above it: " + para.text);
            const auto g0 = cd->search(QStringLiteral("זכר"), false, false);
            QString t = para.text;
            t.replace(QStringLiteral("0500000003"), QStringLiteral("0500000004"));
            check(replaceParagraph(*cd, para, t) == EditResult::SameFont, "a digit changed in a table keeps the document's font");
            check(!cd->search(QStringLiteral("0500000004"), false, false).isEmpty(), "the new number is in the text");
            const auto g1 = cd->search(QStringLiteral("זכר"), false, false);
            check(!g0.isEmpty() && !g1.isEmpty() && QLineF(g0.first().rects.first().center(), g1.first().rects.first().center()).length() < 0.3,
                  "the cell beside it did not move");
            // a letter the document's font does not have: only that word changes font, the number beside it stays
            {
                const auto zh = cd->search(QStringLiteral("זכר"), false, false);
                const Paragraph again = zh.isEmpty() ? Paragraph() : paragraphAt(*cd, 0, zh.first().rects.first().center());
                const auto n0 = cd->search(QStringLiteral("0500000004"), false, false);
                QString t2 = again.text;
                t2.replace(QStringLiteral("זכר"), QStringLiteral("זכרים"));
                const EditResult er = replaceParagraph(*cd, again, t2);
                check(er == EditResult::NewFont, QStringLiteral("a word with new letters is set in a similar font (%1, [%2] -> [%3])").arg(int(er)).arg(again.text, t2));
                const auto n1 = cd->search(QStringLiteral("0500000004"), false, false);
                check(!cd->search(QStringLiteral("זכרים"), false, false).isEmpty(), "the word with new letters is in the text");
                check(!n0.isEmpty() && !n1.isEmpty() && QLineF(n0.first().rects.first().center(), n1.first().rects.first().center()).length() < 0.3,
                      "the number beside it was not touched");
                cd->undo();
            }
            const auto t1 = cd->search(QStringLiteral("0500000004"), false, false);
            auto unite = [](const QVector<QRectF>& rs) {
                QRectF u;
                for (const QRectF& r : rs) u = u.isNull() ? r : u.united(r);
                return u;
            };
            const QRectF before = unite(ph.first().rects), after = t1.isEmpty() ? QRectF() : unite(t1.first().rects);
            // (the right edge: the line reads right to left; the test file's letters are spaced in whole points)
            check(!t1.isEmpty() && std::abs(after.right() - before.right()) < 1.0 && std::abs(after.height() - before.height()) < 0.5,
                  QStringLiteral("the changed number stays in its place, in its size (%1..%2 h %3 -> %4..%5 h %6)")
                      .arg(before.left()).arg(before.right()).arg(before.height()).arg(after.left()).arg(after.right()).arg(after.height()));
        }
    }

    // ---- format painter: a paragraph gets another's look, in the document's own font
    {
        using namespace textedit;
        const QString fp = out.filePath("painter-src.pdf");
        {
            QPdfWriter w(fp);
            w.setResolution(72);
            w.setPageSize(QPageSize(QPageSize::A4));
            w.setPageMargins(QMarginsF(0, 0, 0, 0));
            QPainter p(&w);
            QFont b("Arial", 16);
            b.setBold(true);
            p.setFont(b);
            p.drawText(QPointF(380, 100), QStringLiteral("שלום עולם"));
            QFont f("Times New Roman", 10);
            p.setFont(f);
            p.drawText(QPointF(380, 160), QStringLiteral("עולם שלום"));
        }
        auto pd2 = PdfDocument::open(fp, {}, &st);
        const auto hs = pd2 ? pd2->search(QStringLiteral("שלום עולם"), false, false) : QVector<SearchHit>();
        const auto ht = pd2 ? pd2->search(QStringLiteral("עולם שלום"), false, false) : QVector<SearchHit>();
        check(!hs.isEmpty() && !ht.isEmpty(), "find the two lines for the format painter");
        if (!hs.isEmpty() && !ht.isEmpty()) {
            const QPointF at = ht.first().rects.first().center();
            const Paragraph src = paragraphAt(*pd2, 0, hs.first().rects.first().center());
            const Paragraph dst = paragraphAt(*pd2, 0, at);
            check(copyLook(*pd2, src, dst) == EditResult::SameFont, "the format painter uses the document's own font");
            const TextLine after = lineAt(*pd2, 0, at);
            check(after.valid() && after.bold && std::abs(after.fontSize - 16) < 0.3 && after.fontFamily == src.lines.first().fontFamily,
                  QStringLiteral("the painted text has the look (%1 %2 bold %3)").arg(after.fontFamily).arg(after.fontSize).arg(after.bold));
            check(after.text == QStringLiteral("עולם שלום"), "the painted text keeps its words: " + after.text);
            check(std::abs(after.viewRect.right() - dst.lines.first().viewRect.right()) < 1.0, "the painted line keeps its place");
            pd2->undo();
            check(std::abs(lineAt(*pd2, 0, at).fontSize - 10) < 0.3, "undo gives the old look back");
        }
    }

    // ---- a centred heading of a government form: its lines, centring and underline are kept
    if (QFile::exists(QStringLiteral("testdata/pdfs/gov_2317.pdf"))) {
        using namespace textedit;
        auto gd = PdfDocument::open(QStringLiteral("testdata/pdfs/gov_2317.pdf"), {}, &st);
        auto hit = gd ? gd->search(QStringLiteral("למועמד"), false, false) : QVector<SearchHit>();
        check(!hit.isEmpty(), "find the heading of the form");
        if (!hit.isEmpty()) {
            Paragraph h = paragraphAt(*gd, hit.first().page, hit.first().rects.first().center());
            int under = 0;
            for (const TextLine& l : h.lines) under += int(l.underlines.size());
            QString geo;
            for (const TextLine& l : h.lines) geo += QStringLiteral(" (%1..%2 size %3)").arg(l.viewRect.left()).arg(l.viewRect.right()).arg(l.fontSize);
            check(h.centered, "the heading is centred:" + geo);
            check(under > 0, QStringLiteral("the underline under the heading is found (%1)").arg(under));
            const int linesBefore = int(h.text.count('\n')) + 1;
            QString t = h.text;
            t.replace(QStringLiteral("למועמד"), QStringLiteral("למשהו ועמד"));
            check(replaceParagraph(*gd, h, t) == EditResult::NewFont, "change a word of the heading");
            auto again = gd->search(QStringLiteral("למשהו"), false, false);
            Paragraph h2 = again.isEmpty() ? Paragraph() : paragraphAt(*gd, again.first().page, again.first().rects.first().center());
            check(int(h2.text.count('\n')) + 1 == linesBefore && h2.centered,
                  QStringLiteral("the heading keeps its %1 lines and its centring: [%2]").arg(linesBefore).arg(h2.text));
            int under2 = 0;
            for (const TextLine& l : h2.lines) under2 += int(l.underlines.size());
            check(under2 > 0 && under2 <= under + 1, QStringLiteral("the underline moved with the words (%1)").arg(under2));
            gd->render(hit.first().page, 1.5).save(out.filePath("heading-edit.png"));
        }
    }

    // ---- word processor formatting: one word in its own look, justified, spaced, lists
    {
        using namespace textedit;
        QString body;
        for (int i = 0; i < 5; ++i) body += QStringLiteral("פסקה לבדיקת עיצוב של מילה אחת בתוך הטקסט ויישור לשני הצדדים. ");
        body += QStringLiteral("\n\n1. פריט ראשון ברשימה\n2. פריט שני ברשימה\n3. פריט שלישי\n\nשורה אחרי הרשימה.");
        auto pd = tools::textToPdf(body, QFont("Arial", 12), QSizeF(595, 842), 72);
        check(pd != nullptr, "create a document for formatting");
        if (pd) {
            auto hit = pd->search(QStringLiteral("פסקה"), false, false);
            Paragraph para = hit.isEmpty() ? Paragraph() : paragraphAt(*pd, 0, hit.first().rects.first().center());
            check(para.lines.size() >= 2 && !para.list, "the paragraph to format");
            if (para.valid()) {
                ParagraphFormat f = formatOf(para);
                const QString text = para.text;
                f.align = Qt::AlignJustify;
                f.letterSpacing = 0.3;
                f.stretch = 90;
                // the word "אחת" bold and red; the word "הטקסט" bigger
                TextRun r1;
                r1.start = int(text.indexOf(QStringLiteral("אחת")));
                r1.length = 3;
                r1.bold = true;
                r1.color = QColor(220, 0, 0);
                TextRun r2;
                r2.start = int(text.indexOf(QStringLiteral("הטקסט")));
                r2.length = 5;
                r2.size = 18;
                f.runs = {r1, r2};
                check(replaceParagraph(*pd, para, text, f) == EditResult::NewFont, "format one word in a paragraph");
                QString pt = pd->pageText(0);
                pt.remove(' ').remove('\r').remove('\n');
                QString want = text;
                want.remove(' ');
                check(pt.contains(want.left(40)), "the formatted paragraph keeps its words");
                // red only where the one word is
                const QImage img = pd->render(0, 2.0);
                img.save(out.filePath("format-words.png"));
                {
                    QFile tf(out.filePath("format-words.txt"));
                    if (tf.open(QIODevice::WriteOnly)) tf.write(pd->pageText(0).toUtf8());
                }
                int red = 0, black = 0;
                for (int y = 0; y < img.height(); ++y)
                    for (int x = 0; x < img.width(); ++x) {
                        const QColor c = img.pixelColor(x, y);
                        if (c.red() > 150 && c.green() < 80 && c.blue() < 80) ++red;
                        else if (c.lightness() < 60) ++black;
                    }
                check(red > 30 && black > red * 10, QStringLiteral("one word is red (%1 red, %2 black pixels)").arg(red).arg(black));
                // the edges of the justified lines are even on both sides
                auto again = pd->search(QStringLiteral("פסקה"), false, false);
                Paragraph p2 = again.isEmpty() ? Paragraph() : paragraphAt(*pd, 0, again.first().rects.first().center());
                if (p2.lines.size() >= 3) {
                    // (the first line has the bigger word)
                    const double l0 = p2.lines[1].viewRect.left(), l1 = p2.lines[2].viewRect.left();
                    const double r0 = p2.lines[1].viewRect.right(), r1x = p2.lines[2].viewRect.right();
                    check(std::abs(l0 - l1) < 3 && std::abs(r0 - r1x) < 3,
                          QStringLiteral("justified: both edges even (%1/%2, %3/%4)").arg(l0).arg(l1).arg(r0).arg(r1x));
                } else {
                    check(false, QStringLiteral("the formatted paragraph is found again (%1 lines)").arg(p2.lines.size()));
                }
                pd->saveAs(out.filePath("format-words.pdf"));
            }
        }
        pd = tools::textToPdf(QStringLiteral("כותרת\n\n1. פריט ראשון ברשימה\n2. פריט שני ברשימה\n3. פריט שלישי\n\n\n\n\nשורה אחרי הרשימה."),
                              QFont("Arial", 12), QSizeF(595, 842), 72);
        if (pd) {
            // a list is edited as one unit: a new item pushes the next line down
            auto li = pd->search(QStringLiteral("פריט שני"), false, false);
            Paragraph list = li.isEmpty() ? Paragraph() : paragraphAt(*pd, 0, li.first().rects.first().center());
            check(list.list && list.text.count('\n') == 2, "the three items are one list: [" + list.text + "]");
            check(nextListMarker(QStringLiteral("3. ")) == QStringLiteral("4. ") && nextListMarker(QStringLiteral("א. ")) == QStringLiteral("ב. ") &&
                      nextListMarker(QStringLiteral("• ")) == QStringLiteral("• "),
                  "the next marker of a list");
            if (list.list) {
                auto after = pd->search(QStringLiteral("אחרי הרשימה"), false, false);
                const double before = after.isEmpty() ? 0 : after.first().rects.first().top();
                QString t = list.text + QStringLiteral("\n4. פריט רביעי");
                check(replaceParagraph(*pd, list, t) == EditResult::NewFont, "add an item to the list");
                const QString pt = pd->pageText(0);
                check(pt.contains(QStringLiteral("פריט רביעי")) && pt.contains(QStringLiteral("פריט ראשון")), "the new item is on the page");
                auto l2 = pd->search(QStringLiteral("פריט ראשון"), false, false);
                Paragraph list2 = l2.isEmpty() ? Paragraph() : paragraphAt(*pd, 0, l2.first().rects.first().center());
                check(list2.list && list2.text.count('\n') == 3, "the list has four items now: [" + list2.text + "]");
                (void)before;
                pd->saveAs(out.filePath("format-list.pdf"));
            }
        }
    }

    // ---- conversion
    {
        // a structured document: heading, paragraph, bullet list, numbered list (Hebrew + English)
        QString body = QStringLiteral("סיכום ישיבה\n\n");
        for (int i = 0; i < 3; ++i) body += QStringLiteral("זוהי פסקה ראשונה של המסמך, עם מעט English באמצע, והיא ארוכה מספיק כדי להישבר לשתי שורות לפחות. ");
        body += QStringLiteral("\n\n• פריט ראשון ברשימה\n• פריט שני ברשימה\n\n1. שלב ראשון\n2. שלב שני\n\nסוף המסמך.");
        auto src = tools::textToPdf(body, QFont("Arial", 12), QSizeF(595, 842), 72);
        check(src != nullptr, "create a document to convert");
        if (src) {
            src->saveAs(out.filePath("convert-src.pdf"));
            // make the first line a heading: larger text
            auto laid = layout::analyze(*src);
            int paras = 0, bullets = 0, numbered = 0;
            for (const auto& b : laid.value(0).blocks) {
                if (b.kind == layout::Block::Kind::Paragraph || b.kind == layout::Block::Kind::Heading) ++paras;
                if (b.kind == layout::Block::Kind::ListItem) (b.ordered ? numbered : bullets)++;
            }
            check(paras >= 3 && bullets == 2 && numbered == 2,
                  QStringLiteral("page structure: %1 paragraphs, %2 bullets, %3 numbered").arg(paras).arg(bullets).arg(numbered));
            const QString md = convert::pdfToMarkdown(*src);
            check(md.contains(QStringLiteral("- פריט ראשון ברשימה")) && md.contains(QStringLiteral("1. שלב ראשון")) &&
                      md.contains(QStringLiteral("English באמצע")),
                  "PDF to Markdown keeps lists and mixed Hebrew/English");
            QFile mf(out.filePath("convert.md"));
            if (mf.open(QIODevice::WriteOnly)) mf.write(md.toUtf8());
            QString cerr;
            const QString docx = out.filePath("convert.docx");
            check(convert::pdfToDocx(*src, docx, &cerr), "PDF to Word " + cerr);
            const QString back = convert::docxToMarkdown(docx, &cerr);
            check(back.contains(QStringLiteral("- פריט שני ברשימה")) && back.contains(QStringLiteral("2. שלב שני")) && back.contains(QStringLiteral("סוף המסמך.")),
                  "Word to Markdown reads the converted file");
            // Microsoft Word itself: open the .docx and save it as PDF
            if (convert::officeAvailable(convert::OfficeApp::Word) && qEnvironmentVariableIsEmpty("YERIA_SKIP_OFFICE")) {
                const QString pdf = out.filePath("convert-roundtrip.pdf");
                const bool ok = convert::officeToPdf(docx, pdf, &cerr);
                check(ok, "Word opens the converted file and makes a PDF " + cerr);
                if (ok) {
                    auto rt = PdfDocument::open(pdf, {}, &st);
                    check(rt && rt->pageText(0).contains(QStringLiteral("שלב ראשון")), "the Word PDF has the text");
                }
            }
        }
        // tables: one drawn with lines (Hebrew, a merged cell) and one made of aligned text only
        {
            const QString tpath = out.filePath("tables-src.pdf");
            {
                QPdfWriter w(tpath);
                w.setResolution(72);
                w.setPageSize(QPageSize(QPageSize::A4));
                w.setPageMargins(QMarginsF(0, 0, 0, 0));
                QPainter p(&w);
                QFont f("Arial", 12);
                p.setFont(f);
                p.drawText(QRectF(72, 60, 451, 20), Qt::AlignRight, QStringLiteral("הזמנת ציוד משרדי לחודש הבא"));
                // a 3x4 grid, right to left: name | quantity | price, the last row "total" spans two columns
                const double xs[] = {72, 222, 372, 522}, ys[] = {100, 124, 148, 172, 196};
                p.setPen(QPen(Qt::black, 0.8));
                for (double y : ys) p.drawLine(QPointF(xs[0], y), QPointF(xs[3], y));
                for (int i = 0; i < 4; ++i) p.drawLine(QPointF(xs[i], ys[0]), QPointF(xs[i], i == 2 ? ys[3] : ys[4]));
                const char16_t* cells[4][3] = {{u"שם", u"כמות", u"מחיר"}, {u"נייר", u"10", u"25.50"}, {u"עטים", u"200", u"1,200"}, {u"סה\"כ", nullptr, u"1,225.50"}};
                for (int r = 0; r < 4; ++r) {
                    QFont cf = f;
                    cf.setBold(r == 0);
                    p.setFont(cf);
                    for (int c = 0; c < 3; ++c) {
                        if (!cells[r][c]) continue;
                        // column 0 is the rightmost; the total spans the two right columns
                        QRectF rc(QPointF(xs[2 - c] + 6, ys[r] + 4), QPointF(xs[3 - c] - 6, ys[r + 1] - 4));
                        if (r == 3 && c == 0) rc.setLeft(xs[1] + 6);
                        if (r == 3 && c == 2) rc = QRectF(QPointF(xs[0] + 6, ys[r] + 4), QPointF(xs[1] - 6, ys[r + 1] - 4));
                        p.drawText(rc, Qt::AlignRight | Qt::AlignVCenter, QString::fromUtf16(cells[r][c]));
                    }
                }
                p.setFont(f);
                p.drawText(QRectF(72, 230, 451, 20), Qt::AlignLeft, QStringLiteral("Stock list"));
                const char* rows[4][3] = {{"Item", "Count", "Price"}, {"Paper", "10", "25.50"}, {"Pens", "200", "1,200"}, {"Ink", "3", "450"}};
                for (int r = 0; r < 4; ++r)
                    for (int c = 0; c < 3; ++c) p.drawText(QPointF(72 + c * 160, 270 + r * 18), QString::fromLatin1(rows[r][c]));
                p.drawText(QRectF(72, 360, 451, 40), Qt::AlignLeft | Qt::TextWordWrap,
                           QStringLiteral("This closing paragraph is ordinary running text and must not become part of any table."));
            }
            auto td = PdfDocument::open(tpath, {}, &st);
            check(td != nullptr, "open the tables document");
            if (td) {
                const auto laid = layout::analyze(*td);
                QVector<layout::Block> tables;
                for (const auto& b : laid.value(0).blocks)
                    if (b.kind == layout::Block::Kind::Table) tables << b;
                check(tables.size() == 2, QStringLiteral("two tables found (%1)").arg(tables.size()));
                if (tables.size() == 2) {
                    const layout::Block& t = tables[0];
                    auto text = [&](int r, int c) {
                        for (const auto& cell : t.cells)
                            if (cell.row == r && cell.col == c) return cell.text;
                        return QStringLiteral("<none>");
                    };
                    check(t.ruled && t.rows == 4 && t.cols == 3 && t.rtl, QStringLiteral("ruled Hebrew table %1x%2").arg(t.rows).arg(t.cols));
                    check(text(0, 0) == QStringLiteral("שם") && text(0, 2) == QStringLiteral("מחיר") && text(2, 2) == QStringLiteral("1,200"),
                          "cells in reading order: " + text(0, 0) + " / " + text(0, 2) + " / " + text(2, 2));
                    bool merged = false;
                    for (const auto& cell : t.cells) merged |= cell.row == 3 && cell.col == 0 && cell.colSpan == 2;
                    check(merged, "the total cell spans two columns");
                    const layout::Block& u = tables[1];
                    check(!u.ruled && u.rows == 4 && u.cols == 3 && !u.rtl, QStringLiteral("table without lines %1x%2").arg(u.rows).arg(u.cols));
                }
                bool para = false;
                for (const auto& b : laid.value(0).blocks) para |= b.kind == layout::Block::Kind::Paragraph && b.text.contains(QStringLiteral("closing paragraph"));
                check(para, "running text stays a paragraph");
                const QString md = convert::pdfToMarkdown(*td);
                check(md.contains(QStringLiteral("| שם | כמות | מחיר |")) && md.contains(QStringLiteral("| Pens | 200 | 1,200 |")), "tables in Markdown");
                QString cerr;
                const QString tdocx = out.filePath("tables.docx");
                check(convert::pdfToDocx(*td, tdocx, &cerr), "tables to Word " + cerr);
                const QString back = convert::docxToMarkdown(tdocx, &cerr);
                check(back.contains(QStringLiteral("| נייר | 10 | 25.50 |")), "Word tables read back");
                const QString txlsx = out.filePath("tables.xlsx");
                int found = 0;
                check(convert::pdfToXlsx(*td, txlsx, &cerr, {}, &found) && found == 2, QStringLiteral("tables to Excel (%1) %2").arg(found).arg(cerr));
                const QString xmd = convert::xlsxToMarkdown(txlsx, &cerr);
                check(xmd.contains(QStringLiteral("| עטים | 200 | 1200 |")) && xmd.contains(QStringLiteral("| Ink | 3 | 450 |")), "Excel sheets have the tables, numbers as numbers");
                if (convert::officeAvailable(convert::OfficeApp::Word) && qEnvironmentVariableIsEmpty("YERIA_SKIP_OFFICE")) {
                    const QString pdf = out.filePath("tables-roundtrip.pdf");
                    check(convert::officeToPdf(tdocx, pdf, &cerr), "Word opens the tables document " + cerr);
                    const QString xpdf = out.filePath("tables-excel.pdf");
                    if (convert::officeAvailable(convert::OfficeApp::Excel))
                        check(convert::officeToPdf(txlsx, xpdf, &cerr), "Excel opens the workbook " + cerr);
                }
            }
        }
        // Excel and PowerPoint to Markdown: build tiny files by hand
        {
            QString cerr;
            const QString xlsx = out.filePath("convert.xlsx");
            {
                QZipWriter z(xlsx);
                z.addFile("[Content_Types].xml", R"(<?xml version="1.0" encoding="UTF-8"?><Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types"><Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/><Default Extension="xml" ContentType="application/xml"/><Override PartName="/xl/workbook.xml" ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml"/><Override PartName="/xl/worksheets/sheet1.xml" ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml"/><Override PartName="/xl/sharedStrings.xml" ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.sharedStrings+xml"/></Types>)");
                z.addFile("_rels/.rels", R"(<?xml version="1.0" encoding="UTF-8"?><Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships"><Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument" Target="xl/workbook.xml"/></Relationships>)");
                z.addFile("xl/workbook.xml", R"(<?xml version="1.0" encoding="UTF-8"?><workbook xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main" xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships"><sheets><sheet name="Budget" sheetId="1" r:id="rId1"/></sheets></workbook>)");
                z.addFile("xl/_rels/workbook.xml.rels", R"(<?xml version="1.0" encoding="UTF-8"?><Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships"><Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/worksheet" Target="worksheets/sheet1.xml"/><Relationship Id="rId2" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/sharedStrings" Target="sharedStrings.xml"/></Relationships>)");
                z.addFile("xl/sharedStrings.xml", QStringLiteral(R"(<?xml version="1.0" encoding="UTF-8"?><sst xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main"><si><t>פריט</t></si><si><t>סכום</t></si><si><t>נייר</t></si></sst>)").toUtf8());
                z.addFile("xl/worksheets/sheet1.xml", R"(<?xml version="1.0" encoding="UTF-8"?><worksheet xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main"><sheetData><row r="1"><c r="A1" t="s"><v>0</v></c><c r="B1" t="s"><v>1</v></c></row><row r="2"><c r="A2" t="s"><v>2</v></c><c r="B2"><v>120.5</v></c></row></sheetData></worksheet>)");
                z.close();
            }
            const QString xmd = convert::xlsxToMarkdown(xlsx, &cerr);
            check(xmd.contains(QStringLiteral("## Budget")) && xmd.contains(QStringLiteral("| פריט | סכום |")) && xmd.contains(QStringLiteral("| נייר | 120.5 |")),
                  "Excel to Markdown table " + cerr);
        }
    }

    // ---- compare two versions
    {
        const QString v1 = QStringLiteral("דוח ישיבת הנהלה\n\nבישיבה הוחלט לאשר את התקציב לשנה הבאה בסך 120,000 שקלים. "
                                          "המנהל יציג את התוכנית בפגישה הבאה ביום שלישי.\n\nThe meeting ended at five o'clock.");
        const QString v2 = QStringLiteral("דוח ישיבת הנהלה\n\nבישיבה הוחלט לאשר את התקציב לשנה הבאה בסך 150,000 שקלים. "
                                          "המנהל יציג את התוכנית המעודכנת בפגישה הבאה ביום שלישי.\n\nThe meeting ended at five o'clock.");
        auto d1 = tools::textToPdf(v1, QFont("Arial", 12), QSizeF(595, 842), 72);
        auto d2 = tools::textToPdf(v2, QFont("Arial", 12), QSizeF(595, 842), 72);
        check(d1 && d2, "create two versions");
        if (d1 && d2) {
            d1->saveAs(out.filePath("compare-v1.pdf"));
            d2->saveAs(out.filePath("compare-v2.pdf"));
            const compare::Result same = compare::compare(*d1, *d1);
            check(same.changes.isEmpty() && same.oldWords.size() > 20, QStringLiteral("a document equals itself (%1 words)").arg(same.oldWords.size()));
            const compare::Result r = compare::compare(*d1, *d2);
            bool amount = false, added = false, english = false, placed = false;
            for (const auto& c : r.changes) {
                printf("  change: %s\n", compare::describe(c).toUtf8().constData());
                if (c.kind == compare::Change::Kind::Replaced && c.oldText == QStringLiteral("120,000") && c.newText == QStringLiteral("150,000")) {
                    amount = true;
                    placed = !c.newRects.value(0).isEmpty() && !c.oldRects.value(0).isEmpty();
                }
                if (c.kind == compare::Change::Kind::Inserted && c.newText == QStringLiteral("המעודכנת")) added = true;
                if (c.oldText.contains(QStringLiteral("meeting")) || c.newText.contains(QStringLiteral("meeting"))) english = true;
            }
            check(r.changes.size() == 2, QStringLiteral("two changes found (%1)").arg(r.changes.size()));
            check(amount && placed, "the changed amount, marked on both versions");
            check(added, "the added word");
            check(!english, "unchanged English text is not a change");
            const int marks = compare::markChanges(*d2, r);
            QString err;
            check(marks == 2 && d2->saveAs(out.filePath("compare-marked.pdf"), &err), QStringLiteral("marked copy (%1 marks) %2").arg(marks).arg(err));
            auto marked = PdfDocument::open(out.filePath("compare-marked.pdf"), {}, &st);
            check(marked && marked->annotations(0).size() == 2, "the marked copy has the comments");
            const QString rep = compare::report(r, "v1.pdf", "v2.pdf");
            check(rep.contains(QStringLiteral("150,000")), "comparison report");
        }
    }

    // ---- accessibility: check, fix, tag
    {
        auto statusOf = [](const access::Report& r, const QString& id) {
            for (const auto& it : r.items)
                if (it.id == id) return it.status;
            return access::Status::NotApplicable;
        };
        {
            // a document with real headings: a big title, a smaller subheading, running text and a list
            QPdfWriter w(out.filePath("access-src.pdf"));
            w.setResolution(72);
            w.setPageSize(QPageSize(QPageSize::A4));
            w.setPageMargins(QMarginsF(0, 0, 0, 0));
            QPainter p(&w);
            auto line = [&](double y, double pt, bool bold, const QString& t) {
                QFont f("Arial");
                f.setPixelSize(int(pt));
                f.setBold(bold);
                p.setFont(f);
                p.drawText(QRectF(72, y, 451, pt * 1.6), Qt::AlignRight | Qt::AlignTop, t);
            };
            line(72, 24, true, QStringLiteral("סיכום ישיבה"));
            line(120, 12, false, QStringLiteral("בישיבה השתתפו כל חברי הצוות והוחלט על הצעדים הבאים לקראת השנה החדשה."));
            line(140, 12, false, QStringLiteral("ההחלטות יופצו לכל העובדים בשבוע הבא בדואר האלקטרוני."));
            line(180, 17, true, QStringLiteral("החלטות"));
            line(210, 12, false, QStringLiteral("• לאשר את התקציב"));
            line(228, 12, false, QStringLiteral("• לגייס שני עובדים"));
            line(260, 12, false, QStringLiteral("הישיבה הבאה תתקיים בעוד חודש באותו המקום."));
        }
        auto ad = PdfDocument::open(out.filePath("access-src.pdf"), {}, &st);
        check(ad != nullptr, "open a document to check");
        if (ad) {
            const access::Report before = access::check(*ad);
            check(statusOf(before, "tagged") == access::Status::Failed && statusOf(before, "language") == access::Status::Failed,
                  QStringLiteral("untagged document fails the check (%1 failed)").arg(before.failed));
            check(access::guessLanguage(*ad) == QStringLiteral("he-IL"), "language guessed from the text: " + access::guessLanguage(*ad));
            const QString title = access::suggestTitle(*ad);
            check(title == QStringLiteral("סיכום ישיבה"), "title suggested from the first heading: " + title);
            const QString textBefore = ad->pageText(0);
            const QImage imgBefore = ad->render(0, 1.0, true);
            auto tagged = access::autoTag(*ad);
            check(tagged.ok(), "tag the document " + tagged.error);
            if (tagged.ok()) {
                auto td = PdfDocument::fromData(tagged.data, {}, &st);
                check(td != nullptr, "the tagged document opens");
                if (td) {
                    const access::Report after = access::check(*td);
                    check(statusOf(after, "tagged") == access::Status::Passed && statusOf(after, "language") == access::Status::Passed &&
                              statusOf(after, "headings") == access::Status::Passed && statusOf(after, "taborder") == access::Status::Passed,
                          QStringLiteral("tags, language, headings and tab order pass (%1 failed)").arg(after.failed));
                    check(td->pageText(0) == textBefore, "tagging keeps the text");
                    const QImage imgAfter = td->render(0, 1.0, true);
                    int diff = 0;
                    for (int y = 0; y < imgAfter.height() && y < imgBefore.height(); y += 2)
                        for (int x = 0; x < imgAfter.width() && x < imgBefore.width(); x += 2)
                            if (std::abs(qGray(imgAfter.pixel(x, y)) - qGray(imgBefore.pixel(x, y))) > 40) ++diff;
                    check(diff < 20, QStringLiteral("tagging keeps the look (%1 different points)").arg(diff));
                    QFile tf(out.filePath("tagged.pdf"));
                    if (tf.open(QIODevice::WriteOnly)) tf.write(tagged.data);
                    // the structure: heading, paragraphs, two lists
                    const QByteArray raw = tagged.data;
                    check(raw.contains("/StructTreeRoot") && raw.contains("/MarkInfo"), "structure tree written");
                }
                auto titled = access::setTitle(tagged.data, {}, title);
                auto td2 = titled.ok() ? PdfDocument::fromData(titled.data, {}, &st) : nullptr;
                check(td2 && statusOf(access::check(*td2), "title") == access::Status::Passed, "title fix");
                if (td2) {
                    const auto outline = access::headingsOutline(*td2);
                    auto withBm = access::setOutline(titled.data, {}, outline);
                    auto td3 = withBm.ok() ? PdfDocument::fromData(withBm.data, {}, &st) : nullptr;
                    check(!outline.isEmpty() && td3 && !td3->outline().isEmpty() && td3->outline().first().title == QStringLiteral("סיכום ישיבה"),
                          "bookmarks from the headings");
                }
            }
        }
        // tables are tagged with header cells
        auto tt = PdfDocument::open(out.filePath("tables-src.pdf"), {}, &st);
        if (tt) {
            auto tagged = access::autoTag(*tt);
            auto td = tagged.ok() ? PdfDocument::fromData(tagged.data, {}, &st) : nullptr;
            check(td && statusOf(access::check(*td), "tableheaders") == access::Status::Passed, "tables get header cells");
        }
        // form fields are described by their labels
        auto fd = PdfDocument::open(out.filePath("forms.pdf"), {}, &st);
        if (fd) {
            const access::Report fr = access::check(*fd);
            auto described = access::describeFields(*fd);
            auto fd2 = described.ok() ? PdfDocument::fromData(described.data, {}, &st) : nullptr;
            check(fd2 && statusOf(access::check(*fd2), "fields") == access::Status::Passed,
                  QStringLiteral("form fields described (before: %1)").arg(int(statusOf(fr, "fields"))));
        }
    }

    // ---- booklet: sheet order for folding (8 pages: two sheets, four sides)
    {
        const QList<int> ltr = PdfDocument::bookletOrder(8, false);
        check(ltr == QList<int>({7, 0, 1, 6, 5, 2, 3, 4}), "booklet order, bound on the left");
        const QList<int> rtl = PdfDocument::bookletOrder(8, true);
        check(rtl == QList<int>({0, 7, 6, 1, 2, 5, 4, 3}), "booklet order, bound on the right (Hebrew)");
        const QList<int> odd = PdfDocument::bookletOrder(5, false);
        check(odd.size() == 8 && odd.count(-1) == 3, "a 5-page booklet gets 3 blank pages");
        auto src = PdfDocument::open(out.filePath("edited.pdf"), {}, &st);
        if (src) {
            auto b = src->booklet(true, QSizeF(842, 595));
            check(b && b->pageCount() == (src->pageCount() + 3) / 4 * 2 && b->pageSize(0).width() > b->pageSize(0).height(),
                  QStringLiteral("booklet of %1 pages: %2 sheet sides, A4 across").arg(src->pageCount()).arg(b ? b->pageCount() : 0));
        }
    }

    // ---- reading order: a heading across the page, then two columns of Hebrew running text
    {
        const QString cpath = out.filePath("columns-src.pdf");
        {
            QPdfWriter w(cpath);
            w.setResolution(72);
            w.setPageSize(QPageSize(QPageSize::A4));
            w.setPageMargins(QMarginsF(0, 0, 0, 0));
            QPainter p(&w);
            p.setFont(QFont("Arial", 20));
            p.drawText(QRectF(50, 60, 495, 30), Qt::AlignAbsolute | Qt::AlignRight, QStringLiteral("כותרת הידיעה לרוחב כל הדף"));
            p.setFont(QFont("Arial", 11));
            for (int i = 0; i < 12; ++i) {
                // the right column first (Hebrew), then the left one, with a wide gap between them
                p.drawText(QRectF(310, 120 + i * 18, 235, 16), Qt::AlignAbsolute | Qt::AlignRight,
                           QStringLiteral("ימין %1 זו שורה של טקסט רץ בטור הימני של העמון").arg(i + 1));
                p.drawText(QRectF(50, 120 + i * 18, 235, 16), Qt::AlignAbsolute | Qt::AlignRight,
                           QStringLiteral("שמאל %1 זו שורה של טקסט רץ בטור השמאלי של הדף").arg(i + 1));
            }
        }
        PdfDocument::OpenStatus st;
        auto doc = PdfDocument::open(cpath, {}, &st);
        QStringList order;
        if (doc)
            for (const auto& l : layout::pageLines(*doc, 0)) order << l.text.section(QLatin1Char(' '), 0, 1);
        const int title = order.indexOf(QStringLiteral("כותרת הידיעה"));
        const int r1 = order.indexOf(QStringLiteral("ימין 1")), r12 = order.indexOf(QStringLiteral("ימין 12"));
        const int l1 = order.indexOf(QStringLiteral("שמאל 1"));
        check(title == 0 && r1 == 1 && r12 == 12 && l1 == 13,
              QStringLiteral("two columns are read one after the other, the right one first (%1)").arg(order.mid(0, 4).join(QStringLiteral(" | "))));
    }

    // ---- editing a picture of the page: resize, rotate, send back, save, replace
    {
        const QString ipath = out.filePath("picture-src.pdf");
        {
            QPdfWriter w(ipath);
            w.setResolution(72);
            w.setPageSize(QPageSize(QPageSize::A4));
            w.setPageMargins(QMarginsF(0, 0, 0, 0));
            QPainter p(&w);
            p.setFont(QFont("Arial", 14));
            p.drawText(QPointF(60, 60), QStringLiteral("Text before the picture"));
            QImage pic(200, 100, QImage::Format_RGB32);
            pic.fill(QColor(30, 90, 200));
            p.drawImage(QRectF(100, 200, 200, 100), pic);
        }
        PdfDocument::OpenStatus st;
        auto doc = PdfDocument::open(ipath, {}, &st);
        int idx = -1;
        QRectF box;
        auto find = [&] {
            idx = -1;
            if (doc)
                for (const auto& o : doc->pageObjects(0))
                    if (o.type == FPDF_PAGEOBJ_IMAGE) {
                        idx = o.index;
                        box = o.rect;
                    }
        };
        find();
        check(idx >= 0, "a picture of the page is found");
        if (idx >= 0) {
            check(doc->placePageObject(0, idx, QRectF(50, 400, 300, 150)), "resize a picture");
            find();
            check(std::abs(box.left() - 50) < 1 && std::abs(box.width() - 300) < 1 && std::abs(box.height() - 150) < 1,
                  QStringLiteral("the picture is where it was put (%1,%2 %3x%4)").arg(box.left()).arg(box.top()).arg(box.width()).arg(box.height()));
            const QPointF middle = box.center();
            check(doc->turnPageObject(0, idx, 1), "rotate a picture a quarter turn");
            find();
            check(std::abs(box.width() - 150) < 1 && std::abs(box.height() - 300) < 1 && QLineF(box.center(), middle).length() < 1,
                  QStringLiteral("turned about its middle (%1x%2)").arg(box.width()).arg(box.height()));
            const int back = doc->restackPageObject(0, idx, false);
            check(back == 0, "send a picture behind the text");
            find();
            const QImage img = doc->pageObjectImage(0, idx);
            check(!img.isNull() && qBlue(img.pixel(img.width() / 2, img.height() / 2)) > 150, "the picture's own pixels can be saved");
            QImage red(120, 120, QImage::Format_RGB32);
            red.fill(QColor(220, 20, 20));
            check(doc->replacePageObjectImage(0, idx, red), "replace the picture with another");
            find();
            const QImage now = doc->pageObjectImage(0, idx);
            check(!now.isNull() && qRed(now.pixel(now.width() / 2, now.height() / 2)) > 150 && std::abs(box.width() - box.height()) < 1,
                  "the new picture is in the old box, in its own proportions");
            // a line of text drawn letter by letter moves as one
            const textedit::TextLine line = textedit::lineAt(*doc, 0, QPointF(80, 55), true);
            const QRectF before = line.viewRect;
            check(line.valid() && line.objects.size() > 3 &&
                      doc->transformPageObjects(0, line.objects, QTransform::fromTranslate(0, 100), QStringLiteral("Move")),
                  QStringLiteral("move a line of text made of %1 objects").arg(line.objects.size()));
            const textedit::TextLine moved = textedit::lineAt(*doc, 0, QPointF(80, 155), true);
            check(moved.valid() && moved.text == line.text && std::abs(moved.viewRect.top() - before.top() - 100) < 1,
                  QStringLiteral("the whole line moved together (%1)").arg(moved.text));
        }
    }

    // ---- find and replace in the whole document, one undo step
    {
        PdfDocument::OpenStatus st;
        auto doc = PdfDocument::open(out.filePath("columns-src.pdf"), {}, &st);
        if (doc) {
            textedit::ReplaceOptions o;
            o.wholeWord = true;
            const int before = textedit::countMatches(*doc, QStringLiteral("הימני"), o);
            QList<int> pages;
            const int n = textedit::replaceAll(*doc, QStringLiteral("הימני"), QStringLiteral("המזרחי"), o, &pages);
            int left = 0, now = 0;
            for (const auto& l : layout::pageLines(*doc, 0)) {
                left += l.text.count(QStringLiteral("הימני"));
                now += l.text.count(QStringLiteral("המזרחי"));
            }
            check(before == 12 && n == 12 && left == 0 && now == 12 && pages == QList<int>{0},
                  QStringLiteral("replace all: a Hebrew word on every line (%1 found, %2 replaced, %3 left)").arg(before).arg(n).arg(left));
            doc->undo();
            int back = 0;
            for (const auto& l : layout::pageLines(*doc, 0)) back += l.text.count(QStringLiteral("הימני"));
            check(back == 12, QStringLiteral("one undo brings all the replaced words back (%1)").arg(back));
            // whole words only: "ימין" is not changed inside a longer word
            o.wholeWord = true;
            check(textedit::countMatches(*doc, QStringLiteral("ימי"), o) == 0, "whole words: a part of a word is not a match");
        }
    }

    // ---- Word: light text on a dark picture stays readable (the picture is made pale)
    {
        const QString dpath = out.filePath("dark-src.pdf");
        {
            QPdfWriter w(dpath);
            w.setResolution(72);
            w.setPageSize(QPageSize(QPageSize::A4));
            w.setPageMargins(QMarginsF(0, 0, 0, 0));
            QPainter p(&w);
            QImage navy(300, 420, QImage::Format_RGB32);
            navy.fill(QColor(15, 30, 80));
            p.drawImage(QRectF(0, 0, 595, 842), navy);
            p.setPen(Qt::white);
            p.setFont(QFont("Arial", 16));
            for (int i = 0; i < 8; ++i)
                p.drawText(QRectF(60, 120 + i * 40, 475, 30), Qt::AlignAbsolute | Qt::AlignRight, QStringLiteral("שורה של טקסט לבן על רקע כהה %1").arg(i + 1));
        }
        PdfDocument::OpenStatus st;
        auto doc = PdfDocument::open(dpath, {}, &st);
        const QString docx = out.filePath("dark.docx");
        QString cerr;
        check(doc && convert::pdfToDocx(*doc, docx, &cerr), "dark page to Word " + cerr);
        QZipReader zip(docx);
        double mean = -1;
        for (const auto& fi : zip.fileInfoList())
            if (fi.filePath.startsWith(QLatin1String("word/media/"))) {
                QImage img;
                img.loadFromData(zip.fileData(fi.filePath));
                if (img.isNull()) continue;
                const QImage small = img.scaled(32, 32).convertToFormat(QImage::Format_RGB32);
                double sum = 0;
                for (int y = 0; y < 32; ++y)
                    for (int x = 0; x < 32; ++x) sum += qGray(small.pixel(x, y));
                mean = sum / 1024;
            }
        check(mean < 0 || mean > 170, QStringLiteral("a dark background picture is made pale in Word (brightness %1)").arg(qRound(mean)));
    }

    // ---- Prepare form: a printed form becomes fillable, and is filled in Hebrew
    {
        const QString fpath = out.filePath("form-src.pdf");
        {
            QPdfWriter w(fpath);
            w.setResolution(72);
            w.setPageSize(QPageSize(QPageSize::A4));
            w.setPageMargins(QMarginsF(0, 0, 0, 0));
            QPainter p(&w);
            p.setFont(QFont("Arial", 12));
            p.setLayoutDirection(Qt::RightToLeft);
            // a ruled table: labels in the top row, empty boxes under them
            p.setPen(QPen(Qt::black, 1));
            const double x0 = 60, x1 = 535, y0 = 100, ym = 122, y1 = 152;
            for (double y : {y0, ym, y1}) p.drawLine(QPointF(x0, y), QPointF(x1, y));
            for (double x : {x0, 218.0, 376.0, x1}) p.drawLine(QPointF(x, y0), QPointF(x, y1));
            p.drawText(QRectF(376, y0, 159, 22), Qt::AlignCenter, QStringLiteral("שם פרטי"));
            p.drawText(QRectF(218, y0, 158, 22), Qt::AlignCenter, QStringLiteral("שם משפחה"));
            p.drawText(QRectF(x0, y0, 158, 22), Qt::AlignCenter, QStringLiteral("מספר זהות"));
            // "Address: ______" and a signature line with its name under it
            p.drawText(QRectF(60, 200, 475, 20), Qt::AlignAbsolute | Qt::AlignRight | Qt::AlignVCenter, QStringLiteral("כתובת: ____________________"));
            p.drawLine(QPointF(330, 300), QPointF(500, 300));
            p.drawText(QRectF(330, 304, 170, 16), Qt::AlignCenter, QStringLiteral("חתימה"));
            // check boxes drawn as squares beside their words
            p.drawRect(QRectF(510, 360, 11, 11));
            p.drawText(QRectF(300, 357, 200, 18), Qt::AlignAbsolute | Qt::AlignRight | Qt::AlignVCenter, QStringLiteral("בקשה חדשה"));
            p.drawRect(QRectF(510, 390, 11, 11));
            p.drawText(QRectF(300, 387, 200, 18), Qt::AlignAbsolute | Qt::AlignRight | Qt::AlignVCenter, QStringLiteral("חידוש"));
        }
        PdfDocument::OpenStatus st;
        auto doc = PdfDocument::open(fpath, {}, &st);
        check(doc != nullptr, "open the printed form");
        if (doc) {
            const auto found = formdetect::detect(*doc);
            QStringList labels;
            int checks = 0;
            for (const auto& g : found) {
                labels << g.label;
                checks += g.kind == formdetect::Guess::Kind::CheckBox ? 1 : 0;
            }
            const auto has = [&](const QString& l) { return labels.contains(l); };
            check(has(QStringLiteral("שם פרטי")) && has(QStringLiteral("שם משפחה")) && has(QStringLiteral("מספר זהות")),
                  QStringLiteral("prepare form: the boxes under their labels (%1)").arg(labels.join(QStringLiteral(", "))));
            check(has(QStringLiteral("כתובת")), "prepare form: underscores after \"Address:\"");
            check(has(QStringLiteral("חתימה")), "prepare form: a line with its name under it");
            check(checks == 2, QStringLiteral("prepare form: two check boxes (%1)").arg(checks));
            int added = 0;
            const QByteArray filled = formdetect::makeFields(*doc, found, &added);
            check(added == found.size() && added >= 6, QStringLiteral("prepare form: %1 fields made").arg(added));
            auto f = PdfDocument::fromData(filled, {}, &st);
            if (f) {
                int typed = 0;
                for (const auto& fi : f->formFields()) {
                    if (fi.name == QStringLiteral("שם פרטי")) typed += f->setFormFieldValue(fi.page, fi.annotIndex, QStringLiteral("דנה")) ? 1 : 0;
                    if (fi.name == QStringLiteral("בקשה חדשה")) typed += f->setFormFieldValue(fi.page, fi.annotIndex, QStringLiteral("yes")) ? 1 : 0;
                }
                auto again = PdfDocument::fromData(f->saveToBytes(), {}, &st);
                bool name = false, ticked = false;
                if (again)
                    for (const auto& fi : again->formFields()) {
                        name = name || (fi.name == QStringLiteral("שם פרטי") && fi.value == QStringLiteral("דנה"));
                        ticked = ticked || (fi.name == QStringLiteral("בקשה חדשה") && fi.checked);
                    }
                check(typed == 2 && name && ticked, "fill the new form in Hebrew, tick a box, and keep it after saving");
                // Tab goes from field to field in reading order (right to left, then down), and back
                QStringList order;
                for (int i = 0; i < 4; ++i) {
                    QRectF r;
                    const int pg = again ? again->focusNextField(true, &r) : -1;
                    for (const auto& fi : again->formFields())
                        if (pg >= 0 && fi.page == pg && fi.rect == r) order << fi.name;
                }
                QRectF r0;
                if (again) again->focusNextField(false, &r0);
                check(order.size() == 4 && order.removeDuplicates() == 0 && order.first() != order.last(),
                      "Tab moves through the fields: " + order.join(QStringLiteral(" > ")));
                // typing in a field is one undo step
                if (again) {
                    const bool before = again->canUndo();
                    again->formChar(0, QChar(u'א').unicode(), 0);
                    again->formChar(0, QChar(u'ב').unicode(), 0);
                    check(!before && again->canUndo() && again->undoLabel().size() > 0, "typing in a field can be undone (Ctrl+Z)");
                    again->formChar(0, QChar(u'ג').unicode(), 0);
                    again->bytesWhileTyping();  // (the copy kept in the background)
                    again->formChar(0, QChar(u'ד').unicode(), 0);
                    auto kept = PdfDocument::fromData(again->saveToBytes(), {}, &st);
                    bool typed4 = false;
                    if (kept)
                        for (const auto& fi : kept->formFields()) typed4 = typed4 || fi.value.contains(QStringLiteral("אבגד"));
                    check(typed4, "what is typed in a field reaches the saved file, every letter of it");
                }
            }
        }
        // many files at once: the same tools, one file after another, the originals untouched
        {
            McpServer server;
            const QString a = out.filePath("batch-a.pdf"), b = out.filePath("batch-b.pdf");
            QFile::remove(a);
            QFile::remove(b);
            const QByteArray before = [&] { QFile x(fpath); return x.open(QIODevice::ReadOnly) ? x.readAll() : QByteArray(); }();
            const auto r1 = server.callTool("pdf_header_footer", {{"path", fpath}, {"output", a}, {"footer_center", "{page} / {pages}"}});
            const auto r2 = server.callTool("pdf_compress", {{"path", fpath}, {"output", b}});
            const QByteArray after = [&] { QFile x(fpath); return x.open(QIODevice::ReadOnly) ? x.readAll() : QByteArray(); }();
            check(!r1.value("isError").toBool() && !r2.value("isError").toBool() && QFileInfo::exists(a) && QFileInfo::exists(b) && before == after,
                  "work on many files: numbered and compressed copies, the original unchanged");
        }
    }

    // ---- PDF/A (archive): fonts embedded from Windows, colour profile, metadata; looks the same
    {
        // a hand-written PDF whose fonts are not in the file: Helvetica (text) and a Hebrew
        // Windows-1255 Arial (codes 0xE0.. are the Hebrew letters)
        QByteArray content = "BT /F1 18 Tf 72 720 Td (Archive test 2026) Tj ET\nBT /F2 18 Tf 72 680 Td <F9ECE5ED> Tj ET\n";
        QByteArray pdf = "%PDF-1.4\n";
        QList<int> offsets;
        auto obj = [&](const QByteArray& body) {
            offsets << int(pdf.size());
            pdf += QByteArray::number(offsets.size()) + " 0 obj\n" + body + "\nendobj\n";
        };
        obj("<< /Type /Catalog /Pages 2 0 R /OpenAction << /S /JavaScript /JS (app.alert(1)) >> >>");
        obj("<< /Type /Pages /Kids [3 0 R] /Count 1 >>");
        obj("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Contents 4 0 R /Resources << /Font << /F1 5 0 R /F2 6 0 R >> >> >>");
        obj("<< /Length " + QByteArray::number(content.size()) + " >>\nstream\n" + content + "endstream");
        obj("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>");
        QByteArray diffs = "[224";
        for (int i = 57664; i <= 57690; ++i) diffs += " /afii" + QByteArray::number(i);
        diffs += "]";
        obj("<< /Type /Font /Subtype /TrueType /BaseFont /Arial /FirstChar 32 /LastChar 255 /Encoding << /BaseEncoding /WinAnsiEncoding /Differences " +
            diffs + " >> >>");
        const int xref = int(pdf.size());
        pdf += "xref\n0 " + QByteArray::number(offsets.size() + 1) + "\n0000000000 65535 f \n";
        for (int o : offsets) pdf += QByteArray::number(o).rightJustified(10, '0') + " 00000 n \n";
        pdf += "trailer\n<< /Size " + QByteArray::number(offsets.size() + 1) + " /Root 1 0 R >>\nstartxref\n" + QByteArray::number(xref) + "\n%%EOF\n";
        auto src = PdfDocument::fromData(pdf, {}, &st);
        check(src != nullptr, "open the PDF with unembedded fonts");
        if (src) {
            check(!pdfa::verify(pdf).isEmpty() && pdfa::claimedConformance(pdf).isEmpty(), "a plain PDF is not PDF/A");
            pdfa::Report rep;
            auto r = pdfa::convert(*src, &rep);
            check(r.ok(), "convert to PDF/A " + r.error);
            if (r.ok()) {
                QFile f(out.filePath("archive.pdf"));
                if (f.open(QIODevice::WriteOnly)) f.write(r.data);
                check(pdfa::claimedConformance(r.data) == QStringLiteral("2B"), "says PDF/A-2b: " + pdfa::claimedConformance(r.data));
                const QStringList left = pdfa::verify(r.data);
                check(left.isEmpty(), "the quick PDF/A check passes: " + left.join(QStringLiteral("; ")));
                check(rep.problems.isEmpty(), "nothing left that could not be done: " + rep.problems.join(QStringLiteral("; ")));
                check(!r.data.contains("/JavaScript"), "JavaScript removed");
                check(r.data.size() < 200000, QStringLiteral("small file with font subsets (%1 bytes)").arg(r.data.size()));
                auto a = PdfDocument::fromData(r.data, {}, &st);
                check(a != nullptr, "the archive copy opens");
                if (a) {
                    const QString t = a->pageText(0);
                    check(t.contains(QStringLiteral("Archive test 2026")) && (t.contains(QStringLiteral("שלום")) || t.contains(QStringLiteral("םולש"))), "the text stays: " + t);
                    // the letters are drawn (not empty boxes): ink where the words are
                    const QImage img = a->render(0, 1.0, true);
                    int ink = 0;
                    for (int y = 60; y < 120 && y < img.height(); ++y)
                        for (int x = 72; x < 300 && x < img.width(); ++x)
                            if (qGray(img.pixel(x, y)) < 128) ++ink;
                    check(ink > 200, QStringLiteral("the embedded fonts draw the text (%1 dark points)").arg(ink));
                }
            }
        }
        // a form with check boxes (ZapfDingbats) and a signed document
        for (const char* name : {"forms.pdf", "signed.pdf"}) {
            auto d = PdfDocument::open(out.filePath(QString::fromLatin1(name)), {}, &st);
            if (!d) continue;
            pdfa::Report rep;
            auto r = pdfa::convert(*d, &rep);
            check(r.ok() && pdfa::verify(r.data).isEmpty() && rep.problems.isEmpty(),
                  QStringLiteral("%1 as PDF/A: %2").arg(QString::fromLatin1(name), rep.problems.join(QStringLiteral("; "))));
        }
    }

    // ---- documents written in Yeria
    {
        QDir wdir(out.filePath("written"));
        QDir().mkpath(wdir.path());
        for (const char* lang : {"he", "en"})
            for (const auto& t : compose::templates(QString::fromLatin1(lang))) {
                const auto r = compose::write(t.source);
                QStringList bad;
                for (const auto& p : r.problems) bad << QStringLiteral("%1: %2").arg(p.line).arg(p.text);
                check(r.ok() && r.pages > 0 && bad.isEmpty(), QStringLiteral("template %1/%2: %3 page(s) %4").arg(QString::fromLatin1(lang), t.id).arg(r.pages).arg(bad.join(QStringLiteral("; "))));
                QFile f(wdir.filePath(QStringLiteral("%1-%2.pdf").arg(QString::fromLatin1(lang), t.id)));
                if (f.open(QIODevice::WriteOnly)) f.write(r.pdf);
                auto d = PdfDocument::fromData(r.pdf, {}, &st);
                check(d && compose::sourceOf(*d) == t.source, "its text is inside it");
            }

        QImage pic(60, 40, QImage::Format_RGB32);
        pic.fill(Qt::red);
        pic.save(wdir.filePath("red [1].png"));
        QFile::remove(wdir.filePath("red.png"));
        QFile::copy(wdir.filePath("red [1].png"), wdir.filePath("red.png"));
        const QString source = QString::fromUtf8(R"TXT(---
lang: he
font: David
title: בדיקה
numbers: א
---
# כותרת ראשונה

המתח הוא 5 V, והסכום 5$ או 10$. שביל C:\Users\x, קו ________, {הערה} ו-2*3*4 כאן^[הערה בתחתית העמוד].

הנוסחה $V_{in} = 12 V$ בתוך השורה, ו**מודגש**.

- סעיף ראשון
- סעיף שני

1. אחת
2. שתיים

| שם | סכום |
|---|:-:|
| אבא | 100 |

![תמונה](red.png){width=20mm alt="ריבוע אדום"}

{field name="שם פרטי" w=40mm} {check name="מסכים"} {digits name="זהות" n=9}

## כותרת קטנה

---page---

[קישור](#כותרת קטנה) לסוף.
)TXT");
        compose::Options o;
        o.baseDir = wdir.path();
        const auto r = compose::write(source, o);
        auto d = PdfDocument::fromData(r.pdf, {}, &st);
        check(r.ok() && r.problems.isEmpty() && r.pages == 2 && d, QStringLiteral("a document is written: %1 pages, %2").arg(r.pages).arg(r.problems.isEmpty() ? QString() : r.problems.first().text));
        if (d) {
            const QString text = d->readableText(0);
            for (const QString& w : {QStringLiteral("המתח הוא"), QStringLiteral("5$ או 10$"), QStringLiteral("C:\\Users\\x"), QStringLiteral("________"), QStringLiteral("{הערה}"), QStringLiteral("2*3*4"), QStringLiteral("סעיף שני"), QStringLiteral("הערה בתחתית העמוד")})
                check(text.contains(w), QStringLiteral("written: %1").arg(w));
            check(d->search(QStringLiteral("5 V"), false, false).size() == 1, "a quantity in a Hebrew line is found as it is written");
            check(d->outline().size() == 1 && d->outline().first().children.size() == 1, "its headings are bookmarks");
            int kinds = 0;
            for (const auto& a : d->annotations(0)) kinds += a.subtype == FPDF_ANNOT_WIDGET;
            check(d->hasForm() && kinds == 3, QStringLiteral("its fields can be filled in (%1)").arg(kinds));
            QDir back(wdir.filePath("back"));
            back.removeRecursively();
            QDir().mkpath(back.path());
            check(compose::takeOut(*d, back.path()) == source && QFile::exists(back.filePath("red.png")), "the text and its picture come out again");
            // a word that is blacked out does not stay in the text inside the file
            const auto hits = d->search(QStringLiteral("אבא"), false, false);
            QMap<int, QVector<QRectF>> marks;
            if (!hits.isEmpty()) marks.insert(hits.first().page, hits.first().rects);
            RedactionResult rr;
            check(!hits.isEmpty() && applyRedactions(*d, marks, RedactMode::RemoveObjects, Qt::black, &rr) && compose::sourceOf(*d).isEmpty() && !d->saveToBytes().contains("yeria-document"), "blacking out also removes the text inside the file");
        }
        {
            auto e = PdfDocument::fromData(r.pdf, {}, &st);
            check(e && e->deletePages({1}) && compose::sourceOf(*e).isEmpty(), "deleting a page also removes the text inside the file");
        }
        // what must not leave the office
        {
            const auto leak = compose::write(QString::fromUtf8(R"TXT(---
lang: he
author: דני
---
פרטים:

```draw {width=12cm}
size 340 70
text 170 40 תעודת זהות 123456782
rect 40 24 260 24 fill=black
```

| שם | סכום |
|---|---|
| ראשון | 100 |
)TXT"));
            auto l = PdfDocument::fromData(leak.pdf, {}, &st);
            const auto found = l ? presend::check(*l) : QVector<presend::Finding>();
            auto has = [&](presend::What w) { return std::count_if(found.begin(), found.end(), [&](const auto& f) { return f.what == w; }); };
            check(has(presend::What::Covered) == 1 && has(presend::What::Files) == 1 && has(presend::What::Writer) == 1 && !found.isEmpty() && found[0].text.contains(QStringLiteral("123456782")),
                  QStringLiteral("before sending: words under a box, the text inside, the writer (%1): %2").arg(found.size()).arg(found.value(0).text));
            RedactionResult rr;
            check(l && !found.isEmpty() && applyRedactions(*l, found[0].marks, RedactMode::RemoveObjects, Qt::black, &rr) && presend::leaks(*l).isEmpty() && l->search(QStringLiteral("123456782"), false, false).isEmpty(), "and they are really gone afterwards");
        }
        // the details of a person, in the fields that ask for them
        {
            using details::Item;
            Item it = Item::Today;
            const QList<QPair<QString, Item>> labels{{QStringLiteral("שם פרטי"), Item::FirstName}, {QStringLiteral("שם משפחה:"), Item::LastName}, {QStringLiteral("מס' ת\"ז"), Item::Id}, {QStringLiteral("מספר זהות (9 ספרות)"), Item::Id}, {QStringLiteral("טלפון נייד"), Item::Mobile},
                                                     {QStringLiteral("טל'"), Item::Phone}, {QStringLiteral("דוא\"ל"), Item::Email}, {QStringLiteral("כתובת מגורים"), Item::Address}, {QStringLiteral("Last name"), Item::LastName}, {QStringLiteral("שם מלא"), Item::FullName}, {QStringLiteral("תאריך לידה"), Item::BirthDate}, {QStringLiteral("תאריך"), Item::Today}};
            QStringList wrong;
            for (const auto& [l, want] : labels)
                if (!details::itemOf(l, &it) || it != want) wrong << l;
            for (const QString& l : {QStringLiteral("שם פרטי של בן הזוג"), QStringLiteral("שם הילד"), QStringLiteral("תאריך תחילת עבודה"), QStringLiteral("שם עורך הדין"), QStringLiteral("הערות")})
                if (details::itemOf(l, &it)) wrong << l;
            check(wrong.isEmpty(), "labels of a form are understood: " + wrong.join(QStringLiteral(", ")));
            details::Person me{QStringLiteral("אני"), {{Item::FirstName, QStringLiteral("ישראל")}, {Item::LastName, QStringLiteral("ישראלי")}, {Item::Id, QStringLiteral("12345678-2")}, {Item::Mobile, QStringLiteral("050-1234567")}}};
            const auto kept = details::unlock(details::lock({me}));
            check(kept.size() == 1 && kept[0].values.value(Item::Id) == me.values.value(Item::Id) && !QByteArray::fromBase64(details::lock({me})).contains("12345678"), "the details are kept, and are not readable in the settings");
            const auto form = compose::write(QStringLiteral("---\nlang: he\n---\n{field name=\"שם פרטי\"}\n\n{digits name=\"מספר זהות\" n=9}\n\n{field name=\"טלפון נייד\"}\n\n{field name=\"שם משפחה\"}\n\n{field name=\"שם פרטי 2\" tip=\"שם פרטי\"}\n"));
            auto f = PdfDocument::fromData(form.pdf, {}, &st);
            int again = 0;
            const auto plan = f ? details::plan(*f, me, &again) : QVector<details::Fill>();
            const int n = f ? details::fill(*f, plan, QStringLiteral("x")) : 0;
            QStringList values;
            if (f) for (const auto& x : f->formFields()) values << x.value;
            check(n == 4 && again == 1 && values.contains(QStringLiteral("123456782")) && values.contains(QStringLiteral("ישראלי")) && values.count(QStringLiteral("ישראל")) == 1, QStringLiteral("a form is filled in (%1, %2 left): %3").arg(n).arg(again).arg(values.join(QStringLiteral(" | "))));
            check(f && f->canUndo(), "as one step that can be undone");
        }
        // corrections marked on the PDF find their place in the text
        {
            const QString body = QStringLiteral("# המחיר\n\n1. הקונה ישלם **85** כתרים, לפי סעיף [[a]].\n2. הקונה ישלם ריבית.\n\nסוף דבר.\n");
            const QString src = QStringLiteral("---\nlang: he\nclauses: yes\n---\n") + body.left(body.indexOf(QStringLiteral("ריבית")) + 6) + QStringLiteral(" {id=a}") + body.mid(body.indexOf(QStringLiteral("ריבית")) + 6);
            const auto w = compose::write(src);
            const auto parts2 = compose::split(src);
            QVector<proof::Comment> cs(4);
            auto at = [&](int line) { for (const auto& p : w.places) if (p.line == line) return p; return compose::Place(); };
            for (auto& c : cs) c.page = 0, c.start = c.rect = QRectF(200, at(7).y + 4, 50, 10);
            cs[0].kind = proof::Kind::Replace, cs[0].marked = QStringLiteral("85 כתרים"), cs[0].text = QStringLiteral("95 כתרים");
            cs[1].kind = proof::Kind::Strike, cs[1].marked = QStringLiteral("לפי סעיף 1.2 .");
            cs[2].kind = proof::Kind::Insert, cs[2].before = QStringLiteral("הקונה"), cs[2].after = QStringLiteral("ישלם"), cs[2].text = QStringLiteral("בלבד");
            cs[3].kind = proof::Kind::Replace, cs[3].marked = QStringLiteral("אין כזה"), cs[3].text = QStringLiteral("x");
            const auto f = compose::locate(parts2.body, parts2.bodyLine, w.places, w.clauses, cs);
            auto cut = [&](int k) { return parts2.body.mid(f[k].from, f[k].to - f[k].from); };
            check(w.clauses.size() == 3 && w.clauses[2].number == QLatin1String("1.2"), "clauses are numbered");
            check(f.size() == 4 && cut(0) == QStringLiteral("85** כתרים") && f[0].sure && f[0].change, "a correction is found in the text: " + (f.size() == 4 ? cut(0) : QString()));
            check(f.size() == 4 && cut(1) == QStringLiteral(" לפי סעיף [[a]].") && f[1].put.isEmpty(), "also a number of a clause: " + (f.size() == 4 ? cut(1) : QString()));
            check(f.size() == 4 && f[2].from == f[2].to && f[2].sure && parts2.body.left(f[2].from).endsWith(QStringLiteral("1. הקונה")) && f[2].put == QStringLiteral(" בלבד"), "an addition goes between the words");
            check(f.size() == 4 && !f[3].change, "what is not there is said to be not there");
            const auto rv = compose::review(QStringLiteral("---\nlang: he\nclauses: yes\n---\n# א\n\n1. המוכר (להלן: \"הספק\") ימכור ימכור [מה], לפי סעיף 4.7 (ראו שם.\n"));
            QStringList said;
            for (const auto& p : rv) said << p.text;
            check(rv.size() == 5, QStringLiteral("a second reading finds five things: %1").arg(said.join(QStringLiteral(" | "))));
        }
        // a text from somebody else reaches no file but its own pictures
        o.byName = true;
        for (const char* name : {"../written/red.png", "C:/Windows/red.png", "\\\\server\\share\\red.png"}) {
            const auto x = compose::write(QStringLiteral("א\n\n![](%1)\n").arg(QString::fromLatin1(name)), o);
            check(x.ok() && x.problems.size() == 1, QStringLiteral("a picture elsewhere is not opened: %1").arg(QString::fromLatin1(name)));
        }
        const auto parts = compose::split(source);
        check(compose::join(parts) == source && parts.bodyLine == 7 && parts.value(QStringLiteral("title")) == QStringLiteral("בדיקה"), "settings and text, apart and together");
        for (const QString& s : {QString(), QStringLiteral("---"), QStringLiteral("|"), QStringLiteral("```draw"), QStringLiteral(":::"), QStringLiteral("$$"), QStringLiteral("{"), QStringLiteral("^["), QStringLiteral("[columns 9]\nא"), QStringLiteral("|---|"), QStringLiteral("::: tip\n::: warn\nא"), QStringLiteral("---\npage: 0x0\nsize: -5\nmargins: 900\n---\nא"),
                                 QStringLiteral("```draw\nsize 0 0\nplot 0 0 0 0 0 0 0 0\ncurve 1/x\n```"), QStringLiteral("$\\frac{a}{$ $\\sqrt$"), QStringLiteral("| {:cols=50 rows=50} |\n| א |"), QStringLiteral("א").repeated(3000)})
            check(compose::write(s).ok(), QStringLiteral("odd text is still a document: %1").arg(s.left(20).simplified()));
        if (const QString file = qEnvironmentVariable("YERIA_WRITE"); !file.isEmpty()) {  // how long the quick look of a real document takes
            QFile f(file);
            if (f.open(QIODevice::ReadOnly)) {
                compose::Options q;
                q.draft = true;
                q.baseDir = QFileInfo(file).absolutePath();
                QElapsedTimer t;
                t.start();
                const auto x = compose::write(QString::fromUtf8(f.readAll()), q);
                printf("       quick look: %d pages in %lld ms\n", x.pages, t.elapsed());
            }
        }
        // ---- the same document on the page that a person writes on, and back
        auto round = [&](const QString& name, const QString& src, const QString& dir) {
            compose::Options q;
            q.baseDir = dir;
            const auto p0 = compose::split(src);
            const auto sheet = compose::page::Sheet::of(p0);
            QTextDocument doc;
            compose::page::write(&doc, p0);
            auto p1 = p0;
            const auto back = compose::page::read(&doc, sheet);
            p1.body = back.body;
            check(back.at.size() == back.body.size(), QStringLiteral("every letter knows its place: %1").arg(name));
            compose::page::write(&doc, p1);
            const QString again = compose::page::read(&doc, sheet).body;
            int differs = 0;
            while (differs < again.size() && differs < p1.body.size() && again[differs] == p1.body[differs]) ++differs;
            check(again == p1.body, QStringLiteral("written on the page, read and written again, it is the same: %1 %2").arg(name, again == p1.body ? QString() : (p1.body.mid(std::max(0, differs - 60), 160) + QStringLiteral(" <<>> ") + again.mid(std::max(0, differs - 60), 160)).replace(QChar(10), '|')));
            const auto a = compose::write(src, q), b = compose::write(compose::join(p1), q);
            auto da = PdfDocument::fromData(a.pdf, {}, &st), db = PdfDocument::fromData(b.pdf, {}, &st);
            QStringList problems;
            for (const auto& x : b.problems) problems << QStringLiteral("%1: %2").arg(x.line).arg(x.text);
            check(a.problems.size() == b.problems.size(), QStringLiteral("nothing in it is misunderstood: %1 %2").arg(name, problems.join(QStringLiteral("; "))));
            bool same = da && db && da->pageCount() == db->pageCount();
            QString where = same ? QString() : QStringLiteral("%1 and %2 pages").arg(a.pages).arg(b.pages);
            for (int i = 0; da && db && i < std::min(da->pageCount(), db->pageCount()); ++i) {
                const QString ta = da->readableText(i), tb = db->readableText(i);
                if (ta == tb) continue;
                same = false;
                int k = 0;
                while (k < ta.size() && k < tb.size() && ta[k] == tb[k]) ++k;
                where += QStringLiteral(" page %1: [%2] [%3]").arg(i + 1).arg(ta.mid(std::max(0, k - 30), 80), tb.mid(std::max(0, k - 30), 80)).replace('\n', '|');
                break;
            }
            check(same, QStringLiteral("the pages are the same: %1 %2").arg(name, where));
            if (const QString to = qEnvironmentVariable("YERIA_ROUND_TO"); !to.isEmpty()) {
                QFile f(QDir(to).filePath(QFileInfo(name).fileName() + QStringLiteral(".round.txt")));
                if (f.open(QIODevice::WriteOnly)) f.write(compose::join(p1).toUtf8()); QFile g(f.fileName() + QStringLiteral("2")); if (g.open(QIODevice::WriteOnly)) p1.body = again, g.write(compose::join(p1).toUtf8());
            }
        };
        for (const char* lang : {"he", "en"})
            for (const auto& t : compose::templates(QString::fromLatin1(lang))) round(QString::fromLatin1(lang) + '-' + t.id, t.source, {});
        round(QStringLiteral("test"), source, wdir.path());
        round(QStringLiteral("signs"), QString::fromUtf8(R"TXT(---
lang: he
---
{/}1. לא רשימה

{/}# לא כותרת, \*כוכבית\* ו-\$5\$ ו-\{סוגר\} ו-\[סוגר\](x) \_\_קו\_\_

שורה\
{/}- עוד שורה\
{/}\
סוף

1. אחת
   והמשך
  א. בפנים
  ב. עוד
2. שתיים

ביניים

3. שלוש

5) חמש

- נקודה

{align=center size=20 b}
אמצע {b=no}לא מודגש{/}

# כותרת \{א\} {}

[lines 3]

| {:fill=#eeeeee cols=2} א \| ב | ג |
|---|---|:-:|
| {:rows=2} שורה<br>שנייה | {b}2{/} | 3 |
| {align} | {/}--- |

::: tip שימו לב
בפנים

| א | ב |

- נקודה
:::

::: center
באמצע

גם
:::

הערה^[עם **הדגשה** ו-$x$].
)TXT"), {});
        for (const QString& file : qEnvironmentVariable("YERIA_ROUND").split(';', Qt::SkipEmptyParts)) {
            QFile f(file);
            if (f.open(QIODevice::ReadOnly)) round(file, QString::fromUtf8(f.readAll()).replace(QStringLiteral("\r\n"), QStringLiteral("\n")), QFileInfo(file).absolutePath());
        }

        double v = 0;
        check(drawing::evaluate(QStringLiteral("2*sin(pi/2)+3^2"), 0, &v) && std::abs(v - 11) < 1e-9 && !drawing::evaluate(QStringLiteral("2+*3"), 0, &v), "expressions of graphs");
        check(compose::hebrewNumber(15) == QStringLiteral("טו") && compose::hebrewNumber(344) == QStringLiteral("שמד"), "numbers in Hebrew letters");
    }

    // ---- search in a folder
    {
        QDir fdir(out.filePath("folder-search"));
        fdir.removeRecursively();
        QDir().mkpath(fdir.filePath("sub"));
        QFile::copy(out.filePath("compare-v1.pdf"), fdir.filePath("minutes.pdf"));
        QFile::copy(out.filePath("convert-src.pdf"), fdir.filePath("sub/list.pdf"));
        QFile::copy(out.filePath("convert.docx"), fdir.filePath("sub/list.docx"));
        {
            qpdftools::EncryptOptions leo;
            leo.userPassword = "1234";
            leo.ownerPassword = "owner";
            auto le = qpdftools::encrypt(readAll(out.filePath("compare-v2.pdf")), {}, leo);
            QFile lf(fdir.filePath("locked.pdf"));
            if (le.ok() && lf.open(QIODevice::WriteOnly)) lf.write(le.data);
        }
        foldersearch::Options fo;
        const QStringList files = foldersearch::files(fdir.path(), fo);
        check(files.size() >= 3, QStringLiteral("files in the folder: %1").arg(files.size()));
        int pdfHits = 0, docxHits = 0, budget = 0;
        bool locked = false;
        for (const QString& f : files) {
            const auto r = foldersearch::searchFile(f, QStringLiteral("פריט"), fo);
            if (f.endsWith("list.pdf")) pdfHits = r.hits.size();
            if (f.endsWith("list.docx")) docxHits = r.hits.size();
            if (f.endsWith("locked.pdf")) locked = r.status == foldersearch::FileResult::Status::Locked;
            budget += foldersearch::searchFile(f, QStringLiteral("התקציב"), fo).hits.size();
            if (f.endsWith("list.pdf") && !r.hits.isEmpty())
                check(r.hits.first().page == 0 && r.hits.first().context.mid(r.hits.first().at, r.hits.first().length) == QStringLiteral("פריט"),
                      "match with its page and context: " + r.hits.first().context);
        }
        check(pdfHits == 2 && docxHits == 2, QStringLiteral("word found in a PDF in a subfolder (%1) and in a Word file (%2)").arg(pdfHits).arg(docxHits));
        check(budget == 1, QStringLiteral("another word found only where it is (%1)").arg(budget));
        check(locked, "a file with a password is reported, not searched");
        fo.subfolders = false;
        check(foldersearch::files(fdir.path(), fo).size() == files.size() - 2, "without subfolders");
    }

    RenderWorker::shutdown();
    printf("\n%s: %d failure(s)\n", g_fail ? "FAILED" : "PASSED", g_fail);
    return g_fail ? 1 : 0;
}
