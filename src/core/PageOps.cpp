// Yeria - page structure operations.
#include "core/PdfDocument.h"
#include "core/Pdfium.h"

#include <QCoreApplication>

#include <fpdf_attachment.h>
#include <fpdf_edit.h>
#include <fpdf_flatten.h>
#include <fpdf_ppo.h>
#include <fpdf_save.h>
#include <fpdf_transformpage.h>

#include <algorithm>

namespace yeria {

static QString tr(const char* s) { return QCoreApplication::translate("yeria::PdfDocument", s); }

namespace {
struct Writer : FPDF_FILEWRITE {
    QByteArray* out;
};
int writeBlockCb(FPDF_FILEWRITE* self, const void* data, unsigned long size) {
    static_cast<Writer*>(self)->out->append(static_cast<const char*>(data), qsizetype(size));
    return 1;
}
}  // namespace

static QByteArray saveDoc(FPDF_DOCUMENT doc) {
    QByteArray out;
    Writer w;
    w.version = 1;
    w.WriteBlock = writeBlockCb;
    w.out = &out;
    if (!FPDF_SaveAsCopy(doc, &w, FPDF_NO_INCREMENTAL)) return {};
    return out;
}

static QList<int> validPages(QList<int> pages, int count) {
    std::sort(pages.begin(), pages.end());
    pages.erase(std::unique(pages.begin(), pages.end()), pages.end());
    pages.erase(std::remove_if(pages.begin(), pages.end(), [count](int p) { return p < 0 || p >= count; }), pages.end());
    return pages;
}

bool PdfDocument::rotatePages(const QList<int>& pagesIn, int quarterTurns) {
    QList<int> pages = validPages(pagesIn, pageCount());
    if (pages.isEmpty()) return false;
    checkpoint(tr("Rotate pages"));
    {
        YERIA_PDFIUM_LOCK;
        for (int i : pages) {
            FPDF_PAGE p = m_core->page(i);
            if (!p) continue;
            int r = (FPDFPage_GetRotation(p) + quarterTurns) % 4;
            if (r < 0) r += 4;
            FPDFPage_SetRotation(p, r);
        }
    }
    notifyStructureChanged();
    return true;
}

bool PdfDocument::deletePages(QList<int> pagesIn) {
    QList<int> pages = validPages(pagesIn, pageCount());
    if (pages.isEmpty() || pages.size() >= pageCount()) return false;  // a PDF needs at least one page
    checkpoint(tr("Delete pages"));
    {
        YERIA_PDFIUM_LOCK;
        m_core->closeAllPages();
        for (auto it = pages.crbegin(); it != pages.crend(); ++it) FPDFPage_Delete(m_core->doc, *it);
    }
    // the text that a document written in Yeria carries with it has the words of these pages too
    for (int i = int(attachments().size()) - 1; i >= 0; --i) {
        const QString name = attachments().at(i).name;
        if (!name.startsWith(QLatin1String("yeria-document")) && !name.startsWith(QLatin1String("yeria-picture-"))) continue;
        YERIA_PDFIUM_LOCK;
        FPDFDoc_DeleteAttachment(m_core->doc, i);
    }
    notifyStructureChanged();
    return true;
}

bool PdfDocument::insertBlankPage(int at, QSizeF size) {
    checkpoint(tr("Insert blank page"));
    {
        YERIA_PDFIUM_LOCK;
        m_core->closeAllPages();
        at = std::clamp(at, 0, pageCount());
        FPDF_PAGE p = FPDFPage_New(m_core->doc, at, size.width(), size.height());
        if (!p) return false;
        FPDFPage_GenerateContent(p);
        FPDF_ClosePage(p);
    }
    notifyStructureChanged();
    return true;
}

bool PdfDocument::importPages(const PdfDocument& src, const QList<int>& srcPages, int at) {
    QList<int> pages = srcPages;  // keep given order (allows duplication/reordering)
    pages.erase(std::remove_if(pages.begin(), pages.end(), [&](int p) { return p < 0 || p >= src.pageCount(); }), pages.end());
    if (pages.isEmpty()) return false;
    checkpoint(tr("Insert pages"));
    bool ok;
    {
        YERIA_PDFIUM_LOCK;
        m_core->closeAllPages();
        std::vector<int> idx(pages.begin(), pages.end());
        at = std::clamp(at, 0, pageCount());
        ok = FPDF_ImportPagesByIndex(m_core->doc, src.handle(), idx.data(), (unsigned long)idx.size(), at);
    }
    notifyStructureChanged();
    return ok;
}

bool PdfDocument::movePages(QList<int> pagesIn, int dest) {
    QList<int> pages = validPages(pagesIn, pageCount());
    if (pages.isEmpty()) return false;
    dest = std::clamp(dest, 0, pageCount() - int(pages.size()));
    checkpoint(tr("Move pages"));
    bool ok;
    {
        YERIA_PDFIUM_LOCK;
        m_core->closeAllPages();
        std::vector<int> idx(pages.begin(), pages.end());
        ok = FPDF_MovePages(m_core->doc, idx.data(), (unsigned long)idx.size(), dest);
    }
    notifyStructureChanged();
    return ok;
}

bool PdfDocument::setCropBox(const QList<int>& pagesIn, const QRectF& viewRect) {
    QList<int> pages = validPages(pagesIn, pageCount());
    if (pages.isEmpty() || viewRect.isEmpty()) return false;
    checkpoint(tr("Crop pages"));
    {
        YERIA_PDFIUM_LOCK;
        for (int i : pages) {
            FPDF_PAGE p = m_core->page(i);
            if (!p) continue;
            PageGeom g = m_core->geom(i);
            QRectF r = g.toPdf(viewRect.intersected(QRectF(QPointF(0, 0), g.viewSize())));
            if (r.isEmpty()) continue;
            FPDFPage_SetCropBox(p, float(r.left()), float(r.top()), float(r.right()), float(r.bottom()));
        }
    }
    notifyStructureChanged();
    return true;
}

bool PdfDocument::flattenPages(const QList<int>& pagesIn) {
    QList<int> pages = validPages(pagesIn, pageCount());
    if (pages.isEmpty()) return false;
    checkpoint(tr("Flatten"));
    {
        YERIA_PDFIUM_LOCK;
        if (m_core->form) FORM_ForceToKillFocus(m_core->form);
        for (int i : pages) {
            FPDF_PAGE p = m_core->page(i);
            if (p) FPDFPage_Flatten(p, FLAT_PRINT);
        }
        m_core->closeAllPages();
    }
    // reload so the form environment forgets the flattened fields
    reloadFromBytes(saveToBytes());
    setModified(true);
    return true;
}

bool PdfDocument::addAttachment(const QString& name, const QByteArray& data) {
    checkpoint(tr("Add attachment"));
    YERIA_PDFIUM_LOCK;
    FPDF_ATTACHMENT a = FPDFDoc_AddAttachment(m_core->doc, wide(name));
    if (!a) return false;
    bool ok = FPDFAttachment_SetFile(a, m_core->doc, data.constData(), (unsigned long)data.size());
    setModified(true);
    return ok;
}

bool PdfDocument::removeAttachment(int index) {
    checkpoint(tr("Remove attachment"));
    YERIA_PDFIUM_LOCK;
    bool ok = FPDFDoc_DeleteAttachment(m_core->doc, index);
    setModified(true);
    return ok;
}

bool PdfDocument::nUp(int cols, int rows, QSizeF sheet) {
    if (cols < 1 || rows < 1) return false;
    QByteArray bytes;
    {
        YERIA_PDFIUM_LOCK;
        FPDF_DOCUMENT nd = FPDF_ImportNPagesToOne(m_core->doc, float(sheet.width()), float(sheet.height()), size_t(cols), size_t(rows));
        if (!nd) return false;
        bytes = saveDoc(nd);
        FPDF_CloseDocument(nd);
    }
    if (bytes.isEmpty()) return false;
    checkpoint(tr("Pages per sheet"));
    bool ok = reloadFromBytes(bytes, {});
    setModified(true);
    return ok;
}

QList<int> PdfDocument::bookletOrder(int n, bool rightToLeft) {
    QList<int> order;
    if (n <= 0) return order;
    const int total = (n + 3) / 4 * 4;
    auto page = [&](int i) { return i < n ? i : -1; };
    for (int s = 0; s < total / 4; ++s) {
        // the outside of the sheet: the last page and the first page; the inside: the second and
        // the one before the last. Left and right are swapped for a book bound on the right.
        int frontL = page(total - 1 - 2 * s), frontR = page(2 * s);
        int backL = page(2 * s + 1), backR = page(total - 2 - 2 * s);
        if (rightToLeft) {
            std::swap(frontL, frontR);
            std::swap(backL, backR);
        }
        order << frontL << frontR << backL << backR;
    }
    return order;
}

std::unique_ptr<PdfDocument> PdfDocument::booklet(bool rightToLeft, QSizeF sheet) const {
    const int n = pageCount();
    if (n <= 0) return nullptr;
    const QList<int> order = bookletOrder(n, rightToLeft);
    const QSizeF blank = pageSize(0);
    QByteArray bytes;
    {
        YERIA_PDFIUM_LOCK;
        // the pages in sheet order, with the blank ones
        FPDF_DOCUMENT ordered = FPDF_CreateNewDocument();
        int at = 0;
        for (int p : order) {
            if (p >= 0) {
                int idx[1] = {p};
                FPDF_ImportPagesByIndex(ordered, m_core->doc, idx, 1, at);
            } else {
                FPDF_PAGE bp = FPDFPage_New(ordered, at, blank.width(), blank.height());
                if (bp) FPDF_ClosePage(bp);
            }
            ++at;
        }
        FPDF_DOCUMENT nd = FPDF_ImportNPagesToOne(ordered, float(sheet.width()), float(sheet.height()), 2, 1);
        FPDF_CloseDocument(ordered);
        if (!nd) return nullptr;
        bytes = saveDoc(nd);
        FPDF_CloseDocument(nd);
    }
    OpenStatus st;
    return fromData(bytes, {}, &st);
}

std::unique_ptr<PdfDocument> PdfDocument::extractPages(const QList<int>& pagesIn) const {
    QList<int> pages = pagesIn;
    pages.erase(std::remove_if(pages.begin(), pages.end(), [&](int p) { return p < 0 || p >= pageCount(); }), pages.end());
    if (pages.isEmpty()) return nullptr;
    YERIA_PDFIUM_LOCK;
    FPDF_DOCUMENT nd = FPDF_CreateNewDocument();
    std::vector<int> idx(pages.begin(), pages.end());
    if (!FPDF_ImportPagesByIndex(nd, m_core->doc, idx.data(), (unsigned long)idx.size(), 0)) {
        FPDF_CloseDocument(nd);
        return nullptr;
    }
    FPDF_CopyViewerPreferences(nd, m_core->doc);
    QByteArray bytes = saveDoc(nd);
    FPDF_CloseDocument(nd);
    OpenStatus st;
    return fromData(bytes, {}, &st);
}

}  // namespace yeria
