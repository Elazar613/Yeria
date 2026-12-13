#include "core/Stamper.h"

#include "core/PdfDocument.h"
#include "core/Pdfium.h"

#include <QBuffer>
#include <QSet>
#include <QPageSize>
#include <QPdfWriter>

#include <fpdf_edit.h>
#include <fpdf_ppo.h>

namespace yeria {

static constexpr int kRes = 720;  // painter resolution (10 units per point) for precise text metrics

QByteArray paintToPdf(const QVector<StampItem>& items) {
    if (items.isEmpty()) return {};
    QByteArray out;
    QBuffer buf(&out);
    buf.open(QIODevice::WriteOnly);
    QPdfWriter w(&buf);
    w.setResolution(kRes);
    w.setCreator(QStringLiteral("Yeria"));
    w.setPageMargins(QMarginsF(0, 0, 0, 0), QPageLayout::Point);
    auto pageSizeFor = [](const QRectF& r) {
        QSizeF s(std::max(1.0, r.width()), std::max(1.0, r.height()));
        return QPageSize(s, QPageSize::Point, QString(), QPageSize::ExactMatch);
    };
    w.setPageSize(pageSizeFor(items.first().viewRect));
    w.setPageMargins(QMarginsF(0, 0, 0, 0), QPageLayout::Point);
    QPainter p;
    if (!p.begin(&w)) return {};
    for (int i = 0; i < items.size(); ++i) {
        if (i > 0) {
            w.setPageSize(pageSizeFor(items[i].viewRect));
            w.setPageMargins(QMarginsF(0, 0, 0, 0), QPageLayout::Point);
            w.newPage();
        }
        p.save();
        p.scale(kRes / 72.0, kRes / 72.0);
        p.setRenderHint(QPainter::Antialiasing);
        p.setRenderHint(QPainter::TextAntialiasing);
        if (items[i].paint) items[i].paint(p, items[i].viewRect.size());
        p.restore();
    }
    p.end();
    return out;
}

bool applyStamps(PdfDocument& doc, const QVector<StampItem>& items, const QString& undoLabel) {
    if (items.isEmpty()) return false;
    QByteArray tmp = paintToPdf(items);
    if (tmp.isEmpty()) return false;
    doc.checkpoint(undoLabel);
    QSet<int> touched;
    {
        YERIA_PDFIUM_LOCK;
        FPDF_DOCUMENT src = FPDF_LoadMemDocument64(tmp.constData(), size_t(tmp.size()), nullptr);
        if (!src) return false;
        auto core = doc.core();
        for (int i = 0; i < items.size(); ++i) {
            const StampItem& it = items[i];
            FPDF_PAGE page = core->page(it.page);
            if (!page) continue;
            FPDF_XOBJECT xo = FPDF_NewXObjectFromPage(doc.handle(), src, i);
            if (!xo) continue;
            FPDF_PAGEOBJECT fo = FPDF_NewFormObjectFromXObject(xo);
            FPDF_CloseXObject(xo);
            if (!fo) continue;
            double m[6];
            core->geom(it.page).stampMatrix(it.viewRect, m);
            FPDFPageObj_Transform(fo, m[0], m[1], m[2], m[3], m[4], m[5]);
            if (it.background)
                FPDFPage_InsertObjectAtIndex(page, fo, 0);
            else
                FPDFPage_InsertObject(page, fo);
            touched.insert(it.page);
        }
        for (int pg : std::as_const(touched)) {
            FPDFPage_GenerateContent(core->page(pg));
            core->closePage(pg);
        }
        FPDF_CloseDocument(src);
    }
    for (int pg : std::as_const(touched)) doc.notifyPageChanged(pg);
    return !touched.isEmpty();
}

}  // namespace yeria
