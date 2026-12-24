#include "core/PdfDocument.h"

#include "core/PageEdit.h"
#include "core/Proof.h"
#include "core/QpdfTools.h"
#include "core/Layout.h"

#include "core/Pdfium.h"
#include "core/Symbols.h"

#include <QCoreApplication>
#include <functional>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTimer>

#include <fpdf_annot.h>
#include <fpdf_attachment.h>
#include <fpdf_catalog.h>
#include <fpdf_doc.h>
#include <fpdf_edit.h>
#include <fpdf_fwlevent.h>
#include <fpdf_ppo.h>
#include <fpdf_save.h>
#include <fpdf_signature.h>

#include <algorithm>
#include <utility>
#include <cmath>
#include <cstring>

namespace yeria {

// ===================================================================== PageGeom
QSizeF PageGeom::viewSize() const {
    return (rot % 2) ? QSizeF(box.height(), box.width()) : box.size();
}

QPointF PageGeom::toView(QPointF p) const {
    const double x0 = box.left(), y0 = box.top(), x1 = box.right(), y1 = box.bottom();
    // NB: QRectF top()/bottom() here hold PDF y0 (min) / y1 (max)
    switch (rot & 3) {
    case 1: return {p.y() - y0, p.x() - x0};
    case 2: return {x1 - p.x(), p.y() - y0};
    case 3: return {y1 - p.y(), x1 - p.x()};
    default: return {p.x() - x0, y1 - p.y()};
    }
}

QPointF PageGeom::toPdf(QPointF v) const {
    const double x0 = box.left(), y0 = box.top(), x1 = box.right(), y1 = box.bottom();
    switch (rot & 3) {
    case 1: return {v.y() + x0, v.x() + y0};
    case 2: return {x1 - v.x(), v.y() + y0};
    case 3: return {x1 - v.y(), y1 - v.x()};
    default: return {v.x() + x0, y1 - v.y()};
    }
}

QRectF PageGeom::toView(const QRectF& r) const {
    QPointF a = toView(r.topLeft()), b = toView(r.bottomRight());
    return QRectF(a, b).normalized();
}

QRectF PageGeom::toPdf(const QRectF& r) const {
    QPointF a = toPdf(r.topLeft()), b = toPdf(r.bottomRight());
    return QRectF(a, b).normalized();
}

void PageGeom::stampMatrix(const QRectF& vr, double m[6]) const {
    QPointF p00 = toPdf(QPointF(vr.left(), vr.bottom()));
    QPointF p10 = toPdf(QPointF(vr.left() + 1, vr.bottom()));
    QPointF p01 = toPdf(QPointF(vr.left(), vr.bottom() - 1));
    m[0] = p10.x() - p00.x();
    m[1] = p10.y() - p00.y();
    m[2] = p01.x() - p00.x();
    m[3] = p01.y() - p00.y();
    m[4] = p00.x();
    m[5] = p00.y();
}

// ===================================================================== forms glue
struct FormInfo : FPDF_FORMFILLINFO {
    PdfCore* core = nullptr;
};

static PdfCore* coreOf(FPDF_FORMFILLINFO* p) { return static_cast<FormInfo*>(p)->core; }

static void ffiInvalidate(FPDF_FORMFILLINFO* pThis, FPDF_PAGE page, double, double, double, double) {
    PdfCore* c = coreOf(pThis);
    int idx = c->indexOfPage(page);
    if (idx >= 0 && c->onInvalidate) c->onInvalidate(idx);
}
static void ffiOutputSelectedRect(FPDF_FORMFILLINFO* pThis, FPDF_PAGE page, double l, double t, double r, double b) {
    ffiInvalidate(pThis, page, l, t, r, b);
}
static void ffiSetCursor(FPDF_FORMFILLINFO*, int) {}
static int ffiSetTimer(FPDF_FORMFILLINFO*, int, TimerCallback) { return 0; }
static void ffiKillTimer(FPDF_FORMFILLINFO*, int) {}
static FPDF_SYSTEMTIME ffiGetLocalTime(FPDF_FORMFILLINFO*) {
    FPDF_SYSTEMTIME st{};
    QDateTime now = QDateTime::currentDateTime();
    st.wYear = now.date().year();
    st.wMonth = now.date().month();
    st.wDay = now.date().day();
    st.wDayOfWeek = now.date().dayOfWeek() % 7;
    st.wHour = now.time().hour();
    st.wMinute = now.time().minute();
    st.wSecond = now.time().second();
    st.wMilliseconds = now.time().msec();
    return st;
}
static void ffiOnChange(FPDF_FORMFILLINFO* pThis) {
    PdfCore* c = coreOf(pThis);
    if (c->onFormChange) c->onFormChange();
}
static FPDF_PAGE ffiGetPage(FPDF_FORMFILLINFO* pThis, FPDF_DOCUMENT, int index) { return coreOf(pThis)->page(index); }
static FPDF_PAGE ffiGetCurrentPage(FPDF_FORMFILLINFO* pThis, FPDF_DOCUMENT) { return coreOf(pThis)->page(0); }
static int ffiGetRotation(FPDF_FORMFILLINFO*, FPDF_PAGE) { return 0; }
static void ffiExecuteNamedAction(FPDF_FORMFILLINFO*, FPDF_BYTESTRING) {}
static void ffiSetTextFieldFocus(FPDF_FORMFILLINFO*, FPDF_WIDESTRING, FPDF_DWORD, FPDF_BOOL) {}
static void ffiDoURIAction(FPDF_FORMFILLINFO*, FPDF_BYTESTRING) {}  // never open URLs from documents automatically
static void ffiDoGoToAction(FPDF_FORMFILLINFO*, int, int, float*, int) {}

// ===================================================================== PdfCore
PdfCore::~PdfCore() {
    YERIA_PDFIUM_LOCK;
    closeAllPages();
    if (form) {
        FORM_DoDocumentAAction(form, FPDFDOC_AACTION_WC);
        FPDFDOC_ExitFormFillEnvironment(form);
        form = nullptr;
    }
    if (doc) {
        FPDF_CloseDocument(doc);
        doc = nullptr;
    }
}

void PdfCore::setupForms() {
    YERIA_PDFIUM_LOCK;
    formInfo = std::make_unique<FormInfo>();
    FPDF_FORMFILLINFO* fi = formInfo.get();
    std::memset(static_cast<void*>(fi), 0, sizeof(FPDF_FORMFILLINFO));
    formInfo->core = this;
    fi->version = 1;
    fi->FFI_Invalidate = ffiInvalidate;
    fi->FFI_OutputSelectedRect = ffiOutputSelectedRect;
    fi->FFI_SetCursor = ffiSetCursor;
    fi->FFI_SetTimer = ffiSetTimer;
    fi->FFI_KillTimer = ffiKillTimer;
    fi->FFI_GetLocalTime = ffiGetLocalTime;
    fi->FFI_OnChange = ffiOnChange;
    fi->FFI_GetPage = ffiGetPage;
    fi->FFI_GetCurrentPage = ffiGetCurrentPage;
    fi->FFI_GetRotation = ffiGetRotation;
    fi->FFI_ExecuteNamedAction = ffiExecuteNamedAction;
    fi->FFI_SetTextFieldFocus = ffiSetTextFieldFocus;
    fi->FFI_DoURIAction = ffiDoURIAction;
    fi->FFI_DoGoToAction = ffiDoGoToAction;
    form = FPDFDOC_InitFormFillEnvironment(doc, fi);
    if (form) {
        FPDF_SetFormFieldHighlightColor(form, 0, 0xFFE4DD);
        FPDF_SetFormFieldHighlightAlpha(form, 90);
        FORM_DoDocumentOpenAction(form);
    }
}

FPDF_PAGE PdfCore::page(int index) {
    YERIA_PDFIUM_LOCK;
    auto it = pages.constFind(index);
    if (it != pages.constEnd()) return it.value();
    if (!doc || index < 0 || index >= FPDF_GetPageCount(doc)) return nullptr;
    FPDF_PAGE p = FPDF_LoadPage(doc, index);
    if (!p) return nullptr;
    pages.insert(index, p);
    if (form) {
        FORM_OnAfterLoadPage(p, form);
        FORM_DoPageAAction(p, form, FPDFPAGE_AACTION_OPEN);
    }
    return p;
}

FPDF_TEXTPAGE PdfCore::textPage(int index) {
    YERIA_PDFIUM_LOCK;
    auto it = textPages.constFind(index);
    if (it != textPages.constEnd()) return it.value();
    FPDF_PAGE p = page(index);
    if (!p) return nullptr;
    FPDF_TEXTPAGE tp = FPDFText_LoadPage(p);
    if (tp) textPages.insert(index, tp);
    return tp;
}

int PdfCore::indexOfPage(FPDF_PAGE p) const {
    for (auto it = pages.constBegin(); it != pages.constEnd(); ++it)
        if (it.value() == p) return it.key();
    return -1;
}

void PdfCore::closeText(int index) {
    YERIA_PDFIUM_LOCK;
    if (auto tp = textPages.take(index)) FPDFText_ClosePage(tp);
}

void PdfCore::closePage(int index) {
    YERIA_PDFIUM_LOCK;
    if (auto tp = textPages.take(index)) FPDFText_ClosePage(tp);
    if (auto p = pages.take(index)) {
        if (form) {
            FORM_DoPageAAction(p, form, FPDFPAGE_AACTION_CLOSE);
            FORM_OnBeforeClosePage(p, form);
        }
        FPDF_ClosePage(p);
    }
}

void PdfCore::closeAllPages() {
    YERIA_PDFIUM_LOCK;
    const auto keys = pages.keys();
    for (int k : keys) closePage(k);
    for (auto tp : std::as_const(textPages)) FPDFText_ClosePage(tp);
    textPages.clear();
}

PageGeom PdfCore::geom(int index) {
    YERIA_PDFIUM_LOCK;
    PageGeom g;
    FPDF_PAGE p = page(index);
    if (!p) {
        g.box = QRectF(0, 0, 612, 792);
        return g;
    }
    FS_RECTF r{};
    if (FPDF_GetPageBoundingBox(p, &r)) {
        // store as (x0, y0) .. (x1, y1) with y0 < y1
        double x0 = std::min(r.left, r.right), x1 = std::max(r.left, r.right);
        double y0 = std::min(r.bottom, r.top), y1 = std::max(r.bottom, r.top);
        g.box = QRectF(QPointF(x0, y0), QPointF(x1, y1));
    } else {
        g.box = QRectF(0, 0, FPDF_GetPageWidthF(p), FPDF_GetPageHeightF(p));
    }
    g.rot = FPDFPage_GetRotation(p) & 3;
    return g;
}

QImage PdfCore::render(int index, double scale, bool annots, bool forms, bool grayscale, const QRect& clip) {
    YERIA_PDFIUM_LOCK;
    FPDF_PAGE p = page(index);
    if (!p) return {};
    QSizeF vs = geom(index).viewSize();
    const int fullW = std::max(1, int(std::lround(vs.width() * scale)));
    const int fullH = std::max(1, int(std::lround(vs.height() * scale)));
    QRect area(0, 0, fullW, fullH);
    if (!clip.isEmpty()) area = clip.intersected(area);
    if (area.isEmpty()) return {};
    const int w = area.width(), h = area.height();
    if (qint64(w) * h > 400LL * 1000 * 1000 / 4) return {};  // refuse absurd allocations
    QImage img(w, h, QImage::Format_ARGB32_Premultiplied);
    if (img.isNull()) return {};
    img.fill(Qt::white);
    FPDF_BITMAP bmp = FPDFBitmap_CreateEx(w, h, FPDFBitmap_BGRA, img.bits(), int(img.bytesPerLine()));
    if (!bmp) return {};
    int flags = FPDF_LCD_TEXT;
    if (annots) flags |= FPDF_ANNOT;
    if (grayscale) flags |= FPDF_GRAYSCALE;
    // the page is laid out at its full size and shifted so only `area` lands in the bitmap
    FPDF_RenderPageBitmap(bmp, p, -area.x(), -area.y(), fullW, fullH, 0, flags);
    if (forms && form) FPDF_FFLDraw(form, bmp, p, -area.x(), -area.y(), fullW, fullH, 0, flags);
    FPDFBitmap_Destroy(bmp);
    return img;
}

// ===================================================================== PdfDocument
PdfDocument::OpenStatus PdfDocument::statusFromError(unsigned long err) {
    switch (err) {
    case FPDF_ERR_FILE: return OpenStatus::FileError;
    case FPDF_ERR_FORMAT: return OpenStatus::FormatError;
    case FPDF_ERR_PASSWORD: return OpenStatus::PasswordRequired;
    case FPDF_ERR_SECURITY: return OpenStatus::SecurityError;
    default: return OpenStatus::Unknown;
    }
}

bool PdfDocument::load(const QByteArray& data, const QByteArray& password, OpenStatus* status) {
    m_fresh.clear();
    YERIA_PDFIUM_LOCK;
    auto core = std::make_shared<PdfCore>();
    core->data = data;
    core->doc = FPDF_LoadMemDocument64(core->data.constData(), size_t(core->data.size()),
                                       password.isEmpty() ? nullptr : password.constData());
    if (!core->doc) {
        if (status) *status = statusFromError(FPDF_GetLastError());
        return false;
    }
    core->setupForms();
    PdfCore* raw = core.get();
    core->onInvalidate = [this, raw](int page) {
        QMetaObject::invokeMethod(this, [this, raw, page] {
            if (m_core.get() == raw) emit formInvalidated(page);
        }, Qt::QueuedConnection);
    };
    core->onFormChange = [this, raw] {
        QMetaObject::invokeMethod(this, [this, raw] {
            if (m_core.get() == raw) setModified(true);
        }, Qt::QueuedConnection);
    };
    m_core = core;
    m_password = password;
    m_turnBrackets.clear();
    if (status) *status = OpenStatus::Ok;
    return true;
}

std::unique_ptr<PdfDocument> PdfDocument::open(const QString& path, const QByteArray& password, OpenStatus* status) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (status) *status = OpenStatus::FileError;
        return nullptr;
    }
    QByteArray data = f.readAll();
    auto d = fromData(data, password, status);
    if (d) d->m_path = QFileInfo(path).absoluteFilePath();
    return d;
}

std::unique_ptr<PdfDocument> PdfDocument::fromData(const QByteArray& data, const QByteArray& password, OpenStatus* status) {
    initPdfium();
    std::unique_ptr<PdfDocument> d(new PdfDocument);
    if (!d->load(data, password, status)) return nullptr;
    return d;
}

std::unique_ptr<PdfDocument> PdfDocument::createEmpty() {
    initPdfium();
    YERIA_PDFIUM_LOCK;
    std::unique_ptr<PdfDocument> d(new PdfDocument);
    d->m_core = std::make_shared<PdfCore>();
    d->m_core->doc = FPDF_CreateNewDocument();
    return d;
}

static bool hasRtl(const QString& s) {
    return std::any_of(s.cbegin(), s.cend(), [](QChar c) { return c.direction() == QChar::DirR || c.direction() == QChar::DirAL; });
}

PdfDocument::PdfDocument() = default;

PdfDocument::~PdfDocument() {
    YERIA_PDFIUM_LOCK;
    if (m_core) {
        m_core->onInvalidate = nullptr;
        m_core->onFormChange = nullptr;
    }
    m_core.reset();
}

void PdfDocument::setFilePath(const QString& p) { m_path = p; }

QString PdfDocument::displayName() const {
    if (m_path.isEmpty()) {
        if (!m_suggestedName.isEmpty()) return m_suggestedName;
        QString t = metadata("Title");
        return t.isEmpty() ? QCoreApplication::translate("PdfDocument", "Untitled") : t;
    }
    return QFileInfo(m_path).fileName();
}

int PdfDocument::pageCount() const {
    YERIA_PDFIUM_LOCK;
    return m_core && m_core->doc ? FPDF_GetPageCount(m_core->doc) : 0;
}

PageGeom PdfDocument::pageGeom(int page) const { return m_core->geom(page); }

QSizeF PdfDocument::pageSizeQuick(int page) const {
    YERIA_PDFIUM_LOCK;
    auto it = m_core->pages.constFind(page);
    if (it != m_core->pages.constEnd()) return m_core->geom(page).viewSize();
    FS_SIZEF sz{};
    if (FPDF_GetPageSizeByIndexF(m_core->doc, page, &sz)) return QSizeF(sz.width, sz.height);
    return m_core->geom(page).viewSize();
}

int PdfDocument::pageRotation(int page) const { return pageGeom(page).rot; }

QString PdfDocument::pageLabel(int page) const {
    YERIA_PDFIUM_LOCK;
    return readWideString([&](unsigned short* b, unsigned long n) { return FPDF_GetPageLabel(m_core->doc, page, b, n); });
}

QString PdfDocument::metadata(const QString& key) const {
    YERIA_PDFIUM_LOCK;
    QByteArray k = key.toLatin1();
    return readWideString([&](unsigned short* b, unsigned long n) { return FPDF_GetMetaText(m_core->doc, k.constData(), b, n); });
}

int PdfDocument::fileVersion() const {
    YERIA_PDFIUM_LOCK;
    int v = 0;
    FPDF_GetFileVersion(m_core->doc, &v);
    return v;
}

bool PdfDocument::isEncrypted() const { return securityRevision() > 0; }

unsigned long PdfDocument::permissions() const {
    YERIA_PDFIUM_LOCK;
    return FPDF_GetDocPermissions(m_core->doc);
}

int PdfDocument::securityRevision() const {
    YERIA_PDFIUM_LOCK;
    return FPDF_GetSecurityHandlerRevision(m_core->doc);
}

bool PdfDocument::isTagged() const {
    YERIA_PDFIUM_LOCK;
    return FPDFCatalog_IsTagged(m_core->doc);
}

bool PdfDocument::hasForm() const { return formType() != FORMTYPE_NONE; }

int PdfDocument::formType() const {
    YERIA_PDFIUM_LOCK;
    return FPDF_GetFormType(m_core->doc);
}

static void readOutline(FPDF_DOCUMENT doc, FPDF_BOOKMARK parent, QVector<OutlineNode>& out, int depth, int& budget) {
    if (depth > 64) return;
    FPDF_BOOKMARK bm = FPDFBookmark_GetFirstChild(doc, parent);
    while (bm && budget-- > 0) {
        OutlineNode n;
        n.title = readWideString([&](unsigned short* b, unsigned long len) { return FPDFBookmark_GetTitle(bm, b, len); });
        FPDF_DEST dest = FPDFBookmark_GetDest(doc, bm);
        if (!dest) {
            FPDF_ACTION act = FPDFBookmark_GetAction(bm);
            if (act && FPDFAction_GetType(act) == PDFACTION_GOTO) dest = FPDFAction_GetDest(doc, act);
        }
        if (dest) {
            n.page = FPDFDest_GetDestPageIndex(doc, dest);
            FPDF_BOOL hasX = false, hasY = false, hasZoom = false;
            FS_FLOAT x = 0, y = 0, zoom = 0;
            if (FPDFDest_GetLocationInPage(dest, &hasX, &hasY, &hasZoom, &x, &y, &zoom) && hasY) n.top = y;
        }
        readOutline(doc, bm, n.children, depth + 1, budget);
        out.push_back(std::move(n));
        bm = FPDFBookmark_GetNextSibling(doc, bm);
    }
}

QVector<OutlineNode> PdfDocument::outline() const {
    YERIA_PDFIUM_LOCK;
    QVector<OutlineNode> out;
    int budget = 100000;  // protects against cyclic outlines
    readOutline(m_core->doc, nullptr, out, 0, budget);
    return out;
}

QVector<LinkInfo> PdfDocument::links(int pageIndex) const {
    YERIA_PDFIUM_LOCK;
    QVector<LinkInfo> out;
    FPDF_PAGE p = m_core->page(pageIndex);
    if (!p) return out;
    PageGeom g = m_core->geom(pageIndex);
    int pos = 0;
    FPDF_LINK link = nullptr;
    while (FPDFLink_Enumerate(p, &pos, &link)) {
        LinkInfo li;
        FS_RECTF r{};
        if (!FPDFLink_GetAnnotRect(link, &r)) continue;
        li.rect = g.toView(QRectF(QPointF(r.left, r.bottom), QPointF(r.right, r.top)).normalized());
        FPDF_DEST dest = FPDFLink_GetDest(m_core->doc, link);
        FPDF_ACTION act = FPDFLink_GetAction(link);
        if (!dest && act && FPDFAction_GetType(act) == PDFACTION_GOTO) dest = FPDFAction_GetDest(m_core->doc, act);
        if (dest) li.destPage = FPDFDest_GetDestPageIndex(m_core->doc, dest);
        if (act && FPDFAction_GetType(act) == PDFACTION_URI) {
            unsigned long n = FPDFAction_GetURIPath(m_core->doc, act, nullptr, 0);
            if (n > 0) {
                QByteArray b(int(n), 0);
                FPDFAction_GetURIPath(m_core->doc, act, b.data(), n);
                li.uri = QString::fromUtf8(b.constData());
            }
        }
        out.push_back(li);
    }
    return out;
}

QVector<AttachmentInfo> PdfDocument::attachments() const {
    YERIA_PDFIUM_LOCK;
    QVector<AttachmentInfo> out;
    int n = FPDFDoc_GetAttachmentCount(m_core->doc);
    for (int i = 0; i < n; ++i) {
        FPDF_ATTACHMENT a = FPDFDoc_GetAttachment(m_core->doc, i);
        if (!a) continue;
        AttachmentInfo ai;
        ai.index = i;
        ai.name = readWideString([&](unsigned short* b, unsigned long len) { return FPDFAttachment_GetName(a, b, len); });
        unsigned long outLen = 0;
        if (FPDFAttachment_GetFile(a, nullptr, 0, &outLen)) ai.size = qint64(outLen);
        out.push_back(ai);
    }
    return out;
}

QByteArray PdfDocument::attachmentData(int index) const {
    YERIA_PDFIUM_LOCK;
    FPDF_ATTACHMENT a = FPDFDoc_GetAttachment(m_core->doc, index);
    if (!a) return {};
    unsigned long len = 0;
    if (!FPDFAttachment_GetFile(a, nullptr, 0, &len)) return {};
    QByteArray b(int(len), 0);
    FPDFAttachment_GetFile(a, b.data(), len, &len);
    return b;
}

int PdfDocument::signatureCount() const {
    YERIA_PDFIUM_LOCK;
    return FPDF_GetSignatureCount(m_core->doc);
}

QImage PdfDocument::render(int page, double scale, bool annots) const { return m_core->render(page, scale, annots, annots); }

// ===================================================================== text
QString PdfDocument::pageText(int page) const {
    YERIA_PDFIUM_LOCK;
    FPDF_TEXTPAGE tp = m_core->textPage(page);
    if (!tp) return {};
    int n = FPDFText_CountChars(tp);
    return textRange(page, 0, n);
}

int PdfDocument::charCount(int page) const {
    YERIA_PDFIUM_LOCK;
    FPDF_TEXTPAGE tp = m_core->textPage(page);
    return tp ? FPDFText_CountChars(tp) : 0;
}

int PdfDocument::charIndexAt(int page, QPointF viewPos, double tol) const {
    YERIA_PDFIUM_LOCK;
    FPDF_TEXTPAGE tp = m_core->textPage(page);
    if (!tp) return -1;
    QPointF p = m_core->geom(page).toPdf(viewPos);
    return FPDFText_GetCharIndexAtPos(tp, p.x(), p.y(), tol, tol);
}

QVector<QRectF> PdfDocument::textRects(int page, int start, int count) const {
    YERIA_PDFIUM_LOCK;
    QVector<QRectF> out;
    FPDF_TEXTPAGE tp = m_core->textPage(page);
    if (!tp || count <= 0) return out;
    PageGeom g = m_core->geom(page);
    int n = FPDFText_CountRects(tp, start, count);
    for (int i = 0; i < n; ++i) {
        double l, t, r, b;
        if (FPDFText_GetRect(tp, i, &l, &t, &r, &b))
            out.push_back(g.toView(QRectF(QPointF(l, b), QPointF(r, t)).normalized()));
    }
    return out;
}

QString PdfDocument::textInRects(int page, const QVector<QRectF>& rects, const QRectF& within) const {
    YERIA_PDFIUM_LOCK;
    FPDF_TEXTPAGE tp = m_core->textPage(page);
    if (!tp) return {};
    const PageGeom g = m_core->geom(page);
    struct Letter {
        QRectF r;
        QChar c;
    };
    QVector<Letter> in;
    const QRectF box = g.toPdf(within).normalized();
    const int n = FPDFText_CountChars(tp);
    for (int i = 0; i < n; ++i) {
        double l, r, b, t;
        if (!FPDFText_GetCharBox(tp, i, &l, &r, &b, &t) || r <= l) continue;
        const QPointF c((l + r) / 2, (b + t) / 2);
        if (!box.contains(c)) continue;
        const QRectF v = g.toView(QRectF(QPointF(l, b), QPointF(r, t)).normalized()).normalized();
        const unsigned int u = FPDFText_GetUnicode(tp, i);
        if (u <= ' ' || u > 0xffff) continue;
        for (const QRectF& m : rects)
            if (m.adjusted(-0.2, -1, 0.2, 1).contains(v.center())) {
                in << Letter{v, QChar(ushort(u))};
                break;
            }
    }
    QString s;
    for (const Letter& x : std::as_const(in)) s += x.c;
    if (!hasRtl(s)) return s;
    // Hebrew letters from the right to the left (signs that stand over a letter keep their place after it)
    std::stable_sort(in.begin(), in.end(), [](const Letter& a, const Letter& b) { return a.r.right() > b.r.right() + 0.01; });
    s.clear();
    for (const Letter& x : std::as_const(in)) s += x.c;
    return s;
}

QString PdfDocument::textRange(int page, int start, int count) const {
    YERIA_PDFIUM_LOCK;
    FPDF_TEXTPAGE tp = m_core->textPage(page);
    if (!tp || count <= 0) return {};
    QVector<unsigned short> buf(count + 1, 0);
    int got = FPDFText_GetText(tp, start, count, buf.data());
    if (got <= 0) return {};
    // signs that the file keeps as other letters ("X" drawn as an ohm sign)
    if (got == count + 1) {
        SymbolReader symbols(m_core->page(page), [g = m_core->geom(page)](const QRectF& r) { return g.toView(r).normalized(); });
        for (int i = 0; i < count; ++i)
            if (buf[i] > ' ' && FPDFText_GetUnicode(tp, start + i) == buf[i]) buf[i] = ushort(symbols.read(tp, start + i, buf[i]));
    }
    return fromUtf16Buffer(buf);
}


// lines one under the other; pieces of one row beside each other
static QString joinLines(const QVector<layout::Line>& lines) {
    QString out;
    for (int i = 0; i < lines.size(); ++i) {
        if (i > 0) out += std::abs(lines[i].baseline - lines[i - 1].baseline) < 0.3 * lines[i].size ? QStringLiteral("   ") : QStringLiteral("\n");
        out += lines[i].text;
    }
    return out;
}

PdfDocument::Book PdfDocument::book(bool usual) const {
    YERIA_PDFIUM_LOCK;
    Book b;
    b.rtl = usual;
    const QString layout = qpdftools::pageLayout(m_core->data, m_password);
    b.twoPages = layout.startsWith(QLatin1String("Two"));
    b.cover = b.twoPages && layout.endsWith(QLatin1String("Right"));
    char way[16] = {};
    if (FPDF_VIEWERREF_GetName(m_core->doc, "Direction", way, sizeof way) > 0 && qstrcmp(way, "R2L") == 0) {
        b.rtl = true;
        return b;
    }
    // (programs write "L2R" into Hebrew documents too: the words decide)
    int rtl = 0, ltr = 0;
    for (int p = 0; p < std::min(8, pageCount()) && rtl + ltr < 600; ++p)
        for (QChar c : pageText(p)) {
            const auto d = c.direction();
            if (d == QChar::DirR || d == QChar::DirAL) ++rtl;
            else if (d == QChar::DirL) ++ltr;
        }
    if (rtl + ltr >= 40) b.rtl = rtl * 2 > ltr;  // (a Hebrew book has English words in it)
    return b;
}

QString PdfDocument::readableText(int page) const {
    const QString raw = pageText(page);
    if (!hasRtl(raw)) return raw;
    const QString read = joinLines(layout::pageLines(*const_cast<PdfDocument*>(this), page));
    return read.trimmed().isEmpty() ? raw : read;
}

QString PdfDocument::readableRange(int page, int start, int count) const {
    const QString raw = textRange(page, start, count);
    if (!hasRtl(raw) || raw.simplified().size() < 2) return raw;
    const QVector<QRectF> marked = textRects(page, start, count);
    QVector<layout::Line> lines;
    int letters = 0;
    for (layout::Line l : layout::pageLines(*const_cast<PdfDocument*>(this), page)) {
        QStringList words;
        for (const layout::WordBox& w : std::as_const(l.words)) {
            double covered = 0;
            for (const QRectF& m : marked) {
                const QRectF x = m & w.rect;
                if (!x.isEmpty() && x.height() > 0.4 * std::min(m.height(), w.rect.height())) covered += x.width();
            }
            if (covered > 0.5 * w.rect.width()) words << w.text;
        }
        if (words.isEmpty()) continue;
        l.text = words.join(' ');
        letters += int(l.text.size());
        lines << l;
    }
    // a part of a word, or text that is not in lines: as it is
    const int all = int(raw.simplified().size());
    return std::abs(letters - all) > std::max(2, all / 5) ? raw : joinLines(lines);
}

// A text for comparing: the letters as they look alike (one kind of quotes and hyphens, plain letters
// for mathematical ones, a single space)
static QString alike(const QString& s, bool matchCase) {
    QString o;
    for (QChar c : s.normalized(QString::NormalizationForm_KC)) {
        const ushort u = c.unicode();
        if (u == 0x05F3 || u == 0x2018 || u == 0x2019 || u == 0x00B4 || u == 0x2032 || u == '`') c = '\'';
        else if (u == 0x05F4 || u == 0x201C || u == 0x201D || u == 0x201E || u == 0x2033) c = '"';
        else if ((u >= 0x2010 && u <= 0x2015) || u == 0x05BE || u == 0x00AD || u == 0x2212) c = '-';
        else if ((u >= 0x200B && u <= 0x200F) || (u >= 0x202A && u <= 0x202E) || (u >= 0x2066 && u <= 0x2069) || u == 0xFEFF) continue;
        else if (u == 0x2206) c = QChar(0x0394);  // Greek letters that are also signs
        else if (u == 0x2211) c = QChar(0x03A3);
        else if (u == 0x220F) c = QChar(0x03A0);
        else if (u == 0x2219 || u == 0x22C5) c = QChar(0x00B7);
        if (c.isSpace()) {
            if (!o.isEmpty() && !o.endsWith(' ')) o += ' ';
        } else o += matchCase || c.script() == QChar::Script_Greek ? c : c.toCaseFolded();  // (an ohm sign is not an omega)
    }
    return o;
}

QVector<SearchHit> PdfDocument::search(const QString& query, bool matchCase, bool wholeWord, int onlyPage) const {
    YERIA_PDFIUM_LOCK;
    QVector<SearchHit> hits;
    if (query.isEmpty()) return hits;
    unsigned long flags = (matchCase ? FPDF_MATCHCASE : 0) | (wholeWord ? FPDF_MATCHWHOLEWORD : 0);
    // Hebrew words are also looked for as old Hebrew fonts keep them: in the Windows or the Mac
    // places of the letters, and in the order they are drawn (right to left: reversed)
    QStringList forms{query};
    {
        static const ushort mac[27] = {0x2021, 0x00B7, 0x201A, 0x201E, 0x2030, 0x00C2, 0x00CA, 0x00C1, 0x00CB, 0x00C8, 0x00CD, 0x00CE, 0x00CF, 0x00CC,
                                       0x00D3, 0x00D4, 0xF8FF, 0x00D2, 0x00DA, 0x00DB, 0x00D9, 0x0131, 0x02C6, 0x02DC, 0x00AF, 0x02D8, 0x02D9};
        bool allHebrew = true;
        for (QChar c : query) allHebrew = allHebrew && ((c.unicode() >= 0x05D0 && c.unicode() <= 0x05EA) || c == ' ');
        if (allHebrew && query.size() >= 2) {
            QString win, macForm;
            for (int i = int(query.size()) - 1; i >= 0; --i) {
                const ushort u = query[i].unicode();
                win += u == ' ' ? QChar(' ') : QChar(ushort(0xE0 + (u - 0x05D0)));
                macForm += u == ' ' ? QChar(' ') : QChar(mac[u - 0x05D0]);
            }
            forms << win << macForm;
        }
    }
    // what has more than letters is also looked for in the lines as they are read (below); its runs of
    // letters and of digits say quickly which pages may have it
    QString wanted = alike(query, matchCase);
    QStringList parts;
    auto isSign = [](QChar c) { return c.script() == QChar::Script_Greek || (c.unicode() >= 0xA1 && !c.isLetterOrNumber() && !c.isSpace()) || (c.unicode() >= 0x2100 && c.unicode() < 0x2E00); };
    if (std::any_of(wanted.cbegin(), wanted.cend(), [&](QChar c) { return !c.isLetter() || isSign(c); })) {
        static const QRegularExpression run(QStringLiteral("\\p{L}+|\\p{N}|[\\x{A1}-\\x{BF}\\x{D7}\\x{F7}\\x{2100}-\\x{2DFF}]"));
        for (auto it = run.globalMatch(wanted); it.hasNext();) parts << it.next().captured();
        wanted.remove(' ');
        if (wanted.isEmpty()) parts.clear();
    }
    // "4.7 kΩ" that stands in a Hebrew line is read from its right side: "kΩ 4.7"
    QString turned;
    static const QRegularExpression quantity(QStringLiteral("^\\s*([\\d.,]*\\d)\\s+([A-Za-z\u00B5\u03BC\u2126\u03A9\u00B0/]{1,8})\\s*$"));
    if (const auto m = quantity.match(query); m.hasMatch()) turned = alike(m.captured(2) + m.captured(1), matchCase).remove(' ');
    int first = onlyPage >= 0 ? onlyPage : 0;
    int last = onlyPage >= 0 ? onlyPage : pageCount() - 1;
    for (int p = first; p <= last; ++p) {
        FPDF_TEXTPAGE tp = m_core->textPage(p);
        if (!tp) continue;
        // words that cannot be seen (another page kept clipped away in this one) are not found
        const auto hidden = layout::hiddenLetters(*const_cast<PdfDocument*>(this), p);
        for (const QString& form : forms) {
            FPDF_SCHHANDLE sh = FPDFText_FindStart(tp, wide(form), flags, 0);
            while (sh && FPDFText_FindNext(sh)) {
                SearchHit h;
                h.page = p;
                h.charIndex = FPDFText_GetSchResultIndex(sh);
                h.charCount = FPDFText_GetSchCount(sh);
                if (hidden(h.charIndex)) continue;
                h.rects = textRects(p, h.charIndex, h.charCount);
                hits.push_back(std::move(h));
                if (hits.size() > 100000) break;
            }
            if (sh) FPDFText_FindClose(sh);
        }
        // the same words as they are read: "A=0", "(4 נק')" and "R1" can be kept in the file in another order,
        // with other quotes or hyphens, or in mathematical letters
        if (const QString raw = parts.isEmpty() ? QString() : textRange(p, 0, FPDFText_CountChars(tp));
            !raw.isEmpty() && (hits.isEmpty() || hits.back().page != p || hasRtl(raw))) {
            const QString page = alike(raw, matchCase);
            const bool may = std::all_of(parts.cbegin(), parts.cend(), [&](const QString& x) { return page.contains(x); });
            for (const layout::Line& l : may ? layout::pageLines(*const_cast<PdfDocument*>(this), p) : QVector<layout::Line>()) {
                QString line;  // without spaces: where they are differs between files
                QVector<int> wordAt;
                for (int w = 0; w < l.words.size(); ++w) {
                    QString t = alike(l.words[w].text, matchCase);
                    t.remove(' ');
                    line += t;
                    for (int k = 0; k < t.size(); ++k) wordAt << w;
                }
                for (const QString& way : l.rtl && !turned.isEmpty() ? QStringList{wanted, turned} : QStringList{wanted}) {
                    for (qsizetype at = line.indexOf(way); at >= 0; at = line.indexOf(way, at + 1)) {
                        const qsizetype end = at + way.size() - 1;
                        const int from = wordAt[int(at)], to = wordAt[int(end)];
                        const bool startsWord = at == 0 || wordAt[int(at) - 1] != from || !line[at - 1].isLetterOrNumber() || !way[0].isLetterOrNumber();
                        const bool endsWord = end + 1 == line.size() || wordAt[int(end) + 1] != to || !line[end + 1].isLetterOrNumber() || !way.back().isLetterOrNumber();
                        if ((wholeWord || from != to) && !(startsWord && endsWord)) continue;
                        if ((from != to) && !query.contains(' ') && std::all_of(query.cbegin(), query.cend(), [&](QChar c) { return c.isLetter() && !isSign(c); })) continue;
                        SearchHit h;
                        h.page = p;
                        h.charIndex = -1;
                        h.line = l.text;
                        for (int w = from; w <= to; ++w) h.rects << l.words[w].rect;
                        const QRectF box = h.rects.first();
                        const bool known = std::any_of(hits.cbegin(), hits.cend(), [&](const SearchHit& o) {
                            return o.page == p && std::any_of(o.rects.cbegin(), o.rects.cend(), [&](const QRectF& x) { return x.adjusted(0.5, 0.5, -0.5, -0.5).intersects(box); });
                        });
                        if (!known) hits.push_back(std::move(h));
                    }
                }
            }
        }
        // the words of text boxes, notes and comments are found too (they are not page text)
        for (const AnnotInfo& a : annotations(p)) {
            if (a.contents.isEmpty() || a.subtype == FPDF_ANNOT_WIDGET || a.subtype == FPDF_ANNOT_LINK) continue;
            if (a.layer.contains(QStringLiteral("\"kind\":\"image\""))) continue;  // a picture's description
            if (a.contents.contains(query, matchCase ? Qt::CaseSensitive : Qt::CaseInsensitive)) {
                SearchHit h;
                h.page = p;
                h.charIndex = -1;  // not in the page text
                h.rects = {a.rect};
                hits.push_back(std::move(h));
            }
        }
        // keep memory low on big documents: release text pages that are not displayed
        if (onlyPage < 0 && m_core->textPages.size() > 32) m_core->closePage(p);
    }
    return hits;
}

// ===================================================================== forms
bool PdfDocument::formMouseDown(int page, QPointF v, int mods) {
    // a click into another field: its typing is an undo step of its own; a click on a check box,
    // a choice or a list changes it straight away
    m_formTyping = false;
    const int type = formFieldTypeAt(page, v);
    if (type == FPDF_FORMFIELD_CHECKBOX || type == FPDF_FORMFIELD_RADIOBUTTON || type == FPDF_FORMFIELD_COMBOBOX ||
        type == FPDF_FORMFIELD_LISTBOX) {
        checkpoint(tr("Fill in the form"));
        m_formTyping = true;
    }
    YERIA_PDFIUM_LOCK;
    if (!m_core->form) return false;
    FPDF_PAGE p = m_core->page(page);
    QPointF q = m_core->geom(page).toPdf(v);
    FORM_OnMouseMove(m_core->form, p, mods, q.x(), q.y());
    return FORM_OnLButtonDown(m_core->form, p, mods, q.x(), q.y());
}

bool PdfDocument::formMouseUp(int page, QPointF v, int mods) {
    YERIA_PDFIUM_LOCK;
    if (!m_core->form) return false;
    QPointF q = m_core->geom(page).toPdf(v);
    return FORM_OnLButtonUp(m_core->form, m_core->page(page), mods, q.x(), q.y());
}

bool PdfDocument::formMouseMove(int page, QPointF v, int mods) {
    YERIA_PDFIUM_LOCK;
    if (!m_core->form) return false;
    QPointF q = m_core->geom(page).toPdf(v);
    return FORM_OnMouseMove(m_core->form, m_core->page(page), mods, q.x(), q.y());
}

bool PdfDocument::formDoubleClick(int page, QPointF v, int mods) {
    YERIA_PDFIUM_LOCK;
    if (!m_core->form) return false;
    QPointF q = m_core->geom(page).toPdf(v);
    return FORM_OnLButtonDoubleClick(m_core->form, m_core->page(page), mods, q.x(), q.y());
}

bool PdfDocument::formKeyDown(int page, int vkey, int mods) {
    YERIA_PDFIUM_LOCK;
    if (!m_core->form) return false;
    return FORM_OnKeyDown(m_core->form, m_core->page(page), vkey, mods);
}

bool PdfDocument::formKeyUp(int page, int vkey, int mods) {
    YERIA_PDFIUM_LOCK;
    if (!m_core->form) return false;
    return FORM_OnKeyUp(m_core->form, m_core->page(page), vkey, mods);
}

bool PdfDocument::formChar(int page, uint ch, int mods) {
    YERIA_PDFIUM_LOCK;
    if (!m_formTyping && formHasFocus()) {  // Ctrl+Z takes back what was typed in this field
        // (nothing was typed yet, so the field may keep the cursor while the document is saved for it)
        m_keepFocus = true;
        checkpoint(tr("Fill in the form"));
        m_keepFocus = false;
        m_formTyping = true;
    }
    if (!m_core->form) return false;
    {
        int at = -1;
        FPDF_ANNOTATION a = nullptr;
        FORM_GetFocusedAnnot(m_core->form, &at, &a);
        const QPair<int, int> field{at, a && at >= 0 ? FPDFPage_GetAnnotIndex(m_core->page(at), a) : -1};
        if (a) FPDFPage_CloseAnnot(a);
        if (m_typed != field && m_typed.first >= 0) noteTyped(m_typed.first, m_typed.second);
        m_typed = field;
    }
    return FORM_OnChar(m_core->form, m_core->page(page), int(ch), mods);
}

bool PdfDocument::formHasFocus() const {
    YERIA_PDFIUM_LOCK;
    if (!m_core->form) return false;
    int pageIndex = -1;
    FPDF_ANNOTATION a = nullptr;
    bool has = FORM_GetFocusedAnnot(m_core->form, &pageIndex, &a) && a;
    if (a) FPDFPage_CloseAnnot(a);
    return has;
}

int PdfDocument::focusNextField(bool forward, QRectF* rectOut) {
    QVector<FormFieldInfo> fields = formFields();
    fields.erase(std::remove_if(fields.begin(), fields.end(), [](const FormFieldInfo& f) { return f.rect.width() < 1 || f.rect.height() < 1; }),
                 fields.end());
    if (fields.isEmpty()) return -1;
    if (m_formRtl < 0) {  // which way the form is read: by the letters of its first page
        const QString t = pageText(fields.first().page);
        int he = 0, latin = 0;
        for (QChar c : t) {
            if (c.unicode() >= 0x0590 && c.unicode() <= 0x05FF) ++he;
            else if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) ++latin;
        }
        m_formRtl = he >= latin ? 1 : 0;
    }
    const bool rtl = m_formRtl == 1;
    // reading order: page, row (fields whose middles are at about the same height), then across
    std::sort(fields.begin(), fields.end(), [rtl](const FormFieldInfo& a, const FormFieldInfo& b) {
        if (a.page != b.page) return a.page < b.page;
        const double tol = std::min(a.rect.height(), b.rect.height()) * 0.6;
        if (std::abs(a.rect.center().y() - b.rect.center().y()) > tol) return a.rect.center().y() < b.rect.center().y();
        return rtl ? a.rect.center().x() > b.rect.center().x() : a.rect.center().x() < b.rect.center().x();
    });
    int at = -1;
    {
        YERIA_PDFIUM_LOCK;
        int focusPage = -1;
        FPDF_ANNOTATION a = nullptr;
        if (m_core->form && FORM_GetFocusedAnnot(m_core->form, &focusPage, &a) && a) {
            FPDF_PAGE p = m_core->page(focusPage);
            const int idx = p ? FPDFPage_GetAnnotIndex(p, a) : -1;
            for (int i = 0; i < fields.size(); ++i)
                if (fields[i].page == focusPage && fields[i].annotIndex == idx) at = i;
        }
        if (a) FPDFPage_CloseAnnot(a);
    }
    const int n = int(fields.size());
    const int next = at < 0 ? (forward ? 0 : n - 1) : (at + (forward ? 1 : n - 1)) % n;
    const FormFieldInfo& f = fields[next];
    {
        YERIA_PDFIUM_LOCK;
        FPDF_PAGE p = m_core->page(f.page);
        FPDF_ANNOTATION a = p ? FPDFPage_GetAnnot(p, f.annotIndex) : nullptr;
        if (!a) return -1;
        FORM_ForceToKillFocus(m_core->form);
        FORM_SetFocusedAnnot(m_core->form, a);
        FPDFPage_CloseAnnot(a);
    }
    m_formTyping = false;
    if (rectOut) *rectOut = f.rect;
    emit pageChanged(f.page);
    return f.page;
}

void PdfDocument::formKillFocus() {
    m_formTyping = false;
    YERIA_PDFIUM_LOCK;
    if (m_core->form) FORM_ForceToKillFocus(m_core->form);
    showTurnedBrackets();
}

// A field that was filled in: does it have Hebrew (or Arabic) with brackets?
void PdfDocument::noteTyped(int page, int annotIndex) {
    FPDF_PAGE p = m_core->page(page);
    FPDF_ANNOTATION a = p && annotIndex >= 0 ? FPDFPage_GetAnnot(p, annotIndex) : nullptr;
    if (!a) return;
    const QString v = readWideString([&](unsigned short* b, unsigned long n) { return FPDFAnnot_GetFormFieldValue(m_core->form, a, reinterpret_cast<FPDF_WCHAR*>(b), n); });
    FPDFPage_CloseAnnot(a);
    static const QString brackets = QStringLiteral("()[]{}<>");
    if (hasRtl(v) && std::any_of(v.cbegin(), v.cend(), [](QChar c) { return brackets.contains(c); })) m_turnBrackets.insert({page, annotIndex});
    else m_turnBrackets.remove({page, annotIndex});
}

// The fields that were left are drawn anew with their brackets the right way (once nobody types in a form)
void PdfDocument::showTurnedBrackets() {
    if (m_typed.first >= 0) noteTyped(m_typed.first, m_typed.second);
    m_typed = {-1, -1};
    if (m_turnBrackets.isEmpty() || FPDF_GetSignatureCount(m_core->doc) > 0) return;
    QSet<int> pages;
    for (const auto& f : std::as_const(m_turnBrackets)) pages << f.first;
    if (reloadQuietly(rawBytes()))
        for (int p : pages) emit pageChanged(p);
}

QVector<FormFieldInfo> PdfDocument::formFields() const {
    YERIA_PDFIUM_LOCK;
    QVector<FormFieldInfo> out;
    if (!m_core->form) return out;
    for (int pi = 0; pi < pageCount(); ++pi) {
        FPDF_PAGE p = m_core->page(pi);
        if (!p) continue;
        const PageGeom g = m_core->geom(pi);
        const int n = FPDFPage_GetAnnotCount(p);
        for (int i = 0; i < n; ++i) {
            FPDF_ANNOTATION a = FPDFPage_GetAnnot(p, i);
            if (!a) continue;
            if (FPDFAnnot_GetSubtype(a) == FPDF_ANNOT_WIDGET) {
                FormFieldInfo f;
                f.page = pi;
                f.annotIndex = i;
                FPDF_FORMHANDLE fh = m_core->form;
                f.name = readWideString([&](FPDF_WCHAR* b, unsigned long l) { return FPDFAnnot_GetFormFieldName(fh, a, b, l); });
                f.label = readWideString([&](FPDF_WCHAR* b, unsigned long l) { return FPDFAnnot_GetFormFieldAlternateName(fh, a, b, l); });
                f.value = readWideString([&](FPDF_WCHAR* b, unsigned long l) { return FPDFAnnot_GetFormFieldValue(fh, a, b, l); });
                f.type = FPDFAnnot_GetFormFieldType(fh, a);
                f.checked = FPDFAnnot_IsChecked(fh, a);
                FS_RECTF r{};
                if (FPDFAnnot_GetRect(a, &r)) f.rect = g.toView(QRectF(QPointF(r.left, r.bottom), QPointF(r.right, r.top)).normalized());
                out << f;
            }
            FPDFPage_CloseAnnot(a);
        }
    }
    return out;
}

bool PdfDocument::setFormFieldValue(int page, int annotIndex, const QString& value) {
    YERIA_PDFIUM_LOCK;
    if (!m_core->form) return false;
    FPDF_PAGE p = m_core->page(page);
    if (!p) return false;
    FPDF_ANNOTATION a = FPDFPage_GetAnnot(p, annotIndex);
    if (!a) return false;
    FPDF_FORMHANDLE fh = m_core->form;
    const int type = FPDFAnnot_GetFormFieldType(fh, a);
    bool ok = false;
    if (type == FPDF_FORMFIELD_CHECKBOX || type == FPDF_FORMFIELD_RADIOBUTTON) {
        const QString own = readWideString([&](FPDF_WCHAR* b, unsigned long l) { return FPDFAnnot_GetFormFieldExportValue(fh, a, b, l); });
        static const QStringList yes{"yes", "on", "1", "true", "x", "v", QStringLiteral("\u05DB\u05DF")};
        const bool want = yes.contains(value.trimmed().toLower()) || (!own.isEmpty() && value == own);
        if (bool(FPDFAnnot_IsChecked(fh, a)) != want && !(type == FPDF_FORMFIELD_RADIOBUTTON && !want)) {
            // a click in the middle of the box, as a person would toggle it
            FS_RECTF r{};
            FPDFAnnot_GetRect(a, &r);
            const double x = (r.left + r.right) / 2, y = (r.top + r.bottom) / 2;
            FORM_OnMouseMove(fh, p, 0, x, y);
            FORM_OnLButtonDown(fh, p, 0, x, y);
            FORM_OnLButtonUp(fh, p, 0, x, y);
            FORM_ForceToKillFocus(fh);
        }
        ok = bool(FPDFAnnot_IsChecked(fh, a)) == want || (type == FPDF_FORMFIELD_RADIOBUTTON && !want);
    } else if (FORM_SetFocusedAnnot(fh, a)) {
        // typed in like a person: PDFium draws the text with a font that has the letters (Hebrew too)
        FORM_SelectAllText(fh, p);
        FORM_ReplaceSelection(fh, p, wide(value));
        FORM_ForceToKillFocus(fh);
        noteTyped(page, annotIndex);
        ok = true;
    }
    FPDFPage_CloseAnnot(a);
    if (ok) {
        setModified(true);
        emit formInvalidated(page);
    }
    return ok;
}

int PdfDocument::formFieldTypeAt(int page, QPointF v) const {
    YERIA_PDFIUM_LOCK;
    if (!m_core->form) return -1;
    QPointF q = m_core->geom(page).toPdf(v);
    return FPDFPage_HasFormFieldAtPoint(m_core->form, m_core->page(page), q.x(), q.y());
}

void PdfDocument::setFormHighlight(bool on) {
    YERIA_PDFIUM_LOCK;
    if (m_core->form) FPDF_SetFormFieldHighlightAlpha(m_core->form, on ? 90 : 0);
}

// ===================================================================== annotations
QString annotSubtypeName(int s) {
    auto tr = [](const char* t) { return QCoreApplication::translate("Annotations", t); };
    switch (s) {
    case FPDF_ANNOT_TEXT: return tr("Note");
    case FPDF_ANNOT_LINK: return tr("Link");
    case FPDF_ANNOT_FREETEXT: return tr("Text box");
    case FPDF_ANNOT_LINE: return tr("Line");
    case FPDF_ANNOT_SQUARE: return tr("Rectangle");
    case FPDF_ANNOT_CIRCLE: return tr("Ellipse");
    case FPDF_ANNOT_POLYGON: return tr("Polygon");
    case FPDF_ANNOT_POLYLINE: return tr("Polyline");
    case FPDF_ANNOT_HIGHLIGHT: return tr("Highlight");
    case FPDF_ANNOT_UNDERLINE: return tr("Underline");
    case FPDF_ANNOT_SQUIGGLY: return tr("Squiggly");
    case FPDF_ANNOT_STRIKEOUT: return tr("Strikeout");
    case FPDF_ANNOT_STAMP: return tr("Stamp");
    case FPDF_ANNOT_CARET: return tr("Caret");
    case FPDF_ANNOT_INK: return tr("Freehand");
    case FPDF_ANNOT_POPUP: return tr("Popup");
    case FPDF_ANNOT_FILEATTACHMENT: return tr("File attachment");
    case FPDF_ANNOT_WIDGET: return tr("Form field");
    case FPDF_ANNOT_REDACT: return tr("Redaction mark");
    default: return tr("Annotation");
    }
}

static QString annotString(FPDF_ANNOTATION a, const char* key) {
    return readWideString([&](unsigned short* b, unsigned long n) { return FPDFAnnot_GetStringValue(a, key, b, n); });
}

static QString pdfDateNow() {
    QDateTime now = QDateTime::currentDateTime();
    int off = now.offsetFromUtc() / 60;
    QChar sign = off >= 0 ? QChar('+') : QChar('-');
    off = std::abs(off);
    return QStringLiteral("D:%1%2%3'%4'").arg(now.toString("yyyyMMddHHmmss")).arg(sign)
        .arg(off / 60, 2, 10, QChar('0')).arg(off % 60, 2, 10, QChar('0'));
}

QVector<AnnotInfo> PdfDocument::annotations(int page) const {
    YERIA_PDFIUM_LOCK;
    QVector<AnnotInfo> out;
    FPDF_PAGE p = m_core->page(page);
    if (!p) return out;
    PageGeom g = m_core->geom(page);
    int n = FPDFPage_GetAnnotCount(p);
    for (int i = 0; i < n; ++i) {
        FPDF_ANNOTATION a = FPDFPage_GetAnnot(p, i);
        if (!a) continue;
        AnnotInfo ai;
        ai.index = i;
        ai.subtype = FPDFAnnot_GetSubtype(a);
        FS_RECTF r{};
        if (FPDFAnnot_GetRect(a, &r)) ai.rect = g.toView(QRectF(QPointF(r.left, r.bottom), QPointF(r.right, r.top)).normalized());
        ai.contents = annotString(a, "Contents");
        ai.author = annotString(a, "T");
        ai.modified = annotString(a, "M");
        ai.layer = annotString(a, "YeriaText");
        ai.name = annotString(a, "NM");
        ai.created = annotString(a, "CreationDate");
        if (FPDFAnnot_HasKey(a, "IRT")) {
            if (FPDF_ANNOTATION to = FPDFAnnot_GetLinkedAnnot(a, "IRT")) {
                ai.replyTo = FPDFPage_GetAnnotIndex(p, to);
                FPDFPage_CloseAnnot(to);
            }
            ai.group = annotString(a, "RT") == QLatin1String("Group");
            ai.state = annotString(a, "State");
            ai.stateModel = annotString(a, "StateModel");
        }
        unsigned int R = 0, G = 0, B = 0, A = 255;
        if (FPDFAnnot_GetColor(a, FPDFANNOT_COLORTYPE_Color, &R, &G, &B, &A)) ai.color = QColor(R, G, B, A);
        else if (ai.layer.isEmpty() && FPDFAnnot_GetObjectCount(a) > 0) {  // (PDFium tells it only when nothing is drawn yet)
            FPDF_PAGEOBJECT o = FPDFAnnot_GetObject(a, 0);
            int fill = 0;
            FPDF_BOOL stroke = false;
            if (o && FPDFPageObj_GetType(o) == FPDF_PAGEOBJ_PATH && FPDFPath_GetDrawMode(o, &fill, &stroke) &&
                (fill ? FPDFPageObj_GetFillColor(o, &R, &G, &B, &A) : FPDFPageObj_GetStrokeColor(o, &R, &G, &B, &A)))
                ai.color = QColor(R, G, B);
        }
        FPDFPage_CloseAnnot(a);
        out.push_back(ai);
    }
    return out;
}

int PdfDocument::annotationAt(int page, QPointF v) const {
    const auto list = annotations(page);
    for (int i = list.size() - 1; i >= 0; --i) {
        const auto& a = list[i];
        if (a.subtype == FPDF_ANNOT_LINK || a.subtype == FPDF_ANNOT_WIDGET || a.subtype == FPDF_ANNOT_POPUP) continue;
        if (!a.stateModel.isEmpty() || !a.rect.adjusted(-2, -2, 2, 2).contains(v)) continue;
        int top = a.index;  // the comment that a reply or a part of a group belongs to
        for (int guard = 0; guard < 50; ++guard) {
            const auto it = std::find_if(list.begin(), list.end(), [&](const AnnotInfo& x) { return x.index == top; });
            if (it == list.end() || it->replyTo < 0) break;
            top = it->replyTo;
        }
        return top;
    }
    return -1;
}

namespace {
struct AnnotScope {
    FPDF_ANNOTATION a;
    explicit AnnotScope(FPDF_ANNOTATION x) : a(x) {}
    ~AnnotScope() { if (a) FPDFPage_CloseAnnot(a); }
};
}  // namespace

static void setCommon(FPDF_ANNOTATION a, const QString& author, const QColor& c) {
    FPDFAnnot_SetColor(a, FPDFANNOT_COLORTYPE_Color, c.red(), c.green(), c.blue(), c.alpha());
    if (!author.isEmpty()) FPDFAnnot_SetStringValue(a, "T", wide(author));
    FPDFAnnot_SetStringValue(a, "M", wide(pdfDateNow()));
    FPDFAnnot_SetFlags(a, FPDF_ANNOT_FLAG_PRINT);
}

static FS_RECTF toFsRect(const QRectF& pdf) {
    FS_RECTF r;
    r.left = float(pdf.left());
    r.right = float(pdf.right());
    r.bottom = float(pdf.top());
    r.top = float(pdf.bottom());
    return r;
}

bool PdfDocument::addMarkup(int page, int subtype, const QVector<QRectF>& viewRects, const QColor& color, const QString& contents) {
    if (viewRects.isEmpty()) return false;
    checkpoint(annotSubtypeName(subtype));
    {
        YERIA_PDFIUM_LOCK;
        FPDF_PAGE p = m_core->page(page);
        if (!p) return false;
        PageGeom g = m_core->geom(page);
        AnnotScope s(FPDFPage_CreateAnnot(p, subtype));
        if (!s.a) return false;
        QRectF bounds;
        for (const QRectF& vr : viewRects) {
            // quad points order: top-left, top-right, bottom-left, bottom-right (in display orientation)
            QPointF tl = g.toPdf(vr.topLeft()), tr = g.toPdf(vr.topRight());
            QPointF bl = g.toPdf(vr.bottomLeft()), br = g.toPdf(vr.bottomRight());
            FS_QUADPOINTSF q{float(tl.x()), float(tl.y()), float(tr.x()), float(tr.y()),
                             float(bl.x()), float(bl.y()), float(br.x()), float(br.y())};
            FPDFAnnot_AppendAttachmentPoints(s.a, &q);
            bounds = bounds.united(g.toPdf(vr));
        }
        FS_RECTF r = toFsRect(bounds);
        FPDFAnnot_SetRect(s.a, &r);
        setCommon(s.a, m_author, color);
        if (!contents.isEmpty()) FPDFAnnot_SetStringValue(s.a, "Contents", wide(contents));
    }
    m_core->closePage(page);  // reload so PDFium generates the appearance stream
    notifyPageChanged(page);
    return true;
}

bool PdfDocument::addInk(int page, const QVector<QVector<QPointF>>& strokes, const QColor& color, double width) {
    if (strokes.isEmpty()) return false;
    checkpoint(annotSubtypeName(FPDF_ANNOT_INK));
    {
        YERIA_PDFIUM_LOCK;
        FPDF_PAGE p = m_core->page(page);
        if (!p) return false;
        PageGeom g = m_core->geom(page);
        AnnotScope s(FPDFPage_CreateAnnot(p, FPDF_ANNOT_INK));
        if (!s.a) return false;
        QRectF bounds;
        for (const auto& stroke : strokes) {
            std::vector<FS_POINTF> pts;
            pts.reserve(stroke.size());
            for (QPointF v : stroke) {
                QPointF q = g.toPdf(v);
                pts.push_back({float(q.x()), float(q.y())});
                bounds = bounds.isNull() ? QRectF(q, QSizeF(0.1, 0.1)) : bounds.united(QRectF(q, QSizeF(0.1, 0.1)));
            }
            if (!pts.empty()) FPDFAnnot_AddInkStroke(s.a, pts.data(), pts.size());
        }
        bounds.adjust(-width, -width, width, width);
        FS_RECTF r = toFsRect(bounds);
        FPDFAnnot_SetRect(s.a, &r);
        FPDFAnnot_SetBorder(s.a, 0, 0, float(width));
        setCommon(s.a, m_author, color);
    }
    m_core->closePage(page);
    notifyPageChanged(page);
    return true;
}

bool PdfDocument::addShape(int page, int subtype, const QRectF& viewRect, const QColor& stroke, const QColor& fill, double width) {
    checkpoint(annotSubtypeName(subtype));
    {
        YERIA_PDFIUM_LOCK;
        FPDF_PAGE p = m_core->page(page);
        if (!p) return false;
        PageGeom g = m_core->geom(page);
        AnnotScope s(FPDFPage_CreateAnnot(p, subtype));
        if (!s.a) return false;
        FS_RECTF r = toFsRect(g.toPdf(viewRect));
        FPDFAnnot_SetRect(s.a, &r);
        FPDFAnnot_SetBorder(s.a, 0, 0, float(width));
        setCommon(s.a, m_author, stroke);
        if (fill.isValid() && fill.alpha() > 0)
            FPDFAnnot_SetColor(s.a, FPDFANNOT_COLORTYPE_InteriorColor, fill.red(), fill.green(), fill.blue(), fill.alpha());
    }
    m_core->closePage(page);
    notifyPageChanged(page);
    return true;
}

bool PdfDocument::addNote(int page, QPointF viewPos, const QString& text, const QColor& color) {
    checkpoint(annotSubtypeName(FPDF_ANNOT_TEXT));
    {
        YERIA_PDFIUM_LOCK;
        FPDF_PAGE p = m_core->page(page);
        if (!p) return false;
        PageGeom g = m_core->geom(page);
        AnnotScope s(FPDFPage_CreateAnnot(p, FPDF_ANNOT_TEXT));
        if (!s.a) return false;
        FS_RECTF r = toFsRect(g.toPdf(QRectF(viewPos, QSizeF(20, 20))));
        FPDFAnnot_SetRect(s.a, &r);
        setCommon(s.a, m_author, color);
        FPDFAnnot_SetStringValue(s.a, "Contents", wide(text));
        FPDFAnnot_SetFlags(s.a, FPDF_ANNOT_FLAG_PRINT | FPDF_ANNOT_FLAG_NOZOOM | FPDF_ANNOT_FLAG_NOROTATE);
    }
    m_core->closePage(page);
    notifyPageChanged(page);
    return true;
}

bool PdfDocument::setAnnotationRect(int page, int index, const QRectF& viewRect) {
    checkpoint(QCoreApplication::translate("PdfDocument", "Move comment"));
    bool ok = false;
    {
        YERIA_PDFIUM_LOCK;
        FPDF_PAGE p = m_core->page(page);
        if (p) {
            AnnotScope s(FPDFPage_GetAnnot(p, index));
            if (s.a) {
                FS_RECTF r = toFsRect(m_core->geom(page).toPdf(viewRect));
                ok = FPDFAnnot_SetRect(s.a, &r);
                FPDFAnnot_SetStringValue(s.a, "M", wide(pdfDateNow()));
            }
        }
    }
    m_core->closePage(page);
    notifyPageChanged(page);
    return ok;
}

int PdfDocument::addTextLayer(int page, const QRectF& viewRect, const QByteArray& appearancePdf, const QString& text, const QString& style, int replace,
                              const QString& undoLabel) {
    checkpoint(undoLabel);
    int index = -1;
    {
        YERIA_PDFIUM_LOCK;
        FPDF_PAGE p = m_core->page(page);
        if (!p) return -1;
        FPDF_DOCUMENT src = FPDF_LoadMemDocument64(appearancePdf.constData(), size_t(appearancePdf.size()), nullptr);
        if (!src) return -1;
        FPDF_XOBJECT xo = FPDF_NewXObjectFromPage(m_core->doc, src, 0);
        FPDF_PAGEOBJECT fo = xo ? FPDF_NewFormObjectFromXObject(xo) : nullptr;
        if (xo) FPDF_CloseXObject(xo);
        if (fo) {
            double m[6];
            m_core->geom(page).stampMatrix(viewRect, m);
            FPDFPageObj_Transform(fo, m[0], m[1], m[2], m[3], m[4], m[5]);
            if (replace >= 0) FPDFPage_RemoveAnnot(p, replace);
            AnnotScope s(FPDFPage_CreateAnnot(p, FPDF_ANNOT_STAMP));
            if (s.a) {
                FS_RECTF r = toFsRect(m_core->geom(page).toPdf(viewRect));
                FPDFAnnot_SetRect(s.a, &r);
                if (FPDFAnnot_AppendObject(s.a, fo)) fo = nullptr;  // the annotation owns it now
                if (!m_author.isEmpty()) FPDFAnnot_SetStringValue(s.a, "T", wide(m_author));
                FPDFAnnot_SetStringValue(s.a, "M", wide(pdfDateNow()));
                FPDFAnnot_SetStringValue(s.a, "Contents", wide(text));
                FPDFAnnot_SetStringValue(s.a, "YeriaText", wide(style));
                FPDFAnnot_SetFlags(s.a, FPDF_ANNOT_FLAG_PRINT);
                index = FPDFPage_GetAnnotCount(p) - 1;
            }
            if (fo) FPDFPageObj_Destroy(fo);
        }
        FPDF_CloseDocument(src);
    }
    m_core->closePage(page);
    notifyPageChanged(page);
    return index;
}

bool PdfDocument::removeAnnotation(int page, int index) {
    // a comment goes with its replies and its other half; what Yeria put on the page is one annotation
    if (annotations(page).value(index).layer.isEmpty()) return proof::remove(*this, page, index);
    checkpoint(QCoreApplication::translate("PdfDocument", "Delete annotation"));
    bool ok;
    {
        YERIA_PDFIUM_LOCK;
        FPDF_PAGE p = m_core->page(page);
        ok = p && FPDFPage_RemoveAnnot(p, index);
    }
    m_core->closePage(page);
    notifyPageChanged(page);
    return ok;
}

bool PdfDocument::setAnnotationContents(int page, int index, const QString& text) {
    if (annotations(page).value(index).layer.isEmpty()) return proof::setText(*this, page, index, text, {});
    checkpoint(QCoreApplication::translate("PdfDocument", "Edit annotation"));
    {
        YERIA_PDFIUM_LOCK;
        FPDF_PAGE p = m_core->page(page);
        if (!p) return false;
        AnnotScope s(FPDFPage_GetAnnot(p, index));
        if (!s.a) return false;
        FPDFAnnot_SetStringValue(s.a, "Contents", wide(text));
        FPDFAnnot_SetStringValue(s.a, "M", wide(pdfDateNow()));
    }
    notifyPageChanged(page);
    return true;
}

bool PdfDocument::setAnnotationColor(int page, int index, const QColor& c) {
    checkpoint(QCoreApplication::translate("PdfDocument", "Edit annotation"));
    {
        YERIA_PDFIUM_LOCK;
        FPDF_PAGE p = m_core->page(page);
        if (!p) return false;
        AnnotScope s(FPDFPage_GetAnnot(p, index));
        if (!s.a) return false;
        FPDFAnnot_SetColor(s.a, FPDFANNOT_COLORTYPE_Color, c.red(), c.green(), c.blue(), c.alpha());
        // drop the stale appearance so it is regenerated with the new color
        FPDFAnnot_SetAP(s.a, FPDF_ANNOT_APPEARANCEMODE_NORMAL, nullptr);
    }
    m_core->closePage(page);
    notifyPageChanged(page);
    return true;
}

// ===================================================================== page objects
QVector<PageObjectInfo> PdfDocument::pageObjects(int page) const {
    YERIA_PDFIUM_LOCK;
    QVector<PageObjectInfo> out;
    FPDF_PAGE p = m_core->page(page);
    if (!p) return out;
    PageGeom g = m_core->geom(page);
    int n = FPDFPage_CountObjects(p);
    out.reserve(n);
    for (int i = 0; i < n; ++i) {
        FPDF_PAGEOBJECT o = FPDFPage_GetObject(p, i);
        float l, b, r, t;
        if (!o || !FPDFPageObj_GetBounds(o, &l, &b, &r, &t)) continue;
        PageObjectInfo info;
        info.index = i;
        info.type = FPDFPageObj_GetType(o);
        info.rect = g.toView(QRectF(QPointF(l, b), QPointF(r, t)).normalized());
        out.push_back(info);
    }
    return out;
}

int PdfDocument::pageObjectAt(int page, QPointF v) const {
    const auto objs = pageObjects(page);
    QSizeF ps = pageSize(page);
    int best = -1;
    double bestArea = 1e18;
    for (const auto& o : objs) {
        if (!o.rect.adjusted(-1, -1, 1, 1).contains(v)) continue;
        double area = o.rect.width() * o.rect.height();
        // ignore page-sized backgrounds unless nothing else is there
        if (area >= ps.width() * ps.height() * 0.95 && best >= 0) continue;
        if (area <= bestArea) {
            bestArea = area;
            best = o.index;
        }
    }
    return best;
}

bool PdfDocument::removePageObject(int page, int index) {
    checkpoint(QCoreApplication::translate("PdfDocument", "Delete object"));
    {
        YERIA_PDFIUM_LOCK;
        PageEdit edit(*this, page);
        FPDF_PAGE p = edit.page();
        if (!p) return false;
        FPDF_PAGEOBJECT o = FPDFPage_GetObject(p, index);
        if (!edit.remove(o)) return false;
        edit.commit();
    }
    notifyPageChanged(page);
    return true;
}

bool PdfDocument::translatePageObject(int page, int index, QPointF d) {
    checkpoint(QCoreApplication::translate("PdfDocument", "Move object"));
    {
        YERIA_PDFIUM_LOCK;
        PageEdit edit(*this, page);
        FPDF_PAGE p = edit.page();
        if (!p) return false;
        FPDF_PAGEOBJECT o = FPDFPage_GetObject(p, index);
        if (!o) return false;
        PageGeom g = m_core->geom(page);
        QPointF a = g.toPdf(QPointF(0, 0)), b = g.toPdf(d);
        FPDFPageObj_Transform(o, 1, 0, 0, 1, b.x() - a.x(), b.y() - a.y());
        edit.commit();
    }
    notifyPageChanged(page);
    return true;
}

bool PdfDocument::placePageObject(int page, int index, const QRectF& viewRect) {
    if (viewRect.width() < 1 || viewRect.height() < 1) return false;
    checkpoint(QCoreApplication::translate("PdfDocument", "Resize object"));
    {
        YERIA_PDFIUM_LOCK;
        PageEdit edit(*this, page);
        FPDF_PAGE p = edit.page();
        FPDF_PAGEOBJECT o = p ? FPDFPage_GetObject(p, index) : nullptr;
        float l, b, r, t;
        if (!o || !FPDFPageObj_GetBounds(o, &l, &b, &r, &t) || r - l < 0.01f || t - b < 0.01f) return false;
        const QRectF to = m_core->geom(page).toPdf(viewRect).normalized();
        const double sx = to.width() / (r - l), sy = to.height() / (t - b);
        FPDFPageObj_Transform(o, sx, 0, 0, sy, to.left() - l * sx, to.top() - b * sy);
        edit.commit();
    }
    notifyPageChanged(page);
    return true;
}

bool PdfDocument::turnPageObject(int page, int index, int quarterTurns, bool flipH, bool flipV) {
    checkpoint(quarterTurns ? QCoreApplication::translate("PdfDocument", "Rotate object") : QCoreApplication::translate("PdfDocument", "Flip object"));
    {
        YERIA_PDFIUM_LOCK;
        PageEdit edit(*this, page);
        FPDF_PAGE p = edit.page();
        FPDF_PAGEOBJECT o = p ? FPDFPage_GetObject(p, index) : nullptr;
        float l, b, r, t;
        if (!o || !FPDFPageObj_GetBounds(o, &l, &b, &r, &t)) return false;
        const double cx = (l + r) / 2, cy = (b + t) / 2;
        // in PDF space y goes up: clockwise on the screen is a negative angle there
        const int q = ((-quarterTurns % 4) + 4) % 4;
        const double cs[] = {1, 0, -1, 0}, sn[] = {0, 1, 0, -1};
        double a = cs[q], bb = sn[q], c = -sn[q], d = cs[q];
        if (flipH) {
            a = -a;
            bb = -bb;
        }
        if (flipV) {
            c = -c;
            d = -d;
        }
        // about the middle: the middle stays where it is
        FPDFPageObj_Transform(o, a, bb, c, d, cx - (a * cx + c * cy), cy - (bb * cx + d * cy));
        edit.commit();
    }
    notifyPageChanged(page);
    return true;
}

int PdfDocument::restackPageObject(int page, int index, bool toFront) {
    checkpoint(toFront ? QCoreApplication::translate("PdfDocument", "Bring to front") : QCoreApplication::translate("PdfDocument", "Send to back"));
    int at = -1;
    {
        YERIA_PDFIUM_LOCK;
        PageEdit edit(*this, page);
        FPDF_PAGE p = edit.page();
        FPDF_PAGEOBJECT o = p ? FPDFPage_GetObject(p, index) : nullptr;
        if (!o || !FPDFPage_RemoveObject(p, o)) return -1;
        if (toFront) {
            FPDFPage_InsertObject(p, o);
            at = FPDFPage_CountObjects(p) - 1;
        } else {
            FPDFPage_InsertObjectAtIndex(p, o, 0);
            at = 0;
        }
        edit.commit();
    }
    notifyPageChanged(page);
    return at;
}

bool PdfDocument::transformPageObjects(int page, const QVector<int>& indices, const QTransform& view, const QString& undoLabel) {
    if (indices.isEmpty()) return false;
    checkpoint(undoLabel);
    {
        YERIA_PDFIUM_LOCK;
        PageEdit edit(*this, page);
        FPDF_PAGE p = edit.page();
        if (!p) return false;
        // the change in PDF space: to view space, the change, back to PDF space
        const PageGeom g = m_core->geom(page);
        auto affine = [](QPointF o, QPointF x, QPointF y) {
            return QTransform(x.x() - o.x(), x.y() - o.y(), y.x() - o.x(), y.y() - o.y(), o.x(), o.y());
        };
        const QTransform pdfToView = affine(g.toView(QPointF(0, 0)), g.toView(QPointF(1, 0)), g.toView(QPointF(0, 1)));
        const QTransform m = pdfToView * view * pdfToView.inverted();
        for (int i : indices)
            if (FPDF_PAGEOBJECT o = FPDFPage_GetObject(p, i)) FPDFPageObj_Transform(o, m.m11(), m.m12(), m.m21(), m.m22(), m.dx(), m.dy());
        edit.commit();
    }
    notifyPageChanged(page);
    return true;
}

bool PdfDocument::removePageObjects(int page, QVector<int> indices) {
    if (indices.isEmpty()) return false;
    checkpoint(QCoreApplication::translate("PdfDocument", "Delete object"));
    {
        YERIA_PDFIUM_LOCK;
        PageEdit edit(*this, page);
        FPDF_PAGE p = edit.page();
        if (!p) return false;
        std::sort(indices.begin(), indices.end(), std::greater<int>());  // from the end: the others keep their index
        for (int i : indices) {
            edit.remove(FPDFPage_GetObject(p, i));
        }
        edit.commit();
    }
    notifyPageChanged(page);
    return true;
}

QVector<int> PdfDocument::restackPageObjects(int page, const QVector<int>& indicesIn, bool toFront) {
    QVector<int> out;
    if (indicesIn.isEmpty()) return out;
    checkpoint(toFront ? QCoreApplication::translate("PdfDocument", "Bring to front") : QCoreApplication::translate("PdfDocument", "Send to back"));
    {
        YERIA_PDFIUM_LOCK;
        PageEdit edit(*this, page);
        FPDF_PAGE p = edit.page();
        if (!p) return out;
        QVector<int> indices = indicesIn;
        std::sort(indices.begin(), indices.end());
        QVector<FPDF_PAGEOBJECT> objs;
        for (int i : indices)
            if (FPDF_PAGEOBJECT o = FPDFPage_GetObject(p, i)) objs << o;
        for (FPDF_PAGEOBJECT o : objs) FPDFPage_RemoveObject(p, o);
        if (toFront) {
            for (FPDF_PAGEOBJECT o : objs) FPDFPage_InsertObject(p, o);
            const int n = FPDFPage_CountObjects(p);
            for (int k = 0; k < objs.size(); ++k) out << n - int(objs.size()) + k;
        } else {
            for (int k = 0; k < objs.size(); ++k) {
                FPDFPage_InsertObjectAtIndex(p, objs[k], size_t(k));
                out << k;
            }
        }
        edit.commit();
    }
    notifyPageChanged(page);
    return out;
}

QImage PdfDocument::annotationImage(int page, int index) const {
    YERIA_PDFIUM_LOCK;
    FPDF_PAGE p = m_core->page(page);
    AnnotScope s(p ? FPDFPage_GetAnnot(p, index) : nullptr);
    if (!s.a) return {};
    std::function<FPDF_PAGEOBJECT(FPDF_PAGEOBJECT)> findImage = [&](FPDF_PAGEOBJECT o) -> FPDF_PAGEOBJECT {
        if (!o) return nullptr;
        if (FPDFPageObj_GetType(o) == FPDF_PAGEOBJ_IMAGE) return o;
        if (FPDFPageObj_GetType(o) == FPDF_PAGEOBJ_FORM)
            for (int k = 0; k < FPDFFormObj_CountObjects(o); ++k)
                if (FPDF_PAGEOBJECT f = findImage(FPDFFormObj_GetObject(o, k))) return f;
        return nullptr;
    };
    FPDF_PAGEOBJECT img = nullptr;
    for (int i = 0; i < FPDFAnnot_GetObjectCount(s.a) && !img; ++i) img = findImage(FPDFAnnot_GetObject(s.a, i));
    if (!img) return {};
    FPDF_BITMAP bm = FPDFImageObj_GetBitmap(img);
    if (!bm) return {};
    const int w = FPDFBitmap_GetWidth(bm), h = FPDFBitmap_GetHeight(bm), stride = FPDFBitmap_GetStride(bm);
    const int format = FPDFBitmap_GetFormat(bm);
    QImage::Format f = format == FPDFBitmap_BGRA ? QImage::Format_ARGB32
                     : format == FPDFBitmap_BGRx ? QImage::Format_RGB32
                     : format == FPDFBitmap_BGR  ? QImage::Format_BGR888
                                                 : QImage::Format_Grayscale8;
    QImage out = QImage(static_cast<const uchar*>(FPDFBitmap_GetBuffer(bm)), w, h, stride, f).copy();
    if (format == FPDFBitmap_BGR) out = out.rgbSwapped();
    FPDFBitmap_Destroy(bm);
    return out;
}

QImage PdfDocument::pageObjectImage(int page, int index) const {
    YERIA_PDFIUM_LOCK;
    FPDF_PAGE p = m_core->page(page);
    FPDF_PAGEOBJECT o = p ? FPDFPage_GetObject(p, index) : nullptr;
    if (!o || FPDFPageObj_GetType(o) != FPDF_PAGEOBJ_IMAGE) return {};
    // the picture's own pixels (not the page around it), with its colours and mask applied
    FPDF_BITMAP bm = FPDFImageObj_GetRenderedBitmap(m_core->doc, p, o);
    if (!bm) bm = FPDFImageObj_GetBitmap(o);
    if (!bm) return {};
    const int w = FPDFBitmap_GetWidth(bm), h = FPDFBitmap_GetHeight(bm), stride = FPDFBitmap_GetStride(bm);
    const int format = FPDFBitmap_GetFormat(bm);
    QImage::Format f = format == FPDFBitmap_BGRA ? QImage::Format_ARGB32
                     : format == FPDFBitmap_BGRx ? QImage::Format_RGB32
                     : format == FPDFBitmap_BGR  ? QImage::Format_BGR888
                                                 : QImage::Format_Grayscale8;
    QImage img = QImage(static_cast<const uchar*>(FPDFBitmap_GetBuffer(bm)), w, h, stride, f).copy();
    if (format == FPDFBitmap_BGR) img = img.rgbSwapped();
    FPDFBitmap_Destroy(bm);
    return img;
}

bool PdfDocument::replacePageObjectImage(int page, int index, const QImage& image) {
    if (image.isNull()) return false;
    checkpoint(QCoreApplication::translate("PdfDocument", "Replace picture"));
    {
        YERIA_PDFIUM_LOCK;
        PageEdit edit(*this, page);
        FPDF_PAGE p = edit.page();
        FPDF_PAGEOBJECT o = p ? FPDFPage_GetObject(p, index) : nullptr;
        if (!o || FPDFPageObj_GetType(o) != FPDF_PAGEOBJ_IMAGE) return false;
        float l, b, r, t;
        if (!FPDFPageObj_GetBounds(o, &l, &b, &r, &t)) return false;
        const QImage src = image.convertToFormat(QImage::Format_ARGB32);
        FPDF_BITMAP bm = FPDFBitmap_Create(src.width(), src.height(), 1);
        if (!bm) return false;
        for (int y = 0; y < src.height(); ++y)
            memcpy(static_cast<uchar*>(FPDFBitmap_GetBuffer(bm)) + y * FPDFBitmap_GetStride(bm), src.constScanLine(y), size_t(src.width()) * 4);
        FPDF_PAGE pages[] = {p};
        const bool ok = FPDFImageObj_SetBitmap(pages, 1, o, bm);
        FPDFBitmap_Destroy(bm);
        if (!ok) return false;
        // the new picture in the old box, keeping its own proportions (centred)
        const double boxW = r - l, boxH = t - b, k = std::min(boxW / src.width(), boxH / src.height());
        const double w = src.width() * k, h = src.height() * k;
        FS_MATRIX m{float(w), 0, 0, float(h), float(l + (boxW - w) / 2), float(b + (boxH - h) / 2)};
        FPDFPageObj_SetMatrix(o, &m);
        edit.imageChanged(o);
        edit.commit();
    }
    notifyPageChanged(page);
    return true;
}

// ===================================================================== persistence
namespace {
struct ByteWriter : FPDF_FILEWRITE {
    QByteArray* out = nullptr;
};
int writeBlock(FPDF_FILEWRITE* self, const void* data, unsigned long size) {
    static_cast<ByteWriter*>(self)->out->append(static_cast<const char*>(data), qsizetype(size));
    return 1;
}
}  // namespace

QByteArray PdfDocument::saveToBytes(bool removeSecurity) const {
    const_cast<PdfDocument*>(this)->flushPageEdits();
    return rawBytes(removeSecurity);
}

QByteArray PdfDocument::bytesWhileTyping() {
    flushPageEdits();
    m_keepFocus = true;
    const QByteArray b = rawBytes();
    m_keepFocus = false;
    return b;
}

QByteArray PdfDocument::rawBytes(bool removeSecurity) const {
    YERIA_PDFIUM_LOCK;
    if (m_core->form && !m_keepFocus) {
        FORM_ForceToKillFocus(m_core->form);
        if (m_typed.first >= 0) {
            auto* self = const_cast<PdfDocument*>(this);
            self->noteTyped(m_typed.first, m_typed.second);
            self->m_typed = {-1, -1};
        }
    }
    QByteArray out;
    ByteWriter w;
    w.version = 1;
    w.WriteBlock = writeBlock;
    w.out = &out;
    // Signed documents must only be appended to (incremental update), otherwise
    // the existing signatures would be destroyed.
    FPDF_DWORD flags = FPDF_GetSignatureCount(m_core->doc) > 0 ? FPDF_INCREMENTAL : FPDF_NO_INCREMENTAL;
    if (removeSecurity) flags = FPDF_REMOVE_SECURITY;
    if (!FPDF_SaveAsCopy(m_core->doc, &w, flags)) return {};
    if (!m_turnBrackets.isEmpty() && flags == FPDF_NO_INCREMENTAL) {
        const auto r = qpdftools::turnFieldBrackets(out, m_password, m_turnBrackets);
        if (r.ok()) out = r.data;
    }
    return out;
}

bool PdfDocument::save(QString* error) { return saveAs(m_path, error); }

bool PdfDocument::saveAs(const QString& path, QString* error) {
    if (path.isEmpty()) {
        if (error) *error = QCoreApplication::translate("PdfDocument", "No file name");
        return false;
    }
    QByteArray bytes = saveToBytes();
    if (bytes.isEmpty()) {
        if (error) *error = QCoreApplication::translate("PdfDocument", "PDF engine failed to serialize the document");
        return false;
    }
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size() || !f.commit()) {
        if (error) *error = f.errorString();
        return false;
    }
    m_path = QFileInfo(path).absoluteFilePath();
    m_cleanUndo = int(m_undo.size());
    setModified(false);
    return true;
}

void PdfDocument::setModified(bool m) {
    if (m) m_fresh.clear();
    if (m_modified == m) return;
    m_modified = m;
    emit modifiedChanged(m);
}

bool PdfDocument::reloadFromBytes(const QByteArray& data, const QByteArray& password) {
    QByteArray pw = password.isEmpty() ? m_password : password;
    auto old = m_core;
    OpenStatus st;
    if (!load(data, pw, &st)) {
        m_core = old;
        return false;
    }
    if (old) {
        YERIA_PDFIUM_LOCK;
        old->onInvalidate = nullptr;
        old->onFormChange = nullptr;
    }
    emit structureChanged();
    return true;
}

bool PdfDocument::reloadQuietly(const QByteArray& data) {
    auto old = m_core;
    OpenStatus st;
    if (!load(data, m_password, &st)) {
        m_core = old;
        return false;
    }
    YERIA_PDFIUM_LOCK;
    old->onInvalidate = nullptr;
    old->onFormChange = nullptr;
    return true;
}

static constexpr int kMaxUndo = 30;
static constexpr qint64 kMaxUndoBytes = 256LL * 1024 * 1024;

void PdfDocument::checkpoint(const QString& label) {
    const QByteArray fresh = std::exchange(m_fresh, {});
    if (m_undoGroup > 0 && m_gathering) return;
    flushPageEdits();
    if (m_undoGroup > 0) return;  // inside a group: its one step covers this change
    QByteArray snap = fresh.isEmpty() ? saveToBytes() : fresh;
    if (snap.isEmpty()) return;
    if (int(m_undo.size()) < m_cleanUndo) m_cleanUndo = -1;  // the saved state was undone past: it cannot come back
    m_undo.push_back(snap);
    m_undoLabels.push_back(label);
    m_redo.clear();
    m_redoLabels.clear();
    qint64 total = 0;
    for (const auto& b : std::as_const(m_undo)) total += b.size();
    while (m_undo.size() > kMaxUndo || (total > kMaxUndoBytes && m_undo.size() > 1)) {
        total -= m_undo.front().size();
        m_undo.pop_front();
        m_undoLabels.pop_front();
        if (m_cleanUndo >= 0) --m_cleanUndo;  // (-1 when the saved state is dropped)
    }
    setModified(true);
    emit historyChanged();
}

QByteArray PdfDocument::checkpointBytes(const QString& label) {
    checkpoint(label);
    return m_undoGroup > 0 || m_undo.isEmpty() ? saveToBytes() : m_undo.last();
}

void PdfDocument::forgetHistory() {
    m_undo.clear();
    m_undoLabels.clear();
    m_redo.clear();
    m_redoLabels.clear();
    m_cleanUndo = 0;
    emit historyChanged();
}

bool PdfDocument::undo() {
    if (m_undo.isEmpty()) return false;
    QByteArray cur = saveToBytes();
    QByteArray prev = m_undo.takeLast();
    QString label = m_undoLabels.takeLast();
    if (!reloadFromBytes(prev)) return false;
    m_redo.push_back(cur);
    m_redoLabels.push_back(label);
    setModified(int(m_undo.size()) != m_cleanUndo);  // everything undone: as saved
    emit historyChanged();
    return true;
}

bool PdfDocument::redo() {
    if (m_redo.isEmpty()) return false;
    QByteArray cur = saveToBytes();
    QByteArray next = m_redo.takeLast();
    QString label = m_redoLabels.takeLast();
    if (!reloadFromBytes(next)) return false;
    m_undo.push_back(cur);
    m_undoLabels.push_back(label);
    setModified(int(m_undo.size()) != m_cleanUndo);
    emit historyChanged();
    return true;
}

void PdfDocument::notifyPageChanged(int page) {
    m_fresh.clear();
    if (m_gathering) return setModified(true);
    flushPageEdits();
    setModified(true);
    emit pageChanged(page);
}

void PdfDocument::notifyStructureChanged() {
    m_fresh.clear();
    flushPageEdits();
    m_core->closeAllPages();
    setModified(true);
    emit structureChanged();
}

}  // namespace yeria
