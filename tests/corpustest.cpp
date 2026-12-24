// Yeria - a test over a folder of real PDFs (not part of CI: the folder is private).
//
//   yeria-corpustest labels <folder> <labels.json>
//       finds form labels ("Date:", "שם:") with room beside them to write in
//   yeria-corpustest fields <folder> <outdir>
//       finds where each form expects writing (Prepare form) and draws it on the page pictures
//   yeria-corpustest fill <labels.json> <values.json> <outdir> [<folder>]
//       types a value next to each label the way a person would (a click beside the label),
//       then checks that the text sits on the label's line, in its size, on the right side,
//       over empty paper only, and survives saving; with <folder>, also converts every file
//       with pictures to Word and Markdown and counts the pictures that arrive
//
//   yeria-corpustest paragraphs <folder>
//       a paragraph of each page written anew: does it keep its font, its edges and its letters?
//   yeria-corpustest content <folder> [edit]
//       is every page's content followed as PDFium reads it (PageEdit)? With "edit", also changes a
//       word on the first pages and says how the rest of the page looks
//
// values.json maps a label to the text to type (made by a language model, or by hand); labels
// without a value get a plain one.
#include "core/Convert.h"
#include "core/FormDetect.h"
#include "core/Layout.h"
#include "core/PageEdit.h"
#include "core/PdfDocument.h"
#include "core/Pdfium.h"
#include "core/TextEdit.h"
#include "core/Tools.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QRegularExpression>
#include <QtCore/private/qzipreader_p.h>

#include <fpdf_edit.h>

#include <algorithm>
#include <cstdio>

#ifdef _WIN32
#include <windows.h>
#endif

using namespace yeria;

namespace {

const double kScale = 2.0;  // render scale: 2 pixels per point

QString trimmedLabel(const QString& t) {
    QString s = t.trimmed();
    while (s.endsWith(QLatin1Char(':')) || s.endsWith(QLatin1Char('_')) || s.endsWith(QLatin1Char('.')) || s.endsWith(QLatin1Char(' '))) s.chop(1);
    return s.trimmed();
}

int darkIn(const QImage& img, const QRectF& ptRect) {
    const QRect r = QRectF(ptRect.topLeft() * kScale, ptRect.size() * kScale).toRect().intersected(img.rect());
    int n = 0;
    for (int y = r.top(); y <= r.bottom(); ++y)
        for (int x = r.left(); x <= r.right(); ++x)
            if (qGray(img.pixel(x, y)) < 160) ++n;
    return n;
}

// The baseline of the ink in a region: the most common lowest dark pixel of the columns
// (letters that go below the line, like ק or g, are fewer than those that sit on it)
double inkBaseline(const QImage& img, const QRectF& ptRect, bool* found) {
    const QRect r = QRectF(ptRect.topLeft() * kScale, ptRect.size() * kScale).toRect().intersected(img.rect());
    QMap<int, int> bottoms;
    for (int x = r.left(); x <= r.right(); ++x)
        for (int y = r.bottom(); y >= r.top(); --y)
            if (qGray(img.pixel(x, y)) < 140) {
                ++bottoms[y];
                break;
            }
    *found = !bottoms.isEmpty();
    int best = 0, bestCount = -1;
    for (auto it = bottoms.cbegin(); it != bottoms.cend(); ++it)
        if (it.value() > bestCount) {
            bestCount = it.value();
            best = it.key();
        }
    return (best + 1) / kScale;
}

QJsonDocument readJson(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QJsonDocument::fromJson(f.readAll());
}

void writeJson(const QString& path, const QJsonDocument& d) {
    QFile f(path);
    if (f.open(QIODevice::WriteOnly)) f.write(d.toJson());
}

// ---------------------------------------------------------------- content
int checkContent(const QString& folder, bool edit) {
    QDirIterator it(folder, {QStringLiteral("*.pdf")}, QDir::Files, QDirIterator::Subdirectories);
    QStringList files;
    while (it.hasNext()) files << it.next();
    files.sort();
    int pages = 0, bad = 0, edits = 0, refused = 0, n = 0;
    for (const QString& file : files) {
        PdfDocument::OpenStatus st;
        auto doc = PdfDocument::open(file, {}, &st);
        ++n;
        if (!doc) continue;
        if (doc->pageCount() <= 120) {
            const QStringList u = pagecontent::unmatchedPages(*doc);
            pages += doc->pageCount();
            bad += int(u.size());
            for (const QString& x : u) printf("file %d  %s\n", n, qPrintable(x));
        }
        for (int p = 0; edit && p < std::min(3, doc->pageCount()); ++p) {
            const auto lines = layout::pageLines(*doc, p);
            if (lines.isEmpty()) continue;
            const auto line = textedit::lineAt(*doc, p, lines[lines.size() / 2].rect.center(), true);
            if (!line.valid() || line.text.size() < 3) continue;
            QString t = line.text;
            t.chop(1);
            bool no = false;
            QObject::connect(doc.get(), &PdfDocument::editRefused, doc.get(), [&no] { no = true; });
            fprintf(stderr, "file %d ", n);
            textedit::replaceLine(*doc, line, t);
            ++edits;
            refused += no;
        }
        fflush(stdout);
    }
    printf("%d pages, %d not followed; %d edits, %d refused\n", pages, bad, edits, refused);
    return 0;
}

// ---------------------------------------------------------------- paragraphs
// A whole paragraph is written anew with words of its own (the first two change places, the last one is doubled):
// it keeps its edges, its font and the number of its letters, and nothing around it changes
int checkParagraphs(const QString& folder) {
    QDirIterator it(folder, {QStringLiteral("*.pdf")}, QDir::Files, QDirIterator::Subdirectories);
    QStringList files;
    while (it.hasNext()) files << it.next();
    files.sort();
    int n = 0, tried = 0, own = 0, similar = 0, failed = 0, moved = 0, lost = 0;
    for (const QString& file : files) {
        PdfDocument::OpenStatus st;
        auto doc = PdfDocument::open(file, {}, &st);
        ++n;
        if (!doc) continue;
        for (int p = 0; p < std::min(3, doc->pageCount()); ++p) {
            const auto lines = layout::pageLines(*doc, p);
            textedit::Paragraph para;
            for (const auto& l : lines) {
                para = textedit::paragraphAt(*doc, p, l.rect.center());
                if (para.valid() && para.lines.size() >= 2 && !para.list && para.text.count(' ') > 6 && !para.text.contains('\n')) break;
                para = {};
            }
            if (!para.valid() || textedit::isScanText(*doc, p, para.lines.first().objects.first())) continue;
            QStringList w = para.text.split(' ', Qt::SkipEmptyParts);
            w.swapItemsAt(0, 1);
            w << w.last();
            auto count = [&] {
                QString t = doc->pageText(p);
                t.removeIf([](QChar c) { return c.isSpace() || c.unicode() < 32; });
                return int(t.size());
            };
            const int before = count();
            const QRectF was = para.viewRect;
            const auto r = textedit::replaceParagraph(*doc, para, w.join(' '));
            ++tried;
            own += r == textedit::EditResult::SameFont;
            similar += r == textedit::EditResult::NewFont;
            failed += r == textedit::EditResult::Failed;
            if (r == textedit::EditResult::Failed) continue;
            const auto now = textedit::paragraphAt(*doc, p, QPointF(para.rtl ? was.right() - 3 : was.left() + 3, para.lines.first().viewRect.center().y()));
            const double over = now.valid() ? std::max(now.viewRect.right() - was.right(), was.left() - now.viewRect.left()) : 99;
            const int letters = count() - before - int(w.last().size());
            if (over > 1.5) ++moved;
            if (std::abs(letters) > 1) ++lost;
            if (over > 1.5 || std::abs(letters) > 1) {
                if (qEnvironmentVariableIsSet("YERIA_PICTURES")) {  // (before and after, for a developer)
                    const QString base = qEnvironmentVariable("YERIA_PICTURES") + QStringLiteral("/%1-%2-").arg(n).arg(p + 1);
                    doc->render(p, 1.5).save(base + QStringLiteral("after.png"));
                    doc->saveAs(base + QStringLiteral("after.pdf"));
                    doc->undo();
                    doc->render(p, 1.5).save(base + QStringLiteral("before.png"));
                    doc->redo();
                }
                printf("file %d page %d: %s font, edge %+.1f, letters %+d, %d lines, rtl %d\n", n, p + 1, r == textedit::EditResult::SameFont ? "own" : "similar", over, letters, int(para.lines.size()), int(para.rtl));
            }
        }
        fflush(stdout);
    }
    printf("%d paragraphs: %d in their own font, %d in a similar one, %d failed; %d beyond their edges, %d with letters more or less\n", tried, own, similar, failed, moved, lost);
    return 0;
}

// ---------------------------------------------------------------- labels
int findLabels(const QString& folder, const QString& outJson) {
    QJsonArray all;
    QDirIterator it(folder, {QStringLiteral("*.pdf")}, QDir::Files, QDirIterator::Subdirectories);
    QStringList files;
    while (it.hasNext()) files << it.next();
    files.sort();
    for (const QString& file : files) {
        PdfDocument::OpenStatus st;
        auto doc = PdfDocument::open(file, {}, &st);
        if (!doc) continue;
        int found = 0;
        for (int p = 0; p < std::min(2, doc->pageCount()) && found < 3; ++p) {
            const QImage img = doc->render(p, kScale, true);
            const QSizeF ps = doc->pageSize(p);
            const auto lines = layout::pageLines(*doc, p);
            for (const auto& l : lines) {
                if (found >= 3) break;
                // "Date: ______": a run of underscores (or dots) after a label is the field
                {
                    bool added = false;
                    for (int w = 0; w < l.words.size() && !added; ++w) {
                        const QString wt = l.words[w].text;
                        static const QRegularExpression fieldRun(QStringLiteral("^[_.\\x{2026}]{4,}$"));
                        static const QRegularExpression joined(QStringLiteral("^(.+):([_.\\x{2026}]{4,})$"));
                        QString label;
                        QRectF field, labelRect;
                        const auto jm = joined.match(wt);
                        if (jm.hasMatch()) {  // "Date:______" as one word: its box split by letters
                            const QRectF r = l.words[w].rect;
                            const double share = double(jm.captured(2).size()) / wt.size();
                            field = l.rtl ? QRectF(r.left(), r.top(), r.width() * share, r.height())
                                          : QRectF(r.right() - r.width() * share, r.top(), r.width() * share, r.height());
                            labelRect = l.rtl ? QRectF(field.right(), r.top(), r.width() - field.width(), r.height())
                                              : QRectF(r.left(), r.top(), r.width() - field.width(), r.height());
                            for (int k = 0; k < w; ++k) {
                                label += l.words[k].text + QLatin1Char(' ');
                                labelRect = labelRect.united(l.words[k].rect);
                            }
                            label += jm.captured(1);
                        } else {
                            if (w == 0 || !fieldRun.match(wt).hasMatch() || !l.words[w - 1].text.endsWith(QLatin1Char(':'))) continue;
                            for (int k = 0; k < w; ++k) label += l.words[k].text + QLatin1Char(' ');
                            field = l.words[w].rect;
                            labelRect = l.words[0].rect;
                            for (int k = 1; k < w; ++k) labelRect = labelRect.united(l.words[k].rect);
                        }
                        label = trimmedLabel(label);
                        if (label.size() < 2 || label.size() > 28) continue;
                        // the paper above the line is empty
                        if (field.width() < 30 || darkIn(img, QRectF(field.left() + 2, field.top() - l.size * 0.3, field.width() - 4, field.height() * 0.6 + l.size * 0.3)) > 6) continue;
                        QJsonObject o;
                        o[QStringLiteral("file")] = file;
                        o[QStringLiteral("page")] = p;
                        o[QStringLiteral("label")] = label;
                        o[QStringLiteral("kind")] = QStringLiteral("underscore");
                        o[QStringLiteral("rtl")] = l.rtl;
                        o[QStringLiteral("size")] = l.size;
                        o[QStringLiteral("baseline")] = l.baseline;
                        const QRectF lr = labelRect;
                        o[QStringLiteral("rect")] = QJsonArray{lr.x(), lr.y(), lr.width(), lr.height()};
                        o[QStringLiteral("field")] = QJsonArray{field.x(), field.y(), field.width(), field.height()};
                        all << o;
                        ++found;
                        added = true;
                    }
                    if (added) continue;
                }
                const QString t = l.text.trimmed();
                if (!t.endsWith(QLatin1Char(':')) || t.size() < 3 || t.size() > 28 || l.size < 6 || l.size > 24) continue;
                const QString label = trimmedLabel(t);
                if (label.size() < 2 || label.contains(QRegularExpression(QStringLiteral("\\d{3,}")))) continue;
                // room to write: 110 points of empty paper on the far side of the colon
                const double gap = l.size * 0.6;
                const QRectF field = l.rtl ? QRectF(l.rect.left() - gap - 110, l.rect.top(), 110, l.rect.height())
                                           : QRectF(l.rect.right() + gap, l.rect.top(), 110, l.rect.height());
                if (field.left() < 10 || field.right() > ps.width() - 10) continue;
                if (darkIn(img, field.adjusted(0, 1, 0, -1)) > 4) continue;
                QJsonObject o;
                o[QStringLiteral("file")] = file;
                o[QStringLiteral("page")] = p;
                o[QStringLiteral("label")] = label;
                o[QStringLiteral("kind")] = QStringLiteral("colon");
                o[QStringLiteral("rtl")] = l.rtl;
                o[QStringLiteral("size")] = l.size;
                o[QStringLiteral("baseline")] = l.baseline;
                o[QStringLiteral("rect")] = QJsonArray{l.rect.x(), l.rect.y(), l.rect.width(), l.rect.height()};
                all << o;
                ++found;
            }
        }
    }
    writeJson(outJson, QJsonDocument(all));
    printf("%d labels in %d files\n", int(all.size()), int(files.size()));
    return 0;
}

// ---------------------------------------------------------------- fill
struct Outcome {
    int tried = 0, snapped = 0, sizeOk = 0, sideOk = 0, baselineOk = 0, clean = 0, saved = 0;
};

int countZipImages(const QString& docx) {
    QZipReader z(docx);
    int n = 0;
    for (const auto& fi : z.fileInfoList())
        if (fi.filePath.startsWith(QLatin1String("word/media/"))) ++n;
    return n;
}

int countPageImages(PdfDocument& doc, int page) {
    YERIA_PDFIUM_LOCK;
    FPDF_PAGE p = doc.core()->page(page);
    if (!p) return 0;
    int n = 0;
    std::function<void(FPDF_PAGEOBJECT, int)> walk = [&](FPDF_PAGEOBJECT o, int depth) {
        const int t = FPDFPageObj_GetType(o);
        if (t == FPDF_PAGEOBJ_IMAGE) {
            float l, b, r, tp;
            if (FPDFPageObj_GetBounds(o, &l, &b, &r, &tp) && r - l >= 24 && tp - b >= 24) ++n;
        } else if (t == FPDF_PAGEOBJ_FORM && depth < 8) {
            const int k = FPDFFormObj_CountObjects(o);
            for (int i = 0; i < k; ++i) walk(FPDFFormObj_GetObject(o, i), depth + 1);
        }
    };
    const int k = FPDFPage_CountObjects(p);
    for (int i = 0; i < k; ++i) walk(FPDFPage_GetObject(p, i), 0);
    return n;
}

int fill(const QString& labelsJson, const QString& valuesJson, const QString& outDir, const QString& folder) {
    QDir out(outDir);
    out.mkpath(QStringLiteral("."));
    out.mkpath(QStringLiteral("crops"));
    const QJsonArray labels = readJson(labelsJson).array();
    const QJsonObject values = readJson(valuesJson).object();
    QJsonArray results;
    Outcome total;
    // one document at a time, all its labels filled in it
    QMap<QString, QList<QJsonObject>> byFile;
    for (const auto& v : labels) byFile[v.toObject().value(QStringLiteral("file")).toString()] << v.toObject();
    int fileNo = 0;
    for (auto fit = byFile.cbegin(); fit != byFile.cend(); ++fit, ++fileNo) {
        PdfDocument::OpenStatus st;
        auto doc = PdfDocument::open(fit.key(), {}, &st);
        if (!doc) continue;
        QList<QJsonObject> done;
        for (QJsonObject o : fit.value()) {
            const int page = o.value(QStringLiteral("page")).toInt();
            const QJsonArray ra = o.value(QStringLiteral("rect")).toArray();
            const QRectF lrect(ra[0].toDouble(), ra[1].toDouble(), ra[2].toDouble(), ra[3].toDouble());
            const bool rtl = o.value(QStringLiteral("rtl")).toBool();
            const double size = o.value(QStringLiteral("size")).toDouble();
            const QString label = o.value(QStringLiteral("label")).toString();
            QString value = values.value(label).toString().trimmed();
            if (value.isEmpty()) value = rtl ? QStringLiteral("בדיקה 123") : QStringLiteral("Test 123");
            o[QStringLiteral("value")] = value;
            ++total.tried;
            const QImage before = doc->render(page, kScale, true);
            // a click just past the colon, at the middle of the label's line
            const bool underscore = o.value(QStringLiteral("kind")).toString() == QLatin1String("underscore");
            const QJsonArray fa = o.value(QStringLiteral("field")).toArray();
            const QRectF frect = underscore ? QRectF(fa[0].toDouble(), fa[1].toDouble(), fa[2].toDouble(), fa[3].toDouble()) : QRectF();
            // a click just past the colon (or at the start of the underscores), at the middle of the line
            const QPointF click = underscore ? QPointF(rtl ? frect.right() - 3 : frect.left() + 3, frect.center().y())
                                             : QPointF(rtl ? lrect.left() - size * 0.5 : lrect.right() + size * 0.5, lrect.center().y());
            tools::TextStyle ts;
            ts.font = QFont(QStringLiteral("Arial"), 12);
            const tools::TextPlace place = tools::placeText(*doc, page, click, ts);
            o[QStringLiteral("snapped")] = place.snapped;
            if (place.snapped) ++total.snapped;
            if (place.size > 0) ts.font.setPointSizeF(place.size);
            const bool sizeOk = std::abs(ts.font.pointSizeF() - size) <= 1.0;
            const bool sideOk = rtl ? place.growLeft == 1 : place.growLeft != 1;
            if (sizeOk) ++total.sizeOk;
            if (sideOk) ++total.sideOk;
            // the box as the editor makes it for this text
            const QSizeF bs = tools::textBoxSize(value, ts);
            const QRectF box = place.growLeft == 1 ? QRectF(QPointF(place.box.left() - bs.width(), place.box.top()), bs) : QRectF(place.box.topLeft(), bs);
            const int idx = tools::addTextBox(*doc, page, box, value, ts);
            const QImage after = doc->render(page, kScale, true);
            // on the label's line: the ink of the value sits where the ink of the label sits
            bool f1 = false, f2 = false;
            const double labelBase = inkBaseline(after, lrect.adjusted(0, -2, 0, size * 0.1), &f1);
            const double valueBase = inkBaseline(after, box.adjusted(0, 0, 0, size * 0.1), &f2);
            const double baseDiff = f1 && f2 ? valueBase - labelBase : 99;
            o[QStringLiteral("baselineDiff")] = baseDiff;
            if (std::abs(baseDiff) <= std::max(1.5, size * 0.12)) ++total.baselineOk;
            // only empty paper changed: what was there before is still there, untouched
            int coveredInk = 0;
            static const QRegularExpression fieldRun(QStringLiteral("^[_.\\x{2026}]+$"));
            for (const auto& w : layout::pageWords(*doc, page))
                if (w.rect.intersects(box.adjusted(1, 1, -1, -1)) && !fieldRun.match(w.text).hasMatch()) ++coveredInk;
            // over underscores, the line itself is ink: look at the paper above it
            const QRectF under = underscore ? QRectF(box.left() + 1, box.top() + 1, box.width() - 2, std::max(1.0, frect.top() + frect.height() * 0.45 - box.top()))
                                            : box.adjusted(1, 1, -1, -1);
            const int inkBefore = darkIn(before, under);
            o[QStringLiteral("wordsUnder")] = coveredInk;
            o[QStringLiteral("inkUnder")] = inkBefore;
            const bool clean = coveredInk == 0 && inkBefore <= 6 && idx >= 0;
            if (clean) ++total.clean;
            // a picture of the label and the value, for looking at
            const QRectF around = lrect.united(box).adjusted(-20, -12, 20, 12);
            after.copy(QRectF(around.topLeft() * kScale, around.size() * kScale).toRect())
                .save(out.filePath(QStringLiteral("crops/f%1-%2.png").arg(fileNo, 3, 10, QChar('0')).arg(done.size())));
            o[QStringLiteral("sizeOk")] = sizeOk;
            o[QStringLiteral("sideOk")] = sideOk;
            o[QStringLiteral("clean")] = clean;
            done << o;
        }
        // saved and opened again: the text is still there
        const QString saved = out.filePath(QStringLiteral("f%1.pdf").arg(fileNo, 3, 10, QChar('0')));
        QString err;
        if (doc->saveAs(saved, &err)) {
            auto re = PdfDocument::open(saved, {}, &st);
            for (QJsonObject& o : done) {
                bool there = false;
                if (re)
                    for (const auto& a : re->annotations(o.value(QStringLiteral("page")).toInt()))
                        if (a.contents == o.value(QStringLiteral("value")).toString()) there = true;
                o[QStringLiteral("savedOk")] = there;
                if (there) ++total.saved;
            }
        }
        for (const auto& o : done) results << o;
        printf("%3d %s: %d label(s)\n", fileNo, qPrintable(QFileInfo(fit.key()).fileName().left(40)), int(done.size()));
        fflush(stdout);
    }
    // pictures in conversions
    QJsonArray conv;
    int filesWithPictures = 0, pdfPictures = 0, docxPictures = 0, mdPictures = 0, lost = 0;
    if (!folder.isEmpty()) {
        QDirIterator it(folder, {QStringLiteral("*.pdf")}, QDir::Files, QDirIterator::Subdirectories);
        QStringList files;
        while (it.hasNext()) files << it.next();
        files.sort();
        int k = 0;
        for (const QString& file : files) {
            PdfDocument::OpenStatus st;
            auto doc = PdfDocument::open(file, {}, &st);
            if (!doc) continue;
            QList<int> pages;
            int pics = 0;
            for (int p = 0; p < std::min(4, doc->pageCount()); ++p) {
                pages << p;
                pics += countPageImages(*doc, p);
            }
            if (pics == 0) continue;
            ++filesWithPictures;
            const QString docx = out.filePath(QStringLiteral("conv%1.docx").arg(k));
            QString err;
            const bool ok = convert::pdfToDocx(*doc, docx, &err, pages);
            const int inDocx = ok ? countZipImages(docx) : -1;
            const QString mdDir = out.filePath(QStringLiteral("md%1").arg(k));
            QDir().mkpath(mdDir);
            const QString md = convert::pdfToMarkdown(*doc, pages, mdDir, mdDir);
            const int inMd = int(md.count(QStringLiteral("![")));
            pdfPictures += pics;
            docxPictures += std::max(0, inDocx);
            mdPictures += inMd;
            if (inDocx == 0 || inMd == 0) ++lost;
            QJsonObject c;
            c[QStringLiteral("file")] = file;
            c[QStringLiteral("pdfPictures")] = pics;
            c[QStringLiteral("docxPictures")] = inDocx;
            c[QStringLiteral("mdPictures")] = inMd;
            c[QStringLiteral("error")] = err;
            conv << c;
            QFile::remove(docx);
            QDir(mdDir).removeRecursively();
            ++k;
        }
    }
    QJsonObject summary;
    summary[QStringLiteral("tried")] = total.tried;
    summary[QStringLiteral("snapped")] = total.snapped;
    summary[QStringLiteral("sizeOk")] = total.sizeOk;
    summary[QStringLiteral("sideOk")] = total.sideOk;
    summary[QStringLiteral("baselineOk")] = total.baselineOk;
    summary[QStringLiteral("clean")] = total.clean;
    summary[QStringLiteral("saved")] = total.saved;
    summary[QStringLiteral("filesWithPictures")] = filesWithPictures;
    summary[QStringLiteral("pdfPictures")] = pdfPictures;
    summary[QStringLiteral("docxPictures")] = docxPictures;
    summary[QStringLiteral("mdPictures")] = mdPictures;
    summary[QStringLiteral("filesLosingAllPictures")] = lost;
    QJsonObject all;
    all[QStringLiteral("summary")] = summary;
    all[QStringLiteral("labels")] = results;
    all[QStringLiteral("conversions")] = conv;
    writeJson(out.filePath(QStringLiteral("results.json")), QJsonDocument(all));
    printf("%s\n", QJsonDocument(summary).toJson(QJsonDocument::Indented).constData());
    return 0;
}

// ---------------------------------------------------------------- para (what Edit text takes at a point)
int para(const QString& file, int page, double x, double y) {
    PdfDocument::OpenStatus st;
    auto doc = PdfDocument::open(file, {}, &st);
    if (!doc) return 1;
    const auto pa = textedit::paragraphAt(*doc, page, QPointF(x, y));
    printf("paragraph: %d line(s), rtl=%d alignRight=%d spacing=%.1f rect=%.0f,%.0f %.0fx%.0f\n", int(pa.lines.size()), int(pa.rtl),
           int(pa.alignRight), pa.lineSpacing, pa.viewRect.x(), pa.viewRect.y(), pa.viewRect.width(), pa.viewRect.height());
    for (const auto& l : pa.lines)
        printf("  line rtl=%d objs=%d font=%s size=%.1f rect=%.0f,%.0f %.0fx%.0f [%s]\n", int(l.rtl), int(l.objects.size()), qPrintable(l.fontFamily),
               l.fontSize, l.viewRect.x(), l.viewRect.y(), l.viewRect.width(), l.viewRect.height(), qPrintable(l.text));
    printf("text: [%s]\n", qPrintable(pa.text));
    return 0;
}

// ---------------------------------------------------------------- columns (reading order)
// Pages where the reading order is not simply top to bottom (columns read one after the other),
// with the first lines in the order they are read.
int columns(const QString& folder) {
    QDirIterator it(folder, {QStringLiteral("*.pdf")}, QDir::Files, QDirIterator::Subdirectories);
    QStringList files;
    while (it.hasNext()) files << it.next();
    files.sort();
    int pagesWith = 0;
    for (const QString& file : files) {
        PdfDocument::OpenStatus st;
        auto doc = PdfDocument::open(file, {}, &st);
        if (!doc) continue;
        for (int p = 0; p < std::min(4, doc->pageCount()); ++p) {
            const auto lines = layout::pageLines(*doc, p);
            // a jump back up the page = the next column starts
            int jumps = 0;
            for (int i = 1; i < lines.size(); ++i)
                if (lines[i].baseline < lines[i - 1].baseline - 3 * std::max(lines[i].size, 6.0)) ++jumps;
            if (jumps == 0) continue;
            ++pagesWith;
            printf("%s p%d: %d column jump(s), %d lines\n", qPrintable(QFileInfo(file).fileName()), p + 1, jumps, int(lines.size()));
            for (int i = 0; i < std::min<qsizetype>(lines.size(), 200); ++i)
                if (i == 0 || lines[i].baseline < lines[i - 1].baseline - 3 * std::max(lines[i].size, 6.0))
                    printf("    -> %.0f,%.0f  %s\n", lines[i].rect.x(), lines[i].rect.y(), qPrintable(lines[i].text.left(60)));
        }
    }
    printf("%d page(s) read in columns\n", pagesWith);
    return 0;
}

// ---------------------------------------------------------------- fields (Prepare form)
int fields(const QString& folder, const QString& outDir) {
    QDir().mkpath(outDir);
    QDirIterator it(folder, {QStringLiteral("*.pdf")}, QDir::Files, QDirIterator::Subdirectories);
    QStringList files;
    while (it.hasNext()) files << it.next();
    files.sort();
    QHash<QString, int> bySource;
    int total = 0, withFields = 0;
    QJsonArray all;
    for (const QString& file : files) {
        PdfDocument::OpenStatus st;
        auto doc = PdfDocument::open(file, {}, &st);
        if (!doc) continue;
        QList<int> pages;
        for (int p = 0; p < std::min(3, doc->pageCount()); ++p) pages << p;
        const auto found = formdetect::detect(*doc, pages);
        if (found.isEmpty()) continue;
        ++withFields;
        total += int(found.size());
        QHash<int, QImage> pics;
        for (const auto& g : found) {
            ++bySource[g.source];
            QJsonObject o{{"file", QFileInfo(file).fileName()}, {"page", g.page}, {"label", g.label}, {"source", g.source},
                          {"check", g.kind == formdetect::Guess::Kind::CheckBox},
                          {"rect", QJsonArray{g.rect.x(), g.rect.y(), g.rect.width(), g.rect.height()}}};
            all << o;
            if (!pics.contains(g.page)) pics[g.page] = doc->render(g.page, 1.5, false).convertToFormat(QImage::Format_RGB32);
            QPainter pt(&pics[g.page]);
            pt.scale(1.5, 1.5);
            const QColor c = g.source == QLatin1String("box") ? QColor(0, 120, 255) : g.source == QLatin1String("underscore") ? QColor(0, 170, 0)
                           : g.source == QLatin1String("line") ? QColor(200, 0, 200) : g.source == QLatin1String("check") ? QColor(255, 120, 0)
                                                                : QColor(220, 0, 0);
            pt.setPen(QPen(c, 1.2));
            QColor f = c;
            f.setAlpha(40);
            pt.setBrush(f);
            pt.drawRect(g.rect);
            QFont font = pt.font();
            font.setPointSizeF(5);
            pt.setFont(font);
            pt.drawText(g.rect.bottomLeft() + QPointF(0, 6), g.label.left(24));
        }
        for (auto p = pics.cbegin(); p != pics.cend(); ++p)
            p.value().save(QDir(outDir).filePath(QStringLiteral("%1-p%2.png").arg(QFileInfo(file).completeBaseName()).arg(p.key() + 1)));
        printf("%3d  %s\n", int(found.size()), qPrintable(QFileInfo(file).fileName()));
        fflush(stdout);
    }
    writeJson(QDir(outDir).filePath(QStringLiteral("fields.json")), QJsonDocument(all));
    printf("%d fields in %d of %d files:", total, withFields, int(files.size()));
    for (auto s = bySource.cbegin(); s != bySource.cend(); ++s) printf(" %s=%d", qPrintable(s.key()), s.value());
    printf("\n");
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
#endif
    QGuiApplication app(argc, argv);
    initPdfium();
    const QStringList a = app.arguments();
    if (argc >= 3 && QString::fromLocal8Bit(argv[1]) == QLatin1String("content")) return checkContent(QString::fromLocal8Bit(argv[2]), argc > 3);
    if (argc >= 3 && QString::fromLocal8Bit(argv[1]) == QLatin1String("paragraphs")) return checkParagraphs(QString::fromLocal8Bit(argv[2]));
    if (a.size() >= 4 && a[1] == QLatin1String("labels")) return findLabels(a[2], a[3]);
    if (a.size() >= 4 && a[1] == QLatin1String("fields")) return fields(a[2], a[3]);
    if (a.size() >= 3 && a[1] == QLatin1String("columns")) return columns(a[2]);
    if (a.size() >= 6 && a[1] == QLatin1String("para")) return para(a[2], a[3].toInt(), a[4].toDouble(), a[5].toDouble());
    if (a.size() >= 5 && a[1] == QLatin1String("fill")) return fill(a[2], a[3], a[4], a.size() >= 6 ? a[5] : QString());
    printf("usage: yeria-corpustest labels <folder> <labels.json> | fill <labels.json> <values.json> <outdir> [<folder>]\n");
    return 2;
}
