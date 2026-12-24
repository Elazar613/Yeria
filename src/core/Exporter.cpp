#include "core/Exporter.h"

#include "core/PdfDocument.h"
#include "core/Pdfium.h"

#include <QDir>
#include <QFile>
#include <QImageWriter>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTextStream>

#include <fpdf_edit.h>

namespace yeria {

static QString safeName(QString s) {
    static const QRegularExpression bad(QStringLiteral("[\\\\/:*?\"<>|\\x00-\\x1f]"));
    s.replace(bad, QStringLiteral("_"));
    s = s.trimmed();
    if (s.isEmpty()) s = QStringLiteral("document");
    return s.left(120);
}

static QList<int> orAll(const QList<int>& pages, int n) {
    if (!pages.isEmpty()) return pages;
    QList<int> all;
    for (int i = 0; i < n; ++i) all << i;
    return all;
}

QStringList exportPagesAsImages(const PdfDocument& doc, const QList<int>& pagesIn, const QString& dir,
                                const QString& baseName, const QString& format, int dpi, int quality,
                                const ProgressFn& progress) {
    QStringList out;
    const QList<int> pages = orAll(pagesIn, doc.pageCount());
    const int digits = QString::number(doc.pageCount()).size();
    for (int i = 0; i < pages.size(); ++i) {
        if (progress && !progress(i, pages.size())) break;
        QImage img = doc.render(pages[i], dpi / 72.0, true);
        if (img.isNull()) continue;
        img.setDotsPerMeterX(int(dpi / 0.0254));
        img.setDotsPerMeterY(int(dpi / 0.0254));
        QString file = QDir(dir).filePath(QStringLiteral("%1-%2.%3").arg(safeName(baseName))
                                              .arg(pages[i] + 1, digits, 10, QChar('0')).arg(format));
        QImageWriter w(file, format.toLatin1());
        if (format == QLatin1String("jpg") || format == QLatin1String("jpeg") || format == QLatin1String("webp"))
            w.setQuality(quality);
        if (format == QLatin1String("jpg") || format == QLatin1String("jpeg") || format == QLatin1String("bmp"))
            img = img.convertToFormat(QImage::Format_RGB32);
        if (w.write(img)) out << file;
    }
    if (progress) progress(pages.size(), pages.size());
    return out;
}

bool exportText(const PdfDocument& doc, const QString& path, const QList<int>& pagesIn) {
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly)) return false;
    const QList<int> pages = orAll(pagesIn, doc.pageCount());
    QByteArray all;
    all.append("\xEF\xBB\xBF");  // BOM helps Notepad with Hebrew/Russian
    for (int i = 0; i < pages.size(); ++i) {
        if (i) all.append("\r\n\f\r\n");
        QString t = doc.readableText(pages[i]);
        t.replace(QStringLiteral("\r\n"), QStringLiteral("\n")).replace('\n', QStringLiteral("\r\n"));
        all.append(t.toUtf8());
    }
    f.write(all);
    return f.commit();
}

bool exportHtml(const PdfDocument& doc, const QString& path) {
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly)) return false;
    QString html;
    html += QStringLiteral("<!doctype html><html><head><meta charset=\"utf-8\"><title>%1</title>"
                           "<style>body{font-family:Arial,sans-serif;max-width:52em;margin:2em auto;padding:0 1em}"
                           "section{border-bottom:1px solid #ccc;padding:1em 0}p{white-space:pre-wrap;unicode-bidi:plaintext}"
                           "</style></head><body>\n").arg(doc.displayName().toHtmlEscaped());
    for (int i = 0; i < doc.pageCount(); ++i) {
        html += QStringLiteral("<section id=\"page-%1\"><h2>%1</h2>\n").arg(i + 1);
        for (const QString& para : doc.readableText(i).split(QRegularExpression(QStringLiteral("\\r?\\n\\s*\\r?\\n"))))
            if (!para.trimmed().isEmpty()) html += QStringLiteral("<p dir=\"auto\">%1</p>\n").arg(para.toHtmlEscaped());
        html += QStringLiteral("</section>\n");
    }
    html += QStringLiteral("</body></html>\n");
    f.write(html.toUtf8());
    return f.commit();
}

QStringList extractImages(const PdfDocument& doc, const QString& dir, const QString& baseName, const ProgressFn& progress) {
    QStringList out;
    YERIA_PDFIUM_LOCK;
    auto core = doc.core();
    const int n = doc.pageCount();
    int counter = 0;
    for (int pg = 0; pg < n; ++pg) {
        if (progress && !progress(pg, n)) break;
        FPDF_PAGE page = core->page(pg);
        if (!page) continue;
        const int cnt = FPDFPage_CountObjects(page);
        for (int i = 0; i < cnt; ++i) {
            FPDF_PAGEOBJECT o = FPDFPage_GetObject(page, i);
            if (!o || FPDFPageObj_GetType(o) != FPDF_PAGEOBJ_IMAGE) continue;
            FPDF_BITMAP bmp = FPDFImageObj_GetRenderedBitmap(core->doc, page, o);
            if (!bmp) bmp = FPDFImageObj_GetBitmap(o);
            if (!bmp) continue;
            int w = FPDFBitmap_GetWidth(bmp), h = FPDFBitmap_GetHeight(bmp), stride = FPDFBitmap_GetStride(bmp);
            int fmt = FPDFBitmap_GetFormat(bmp);
            QImage img;
            const uchar* src = static_cast<const uchar*>(FPDFBitmap_GetBuffer(bmp));
            if (fmt == FPDFBitmap_BGRA) img = QImage(src, w, h, stride, QImage::Format_ARGB32).copy();
            else if (fmt == FPDFBitmap_BGRx) img = QImage(src, w, h, stride, QImage::Format_RGB32).copy();
            else if (fmt == FPDFBitmap_Gray) img = QImage(src, w, h, stride, QImage::Format_Grayscale8).copy();
            else if (fmt == FPDFBitmap_BGR) img = QImage(src, w, h, stride, QImage::Format_BGR888).copy();
            FPDFBitmap_Destroy(bmp);
            if (img.isNull()) continue;
            QString file = QDir(dir).filePath(QStringLiteral("%1-p%2-%3.png").arg(safeName(baseName)).arg(pg + 1).arg(++counter));
            if (img.save(file)) out << file;
        }
        core->closePage(pg);
    }
    return out;
}

static bool writeSubset(const PdfDocument& doc, const QList<int>& pages, const QString& file) {
    auto sub = doc.extractPages(pages);
    if (!sub) return false;
    QString err;
    return sub->saveAs(file, &err);
}

QStringList splitEvery(const PdfDocument& doc, int n, const QString& dir, const QString& baseName) {
    QStringList out;
    if (n < 1) return out;
    const int total = doc.pageCount();
    int part = 0;
    for (int start = 0; start < total; start += n) {
        QList<int> pages;
        for (int i = start; i < std::min(total, start + n); ++i) pages << i;
        QString file = QDir(dir).filePath(QStringLiteral("%1-part%2.pdf").arg(safeName(baseName)).arg(++part, 3, 10, QChar('0')));
        if (writeSubset(doc, pages, file)) out << file;
    }
    return out;
}

QStringList splitBySize(const PdfDocument& doc, qint64 maxBytes, const QString& dir, const QString& baseName, int* oversized) {
    QStringList out;
    if (oversized) *oversized = 0;
    const int total = doc.pageCount();
    auto sizeOf = [&](const QList<int>& pages) -> qint64 {
        auto sub = doc.extractPages(pages);
        return sub ? sub->saveToBytes().size() : 0;
    };
    // what each page costs alone (an overestimate when pages share fonts and pictures)
    QVector<qint64> one(total);
    for (int p = 0; p < total; ++p) one[p] = sizeOf({p});
    int part = 0;
    int start = 0;
    while (start < total) {
        QList<int> pages{start};
        qint64 sum = one[start];
        int next = start + 1;
        while (next < total && sum + one[next] <= maxBytes) {
            sum += one[next];
            pages << next++;
        }
        // the shared parts make the real file smaller; take more pages while it still fits
        while (next < total) {
            QList<int> more = pages;
            more << next;
            if (sizeOf(more) > maxBytes) break;
            pages = more;
            ++next;
        }
        if (pages.size() == 1 && one[start] > maxBytes && oversized) ++*oversized;
        const QString file = QDir(dir).filePath(QStringLiteral("%1-part%2.pdf").arg(safeName(baseName)).arg(++part, 3, 10, QChar('0')));
        if (writeSubset(doc, pages, file)) out << file;
        start = next;
    }
    return out;
}

QStringList splitRanges(const PdfDocument& doc, const QList<QList<int>>& ranges, const QString& dir, const QString& baseName) {
    QStringList out;
    int part = 0;
    for (const auto& r : ranges) {
        QString file = QDir(dir).filePath(QStringLiteral("%1-part%2.pdf").arg(safeName(baseName)).arg(++part, 3, 10, QChar('0')));
        if (writeSubset(doc, r, file)) out << file;
    }
    return out;
}

QStringList splitByBookmarks(const PdfDocument& doc, const QString& dir, const QString& baseName) {
    QStringList out;
    const auto ol = doc.outline();
    QList<QPair<int, QString>> starts;
    for (const auto& n : ol)
        if (n.page >= 0) starts << qMakePair(n.page, n.title);
    std::sort(starts.begin(), starts.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    if (starts.isEmpty()) return out;
    if (starts.first().first > 0) starts.prepend(qMakePair(0, baseName));
    for (int i = 0; i < starts.size(); ++i) {
        int from = starts[i].first, to = (i + 1 < starts.size() ? starts[i + 1].first : doc.pageCount()) - 1;
        if (to < from) continue;
        QList<int> pages;
        for (int p = from; p <= to; ++p) pages << p;
        QString file = QDir(dir).filePath(QStringLiteral("%1-%2.pdf").arg(i + 1, 2, 10, QChar('0')).arg(safeName(starts[i].second)));
        if (writeSubset(doc, pages, file)) out << file;
    }
    return out;
}

}  // namespace yeria
