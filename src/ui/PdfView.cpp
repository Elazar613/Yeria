#include "ui/PdfView.h"

#include "ui/ParagraphEditor.h"
#include "app/Icons.h"
#include "ui/Themes.h"

#include "app/Settings.h"
#include "core/RenderWorker.h"
#include "core/Tools.h"
#include "ui/TextBoxEditor.h"

#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QDesktopServices>
#include <QKeyEvent>
#include <QAbstractTextDocumentLayout>
#include <QGraphicsEffect>
#include <QPlainTextEdit>
#include <QTextBlock>
#include <QMessageBox>
#include <QPainter>
#include <fpdf_edit.h>
#include <QMenu>
#include <QTimer>
#include <QImageReader>
#include <QFileDialog>
#include <QPainterPath>
#include <QScrollBar>
#include <QStyle>
#include <QUrl>
#include <windows.h>
#include <QVariantAnimation>

#include <fpdf_annot.h>
#include <fpdf_fwlevent.h>

#include <algorithm>
#include <cmath>

namespace yeria {

static constexpr int kMargin = 14;
static constexpr int kGap = 14;
static const double kZoomSteps[] = {0.1, 0.125, 0.25, 0.333, 0.5, 0.667, 0.75, 0.9, 1.0, 1.1, 1.25, 1.5, 1.75, 2.0, 2.5, 3.0, 4.0, 5.0, 6.4, 8.0};

PdfView::PdfView(QWidget* parent) : QAbstractScrollArea(parent) {
    setFrameShape(QFrame::NoFrame);
    viewport()->setMouseTracking(true);
    viewport()->setAttribute(Qt::WA_OpaquePaintEvent);
    setFocusPolicy(Qt::StrongFocus);
    setAttribute(Qt::WA_InputMethodEnabled);
    horizontalScrollBar()->setSingleStep(24);
    verticalScrollBar()->setSingleStep(32);
    m_renderTimer.setSingleShot(true);
    m_renderTimer.setInterval(15);
    connect(&m_renderTimer, &QTimer::timeout, this, &PdfView::requestRenders);
    connect(RenderWorker::instance(), &RenderWorker::rendered, this, &PdfView::onRendered, Qt::QueuedConnection);
    m_color = Settings::instance().annotationColor();
    m_strokeWidth = Settings::instance().strokeWidth();
}

PdfView::~PdfView() { RenderWorker::instance()->clear(quintptr(this)); }

void PdfView::setDocument(PdfDocument* doc) {
    if (m_doc) disconnect(m_doc, nullptr, this, nullptr);
    m_doc = doc;
    m_cache.clear();
    m_detail.clear();
    m_links.clear();
    m_hits.clear();
    m_redactions.clear();
    clearSelection();
    if (m_doc) {
        connect(m_doc, &PdfDocument::structureChanged, this, &PdfView::onStructureChanged);
        connect(m_doc, &PdfDocument::pageChanged, this, &PdfView::onPageChanged);
        connect(m_doc, &PdfDocument::formInvalidated, this, &PdfView::onPageChanged);
        m_doc->setFormHighlight(Settings::instance().highlightForms());
    }
    QString dz = Settings::instance().defaultZoom();
    if (dz == QLatin1String("fit-page")) m_zoomMode = ZoomMode::FitPage;
    else if (dz == QLatin1String("fit-width")) m_zoomMode = ZoomMode::FitWidth;
    else {
        m_zoomMode = ZoomMode::Custom;
        m_zoom = std::clamp(dz.toDouble() / 100.0, 0.1, 8.0);
        if (m_zoom <= 0) m_zoom = 1.0;
    }
    m_currentPage = 0;
    relayout(false);
    verticalScrollBar()->setValue(0);
    viewport()->update();
}

void PdfView::replaceDocument(PdfDocument* doc) {
    if (!m_doc || !doc) return setDocument(doc);
    disconnect(m_doc, nullptr, this, nullptr);
    m_doc = doc;
    connect(m_doc, &PdfDocument::structureChanged, this, &PdfView::onStructureChanged);
    connect(m_doc, &PdfDocument::pageChanged, this, &PdfView::onPageChanged);
    connect(m_doc, &PdfDocument::formInvalidated, this, &PdfView::onPageChanged);
    const int n = m_doc->pageCount();
    for (auto it = m_cache.begin(); it != m_cache.end();) {
        if (it.key() >= n) it = m_cache.erase(it);
        else it->scale = -1, ++it;
    }
    for (auto it = m_detail.begin(); it != m_detail.end();) {
        if (it.key() >= n) it = m_detail.erase(it);
        else it->stale = true, ++it;
    }
    m_links.clear();
    m_hits.clear();
    m_selAnnot = m_selObj = -1;
    m_caret = Caret();
    clearSelection();
    m_currentPage = std::clamp(m_currentPage, 0, std::max(0, n - 1));
    relayout(true);
    m_renderTimer.start();
    viewport()->update();
}

// ------------------------------------------------------------------ geometry
double PdfView::pxPerPt() const { return m_zoom * logicalDpiX() / 72.0; }
double PdfView::renderScale() const { return pxPerPt() * devicePixelRatioF(); }

int PdfView::scrollX() const {
    const QScrollBar* h = horizontalScrollBar();
    return isRightToLeft() ? h->maximum() - h->value() : h->value();
}
int PdfView::scrollY() const { return verticalScrollBar()->value(); }

void PdfView::fitZoom() {
    if (!m_doc || m_pageSizes.isEmpty() || m_zoomMode == ZoomMode::Custom) return;
    const double dpiK = logicalDpiX() / 72.0;
    QSizeF ref = m_pageSizes.value(std::clamp(m_currentPage, 0, int(m_pageSizes.size()) - 1));
    double maxW = 0;
    for (const auto& s : std::as_const(m_pageSizes)) maxW = std::max(maxW, s.width());
    double w = (m_layout == LayoutMode::Facing ? 2 * maxW : maxW);
    int sbw = style()->pixelMetric(QStyle::PM_ScrollBarExtent);
    double availW = std::max(50, viewport()->width() - 2 * kMargin - (verticalScrollBar()->isVisible() ? 0 : sbw) -
                                       (m_layout == LayoutMode::Facing ? 2 : 0));  // (each half is rounded up)
    double availH = std::max(50, viewport()->height());  // edge to edge
    double z = availW / (w * dpiK);
    if (m_zoomMode == ZoomMode::FitPage) {
        const int first = firstOfRow(std::clamp(m_currentPage, 0, int(m_pageSizes.size()) - 1));
        for (int i = first; i < m_pageSizes.size() && firstOfRow(i) == first; ++i) ref = ref.expandedTo(m_pageSizes[i]);
        double rw = m_layout == LayoutMode::Facing ? 2 * ref.width() : ref.width();
        z = std::min(availW / (rw * dpiK), availH / (ref.height() * dpiK));
    }
    z = std::clamp(z, 0.05, 8.0);
    if (std::abs(z - m_zoom) > 1e-4) {
        m_zoom = z;
        emit zoomChanged(m_zoom);
    }
}

void PdfView::relayout(bool keepPosition) {
    // remember position (page + offset within it)
    int anchorPage = m_currentPage;
    double anchorFrac = 0;
    if (keepPosition && anchorPage >= 0 && anchorPage < m_pageRects.size()) {
        const QRectF& r = m_pageRects[anchorPage];
        anchorFrac = r.height() > 0 ? (scrollY() + kMargin - r.top()) / r.height() : 0;
    }
    m_pageSizes.clear();
    m_pageRects.clear();
    if (!m_doc) {
        m_contentSize = QSize();
        verticalScrollBar()->setRange(0, 0);
        horizontalScrollBar()->setRange(0, 0);
        return;
    }
    const int n = m_doc->pageCount();
    m_pageSizes.reserve(n);
    for (int i = 0; i < n; ++i) m_pageSizes << m_doc->pageSizeQuick(i);
    fitZoom();
    const double k = pxPerPt();
    double y = wholePages() ? 0 : kMargin, maxW = 0;
    m_pageRects.resize(n);
    m_slotTop.fill(0, n);
    // whole pages: each row has the window's height, so that nothing of the others is seen beside it
    const double windowH = viewport()->height();
    auto place = [&](int from, int to, double rowH) {
        if (!wholePages()) return rowH;
        const double slot = std::ceil(std::max(rowH, windowH) - 0.01);
        for (int i = from; i < to; ++i) {
            m_slotTop[i] = int(std::lround(y));
            m_pageRects[i].moveTop(y + (slot - m_pageRects[i].height()) / 2);
        }
        return slot;
    };
    if (m_layout == LayoutMode::Facing) {
        // the two pages touch at the spine, which is in the middle, so that a picture across both is whole
        // (a page alone stays on its own side: the cover of a Hebrew book is a left page)
        for (const QSizeF& z : std::as_const(m_pageSizes)) maxW = std::max(maxW, 2 * z.width() * k);
        const double spine = kMargin + std::ceil(maxW / 2);
        maxW = 2 * std::ceil(maxW / 2);
        for (int i = 0; i < n;) {
            double rowH = 0;
            int e = i;
            for (; e < n && firstOfRow(e) == i; ++e) {
                const QSizeF z = m_pageSizes[e] * k;
                m_pageRects[e] = QRectF(onRightSide(e) ? spine : spine - z.width(), y, z.width(), z.height());
                rowH = std::max(rowH, z.height());
            }
            y += place(i, e, rowH) + kGap;
            i = e;
        }
    } else {
        for (int i = 0; i < n; ++i) {
            QSizeF s = m_pageSizes[i] * k;
            m_pageRects[i] = QRectF(0, y, s.width(), s.height());
            maxW = std::max(maxW, s.width());
            y += place(i, i + 1, s.height()) + kGap;
        }
    }
    // center every row inside the content width
    const double contentW = maxW + 2 * kMargin;
    if (m_layout != LayoutMode::Facing) {
        for (auto& r : m_pageRects) r.moveLeft((contentW - r.width()) / 2);
    }
    m_contentSize = QSize(int(std::ceil(contentW)), int(std::ceil(y - kGap + (wholePages() ? 0 : kMargin))));
    QSize vp = viewport()->size();
    verticalScrollBar()->setPageStep(vp.height());
    horizontalScrollBar()->setPageStep(vp.width());
    verticalScrollBar()->setRange(0, std::max(0, m_contentSize.height() - vp.height()));
    horizontalScrollBar()->setRange(0, std::max(0, m_contentSize.width() - vp.width()));
    if (keepPosition && anchorPage >= 0 && anchorPage < n) {
        const QRectF& r = m_pageRects[anchorPage];
        verticalScrollBar()->setValue(wholePages() ? m_slotTop[anchorPage] : int(r.top() + anchorFrac * r.height() - kMargin));
    }
    m_links.clear();
    m_renderTimer.start();
}

QRectF PdfView::pageRectViewport(int page) const {
    if (page < 0 || page >= m_pageRects.size()) return {};
    QRectF r = m_pageRects[page];
    double offX = std::max(0, (viewport()->width() - m_contentSize.width()) / 2);
    return r.translated(offX - scrollX(), -scrollY());
}

QPointF PdfView::toViewport(int page, QPointF pt) const {
    QRectF r = pageRectViewport(page);
    return r.topLeft() + pt * pxPerPt();
}

QRectF PdfView::toViewport(int page, const QRectF& ptRect) const {
    return QRectF(toViewport(page, ptRect.topLeft()), ptRect.size() * pxPerPt());
}

int PdfView::pageAtViewport(QPoint p, QPointF* ptOut, bool clamp) const {
    int best = -1;
    double bestDist = 1e18;
    for (int i : visiblePages()) {
        QRectF r = pageRectViewport(i);
        if (r.contains(p)) {
            best = i;
            bestDist = 0;
            break;
        }
        if (clamp) {
            double dy = p.y() < r.top() ? r.top() - p.y() : (p.y() > r.bottom() ? p.y() - r.bottom() : 0);
            double dx = p.x() < r.left() ? r.left() - p.x() : (p.x() > r.right() ? p.x() - r.right() : 0);
            double d = dx + dy;
            if (d < bestDist) {
                bestDist = d;
                best = i;
            }
        }
    }
    if (best >= 0 && ptOut) {
        QRectF r = pageRectViewport(best);
        QPointF pt = (QPointF(p) - r.topLeft()) / pxPerPt();
        if (clamp) {
            pt.setX(std::clamp(pt.x(), 0.0, m_pageSizes[best].width()));
            pt.setY(std::clamp(pt.y(), 0.0, m_pageSizes[best].height()));
        }
        *ptOut = pt;
    }
    return best;
}

QList<int> PdfView::visiblePages() const {
    QList<int> out;
    if (m_pageRects.isEmpty()) return out;
    const double top = scrollY(), bottom = top + viewport()->height();
    // binary search first row intersecting
    auto it = std::lower_bound(m_pageRects.begin(), m_pageRects.end(), top,
                               [](const QRectF& r, double v) { return r.bottom() < v; });
    int i = std::max(0, int(it - m_pageRects.begin()) - 2);  // (pages side by side may be of different heights)
    for (; i < m_pageRects.size(); ++i) {
        const QRectF& r = m_pageRects[i];
        if (r.top() > bottom) {
            break;
        }
        if (r.bottom() >= top) out << i;
    }
    return out;
}

// ------------------------------------------------------------------ navigation / zoom
void PdfView::goToPage(int page, double yPt) {
    if (!m_doc || m_pageRects.isEmpty()) return;
    page = std::clamp(page, 0, int(m_pageRects.size()) - 1);
    if (wholePages()) {
        const bool other = m_currentPage != page;
        const QSizeF was = m_pageSizes.value(m_currentPage);
        m_currentPage = page;
        if (was != m_pageSizes.value(page)) relayout(true);  // pages of another size are fitted anew
        if (m_scrollAnim) m_scrollAnim->stop();
        verticalScrollBar()->setValue(m_slotTop.value(page));
        m_currentPage = page;
        if (other) emit currentPageChanged(page);
        viewport()->update();
        return;
    }
    const QRectF& r = m_pageRects[page];
    double y = r.top() - kMargin;
    if (yPt >= 0) y = r.top() + yPt * pxPerPt() - viewport()->height() / 3.0;
    verticalScrollBar()->setValue(int(y));
    if (m_currentPage != page) {
        m_currentPage = page;
        emit currentPageChanged(page);
    }
    viewport()->update();
}

double PdfView::viewTopPt() const {
    if (m_pageRects.isEmpty() || m_currentPage < 0 || m_currentPage >= m_pageRects.size()) return 0;
    return std::max(0.0, (verticalScrollBar()->value() - m_pageRects[m_currentPage].top()) / pxPerPt());
}

int PdfView::firstOfRow(int page) const {
    if (m_layout != LayoutMode::Facing) return page;
    if (m_cover) return page <= 0 ? 0 : (page - 1) / 2 * 2 + 1;
    return page / 2 * 2;
}

void PdfView::nextPage() {
    int p = m_currentPage + 1;
    while (p < m_pageRects.size() && firstOfRow(p) == firstOfRow(m_currentPage)) ++p;
    if (p < m_pageRects.size()) goToPage(p);
}
void PdfView::prevPage() { goToPage(firstOfRow(std::max(0, firstOfRow(m_currentPage) - 1))); }

void PdfView::turnPages(int rows) {
    for (; rows > 0; --rows) nextPage();
    for (; rows < 0; ++rows) prevPage();
}

void PdfView::showPlace(int page, const QRectF& rect) {
    if (!m_doc || page < 0 || page >= m_pageRects.size()) return;
    const QRectF vr = toViewport(page, rect);
    if (viewport()->rect().adjusted(0, 20, 0, -20).contains(vr.center().toPoint())) return;
    goToPage(page, rect.top());
    // to the side, when only a part of the page's width is seen
    const QRectF now = toViewport(page, rect);
    if (now.left() < 0 || now.right() > viewport()->width()) {
        const int dx = int(now.center().x() - viewport()->width() / 2.0);
        horizontalScrollBar()->setValue(horizontalScrollBar()->value() + (isRightToLeft() ? -dx : dx));
    }
}

void PdfView::setZoom(double z, QPoint anchor) {
    z = std::clamp(z, 0.05, 8.0);
    if (anchor.x() < 0) anchor = viewport()->rect().center();
    QPointF pt;
    int page = pageAtViewport(anchor, &pt, true);
    m_zoomMode = ZoomMode::Custom;
    m_zoom = z;
    relayout(false);
    if (page >= 0) {
        QRectF r = m_pageRects[page];
        double offX = std::max(0, (viewport()->width() - m_contentSize.width()) / 2);
        double cx = r.left() + pt.x() * pxPerPt() + offX - anchor.x();
        double cy = r.top() + pt.y() * pxPerPt() - anchor.y();
        verticalScrollBar()->setValue(int(cy));
        int hx = int(cx);
        horizontalScrollBar()->setValue(isRightToLeft() ? horizontalScrollBar()->maximum() - hx : hx);
    }
    emit zoomChanged(m_zoom);
    viewport()->update();
}

void PdfView::setZoomMode(ZoomMode m) {
    m_zoomMode = m;
    relayout(true);
    emit zoomChanged(m_zoom);
    viewport()->update();
}

void PdfView::zoomIn() {
    for (double s : kZoomSteps)
        if (s > m_zoom + 1e-3) return setZoom(s);
}

void PdfView::zoomOut() {
    for (int i = int(std::size(kZoomSteps)) - 1; i >= 0; --i)
        if (kZoomSteps[i] < m_zoom - 1e-3) return setZoom(kZoomSteps[i]);
}

void PdfView::setLayoutMode(LayoutMode m) {
    m_layout = m;
    relayout(true);
    viewport()->update();
}

void PdfView::setBook(bool rtl, bool coverAlone) {
    if (rtl == m_bookRtl && coverAlone == m_cover) return;
    m_bookRtl = rtl;
    m_cover = coverAlone;
    if (m_layout != LayoutMode::Facing) return;
    relayout(true);
    viewport()->update();
}

// the tools that begin with selecting words
static bool selectsText(PdfView::Tool t) {
    using Tool = PdfView::Tool;
    return t == Tool::Select || t == Tool::Highlight || t == Tool::Underline || t == Tool::Strikeout || t == Tool::ReplaceText || t == Tool::CommentText;
}

static proof::Kind kindOf(PdfView::Tool t) {
    switch (t) {
    case PdfView::Tool::Underline: return proof::Kind::Underline;
    case PdfView::Tool::Strikeout: return proof::Kind::Strike;
    case PdfView::Tool::ReplaceText: return proof::Kind::Replace;
    case PdfView::Tool::InsertText: return proof::Kind::Insert;
    case PdfView::Tool::CommentText: return proof::Kind::CommentOn;
    case PdfView::Tool::Note: return proof::Kind::Note;
    default: return proof::Kind::Highlight;
    }
}

void PdfView::setTool(Tool t) {
    if (m_tool == t) return;
    m_painter = Painter::Off;
    if (m_textEditor) endTextEdit(true);
    finishTextBox();
    m_tool = t;
    m_rubber = QRect();
    m_inkStroke.clear();
    m_selObj = -1;
    if (!selectsText(t)) clearSelection();
    m_caret = Caret();
    updateCursor(viewport()->mapFromGlobal(QCursor::pos()));
    emit toolChanged(t);
    viewport()->update();
}

void PdfView::setProofing(bool on) {
    m_proofing = on;
    m_caret = Caret();
    viewport()->update();
}

void PdfView::setPendingMark(const proof::Mark* mark) {
    m_pending = mark ? std::make_unique<proof::Mark>(*mark) : nullptr;
    viewport()->update();
}

// The place between two letters that is nearest to a point
PdfView::Caret PdfView::caretAt(int page, QPointF pt) const {
    Caret c;
    if (!m_doc || page < 0) return c;
    const int ci = m_doc->charIndexAt(page, pt, 6.0);
    if (ci < 0) return c;
    // the height of the word, not of the one letter (a comma, a yod)
    const int n = m_doc->charCount(page);
    const QVector<QRectF> one = m_doc->textRects(page, ci, 1);
    if (one.isEmpty()) return c;
    QRectF r = one.first();
    for (int i = std::max(0, ci - 4); i < std::min(n, ci + 5); ++i)
        for (const QRectF& o : m_doc->textRects(page, i, 1))
            if (o.center().y() > r.top() - r.height() && o.center().y() < r.bottom() + r.height() && std::abs(o.center().x() - r.center().x()) < 6 * std::max(6.0, r.height())) {
                r.setTop(std::min(r.top(), o.top()));
                r.setBottom(std::max(r.bottom(), o.bottom()));
            }
    c.page = page;
    c.at = QPointF(pt.x() < one.first().center().x() ? one.first().left() : one.first().right(), r.center().y());
    c.height = r.height();
    return c;
}

// Which side of the letter the point is on: the index of the letter that follows that gap
int PdfView::gapAt(int page, int letter, QPointF pt) const {
    auto box = [&](int i) { return m_doc->textRects(page, i, 1).value(0); };
    const QRectF r = box(letter);
    if (r.isEmpty()) return letter;
    // do the letters go to the left here? (some files keep Hebrew from its last letter to its first)
    bool leftwards = false;
    for (int step : {1, -1, 2, -2}) {
        const QRectF o = letter + step >= 0 ? box(letter + step) : QRectF();
        if (o.isEmpty() || o.center().y() < r.top() - r.height() || o.center().y() > r.bottom() + r.height() || std::abs(o.center().x() - r.center().x()) < 0.1) continue;
        leftwards = (o.center().x() < r.center().x()) == (step > 0);
        break;
    }
    return (pt.x() < r.center().x()) == leftwards ? letter + 1 : letter;
}

// A number or foreign words in a Hebrew line are read the other way: the first and the last letter of the piece that
// `letter` belongs to; (-1, -1): it is not such a letter
QPair<int, int> PdfView::foreignRun(int page, int letter) const {
    const QPair<int, int> none(-1, -1);
    auto dir = [&](int i) {
        const QString t = i < 0 || std::abs(i - letter) > 60 ? QString() : m_doc->textRange(page, i, 1);
        if (t.isEmpty() || t[0] == '\n' || t[0] == '\r') return 'x';
        const auto d = t[0].direction();
        return d == QChar::DirL || d == QChar::DirEN || d == QChar::DirAN ? 'l' : d == QChar::DirR || d == QChar::DirAL ? 'r' : 'n';
    };
    // the point after "4" in "סעיף 4." is kept before it, and goes with it
    auto place = [&](int i) { return m_doc->textRects(page, i, 1).value(0).center().x(); };
    auto sign = [&](int i) { return i >= 0 && dir(i) == 'n' && !m_doc->textRange(page, i, 1).trimmed().isEmpty(); };
    if (sign(letter) && dir(letter + 1) == 'l' && place(letter + 1) > place(letter)) ++letter;
    if (dir(letter) != 'l') return none;
    int a = letter, b = letter;
    char before = 'x', after = 'x';
    for (int k = letter - 1;; --k)
        if (const char d = dir(k); d == 'l') a = k;
        else if (d != 'n') {
            before = d;
            break;
        }
    for (int k = letter + 1;; ++k)
        if (const char d = dir(k); d == 'l') b = k;
        else if (d != 'n') {
            after = d;
            break;
        }
    if (before != 'r' && after != 'r') return none;
    while (sign(a - 1) && place(a - 1) < place(a)) --a;
    // (some files keep Hebrew from its last letter to its first; there nothing is turned)
    const QRectF first = m_doc->textRects(page, a, 1).value(0), last = m_doc->textRects(page, b, 1).value(0);
    if (first.isEmpty() || last.isEmpty() || first.center().x() > last.center().x()) return none;
    for (int k : {b + 1, b + 2, b + 3})
        if (dir(k) == 'r') return m_doc->textRects(page, k, 1).value(0).center().x() < first.center().x() || after != 'r' ? qMakePair(a, b) : none;
    return qMakePair(a, b);
}

// The end of the selected words, in the direction they are read
PdfView::Caret PdfView::caretAfterSelection() const {
    Caret c;
    const QVector<QRectF> rects = selectionRects();
    if (rects.isEmpty()) return c;
    bool rtl = false;
    for (QChar ch : selectedText()) {
        const auto d = ch.direction();
        if (d == QChar::DirR || d == QChar::DirAL) rtl = true;
        else if (d != QChar::DirL) continue;
        break;
    }
    QRectF last = rects.first();
    for (const QRectF& r : rects)
        if (r.center().y() > last.bottom()) last = r;
    for (const QRectF& r : rects)
        if (r.center().y() > last.top() && r.center().y() < last.bottom() && (rtl ? r.left() < last.left() : r.right() > last.right())) last = r;
    c.page = m_selPage;
    c.at = QPointF(rtl ? last.left() : last.right(), last.center().y());
    c.height = last.height();
    return c;
}

static bool wordLetter(QChar c) {
    return c.isLetterOrNumber() || c.isMark() || c == QLatin1Char('\'') || c == QLatin1Char('"') || c == QChar(0x5F3) || c == QChar(0x5F4) || c == QChar(0x2019);
}

void PdfView::selectWholeWords() {
    if (!hasSelection()) return;
    const QString text = m_doc->pageText(m_selPage);
    int a = std::min(m_selStart, m_selEnd), b = std::max(m_selStart, m_selEnd);
    auto word = [&](int i) { return i >= 0 && i < text.size() && wordLetter(text[i]); };
    while (word(a) && word(a - 1)) --a;
    while (word(b) && word(b + 1)) ++b;
    m_selStart = a;
    m_selEnd = b;
}

bool PdfView::markSelection(proof::Kind kind, const QString& firstLetters) {
    if (!m_doc || !hasSelection()) return false;
    // vowel signs and Arabic letters change with the letters beside them: such a word is replaced as a whole
    const QString raw = selectedText();
    const bool joined = std::any_of(raw.begin(), raw.end(), [](QChar c) { return c.isMark() || c.direction() == QChar::DirAL; });
    if (kind == proof::Kind::Replace && joined) selectWholeWords();
    proof::Mark m;
    m.kind = kind;
    m.page = m_selPage;
    m.rects = selectionRects();
    m.text = firstLetters;
    const Caret c = caretAfterSelection();
    m.caret = c.at;
    m.lineHeight = c.height;
    if (kind == proof::Kind::Highlight) m.color = m_color;
    const QString about = selectedText();
    if (kind == proof::Kind::Insert) m.rects.clear();
    clearSelection();
    emit proofRequested(m, about);
    return true;
}

void PdfView::insertAt(const Caret& c, const QString& firstLetters) {
    if (c.page < 0) return;
    proof::Mark m;
    m.kind = proof::Kind::Insert;
    m.page = c.page;
    m.caret = c.at;
    m.lineHeight = c.height;
    m.text = firstLetters;
    m_caret = Caret();
    emit proofRequested(m, QString());
}

bool PdfView::applyToSelection(Tool t) {
    if (t == Tool::InsertText && !hasSelection() && m_caret.page >= 0) {
        insertAt(m_caret);
        return true;
    }
    if (t == Tool::InsertText || (selectsText(t) && t != Tool::Select)) return markSelection(kindOf(t));
    return false;
}

// Letters typed on the page belong to the correction (or to the form field), not to the keys that choose a tool
bool PdfView::event(QEvent* e) {
    if (e->type() == QEvent::ShortcutOverride) {
        auto* k = static_cast<QKeyEvent*>(e);
        const bool plain = !(k->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier));
        const bool typed = plain && !k->text().isEmpty() && k->text().at(0).isPrint();
        const bool proof = m_proofing && m_tool == Tool::Select && (hasSelection() || m_caret.page >= 0) && (typed || k->key() == Qt::Key_Delete || k->key() == Qt::Key_Insert);
        if (proof || (typed && m_doc && m_doc->formHasFocus())) {
            e->accept();
            return true;
        }
    }
    return QAbstractScrollArea::event(e);
}

void PdfView::refresh() {
    m_cache.clear();
    m_detail.clear();
    m_links.clear();
    relayout(true);
    viewport()->update();
}

// ------------------------------------------------------------------ search / selection
void PdfView::setMarks(const QVector<Mark>& marks) {
    m_marks = marks;
    viewport()->update();
}

void PdfView::setCurrentMarkGroup(int group) {
    m_currentMarkGroup = group;
    viewport()->update();
}

void PdfView::setSearchHits(const QVector<SearchHit>& hits, int current) {
    m_hits = hits;
    setCurrentHit(current);
}

void PdfView::setCurrentHit(int index) {
    m_currentHit = index;
    if (index >= 0 && index < m_hits.size()) {
        const SearchHit& h = m_hits[index];
        QRectF r = h.rects.isEmpty() ? QRectF() : h.rects.first();
        QRectF vr = toViewport(h.page, r);
        if (!viewport()->rect().contains(vr.toRect())) goToPage(h.page, r.top());
        if (m_currentPage != h.page) {
            m_currentPage = h.page;
            emit currentPageChanged(h.page);
        }
    }
    viewport()->update();
}

QString PdfView::selectedText() const {
    if (!hasSelection() || !m_doc) return {};
    int a = std::min(m_selStart, m_selEnd), b = std::max(m_selStart, m_selEnd);
    return m_doc->readableRange(m_selPage, a, b - a + 1);
}

QVector<QRectF> PdfView::selectionRects() const {
    if (!hasSelection() || !m_doc) return {};
    int a = std::min(m_selStart, m_selEnd), b = std::max(m_selStart, m_selEnd);
    return m_doc->textRects(m_selPage, a, b - a + 1);
}

void PdfView::clearSelection() {
    bool had = hasSelection();
    m_selPage = m_selStart = m_selEnd = -1;
    m_selOne = false;
    if (had) emit selectionChanged();
    viewport()->update();
}

void PdfView::selectAllOnPage() {
    if (!m_doc) return;
    int n = m_doc->charCount(m_currentPage);
    if (n <= 0) return;
    m_selPage = m_currentPage;
    m_selStart = 0;
    m_selEnd = n - 1;
    emit selectionChanged();
    viewport()->update();
}

void PdfView::copySelection() {
    if (!hasSelection()) return;
    if (m_doc && !(m_doc->permissions() & (1 << 4)) && m_doc->isEncrypted()) {
        emit statusMessage(tr("The document's author does not allow copying text."));
        return;
    }
    QApplication::clipboard()->setText(selectedText());
    emit statusMessage(tr("Text copied"));
}

void PdfView::addRedactionMarks(const QMap<int, QVector<QRectF>>& marks) {
    for (auto it = marks.cbegin(); it != marks.cend(); ++it) m_redactions[it.key()] += it.value();
    emit redactionMarksChanged();
    viewport()->update();
}

void PdfView::clearRedactionMarks() {
    m_redactions.clear();
    emit redactionMarksChanged();
    viewport()->update();
}

int PdfView::selectedAnnotation(int* page) const {
    if (page) *page = m_selAnnotPage;
    return m_selAnnot;
}

void PdfView::selectAnnotation(int page, int index) {
    m_selAnnotPage = index >= 0 ? page : -1;
    m_selAnnot = index;
    m_annotGrab = 0;
    viewport()->update();
}

// Text boxes, shapes and notes can be moved; text boxes and shapes resized as well.
bool PdfView::annotMovable(int page, int index, QRectF* rect, bool* resizable) const {
    if (!m_doc || page < 0 || index < 0) return false;
    for (const auto& a : m_doc->annotations(page))
        if (a.index == index) {
            const bool layer = !a.layer.isEmpty();
            const bool shape = a.subtype == FPDF_ANNOT_SQUARE || a.subtype == FPDF_ANNOT_CIRCLE;
            const bool movable = layer || shape || a.subtype == FPDF_ANNOT_TEXT || a.subtype == FPDF_ANNOT_FREETEXT || a.subtype == FPDF_ANNOT_STAMP;
            if (rect) *rect = a.rect;
            if (resizable) *resizable = layer || shape || a.subtype == FPDF_ANNOT_FREETEXT;
            return movable;
        }
    return false;
}

// The selected annotation as a line (its ends in view coordinates), if it is a line layer.
bool PdfView::selectedLine(QPointF* a, QPointF* b, const QRectF& rect) const {
    if (!m_doc || m_selAnnot < 0 || m_selAnnotPage < 0) return false;
    for (const auto& an : m_doc->annotations(m_selAnnotPage))
        if (an.index == m_selAnnot) {
            tools::LineShape ln;
            if (!tools::decodeLineLayer(an.layer, rect.isNull() ? an.rect : rect, &ln)) return false;
            *a = ln.a;
            *b = ln.b;
            return true;
        }
    return false;
}

int PdfView::annotHandleAt(QPoint pos) const {
    // a line: its two ends are dragged, the line itself moves it
    QPointF la, lb;
    if (m_selAnnot >= 0 && selectedLine(&la, &lb)) {
        const QPointF va = toViewport(m_selAnnotPage, QRectF(la, QSizeF())).topLeft(), vb = toViewport(m_selAnnotPage, QRectF(lb, QSizeF())).topLeft();
        if (QLineF(va, pos).length() <= 9) return 6;
        if (QLineF(vb, pos).length() <= 9) return 7;
        const QLineF seg(va, vb);
        const double len2 = std::max(1.0, seg.length() * seg.length());
        const double t = std::clamp(QPointF::dotProduct(QPointF(pos) - va, vb - va) / len2, 0.0, 1.0);
        return QLineF(va + t * (vb - va), pos).length() <= 7 ? 1 : 0;
    }
    QRectF r;
    bool resizable = false;
    if (m_selAnnot < 0 || !annotMovable(m_selAnnotPage, m_selAnnot, &r, &resizable)) return 0;
    const QRectF vr = toViewport(m_selAnnotPage, r);
    if (resizable) {
        const QPointF corners[4] = {vr.topLeft(), vr.topRight(), vr.bottomRight(), vr.bottomLeft()};
        const QPointF sides[4] = {QPointF(vr.center().x(), vr.top()), QPointF(vr.right(), vr.center().y()), QPointF(vr.center().x(), vr.bottom()),
                                  QPointF(vr.left(), vr.center().y())};
        int best = 0;
        double bestDist = 9.5;
        for (int k = 0; k < 4; ++k) {  // the nearest handle (a short box has corners and sides close together)
            if (QLineF(corners[k], pos).length() < bestDist) {
                bestDist = QLineF(corners[k], pos).length();
                best = 2 + k;
            }
            if (QLineF(sides[k], pos).length() <= bestDist) {
                bestDist = QLineF(sides[k], pos).length();
                best = 10 + k;
            }
        }
        if (best) return best;
        // a layer Yeria made can be turned
        for (const auto& a : m_doc->annotations(m_selAnnotPage))
            if (a.index == m_selAnnot && !a.layer.isEmpty() && QLineF(QPointF(vr.center().x(), vr.top() - 26), pos).length() <= 10) return 9;
    }
    return vr.adjusted(-3, -3, 3, 3).contains(pos) ? 1 : 0;
}

void PdfView::selectParagraphAsBox(const textedit::Paragraph& para) {
    if (!para.valid()) return;
    if (m_textEditor) endTextEdit(false);
    setTool(Tool::EditObjects);
    selectObject(para.page(), para.lines.first().objects.first());
    emit statusMessage(tr("The text is a box now: drag it, its sides re-wrap it, its corners enlarge it, the round handle turns it."));
}

// The handles of the selected object: 2..5 corners, 10..13 sides, 9 the round handle that turns it.
int PdfView::objHandleAt(QPoint pos) const {
    if (m_selObj < 0) return 0;
    const QRectF vr = toViewport(m_selObjPage, m_selObjRect);
    const QPointF turn(vr.center().x(), vr.top() - 26);
    if (QLineF(turn, pos).length() <= 10) return 9;
    // the nearest handle (on a short box, a corner and a side are close together)
    const QPointF corners[4] = {vr.topLeft(), vr.topRight(), vr.bottomRight(), vr.bottomLeft()};
    const QPointF sides[4] = {QPointF(vr.center().x(), vr.top()), QPointF(vr.right(), vr.center().y()), QPointF(vr.center().x(), vr.bottom()),
                              QPointF(vr.left(), vr.center().y())};
    int best = 0;
    double bestDist = 9.5;
    for (int k = 0; k < 4; ++k) {
        const double dc = QLineF(corners[k], pos).length();
        if (dc < bestDist) {
            bestDist = dc;
            best = 2 + k;
        }
        if (m_selPara.valid() && (k == 0 || k == 2)) continue;  // text: only its width changes
        const double ds = QLineF(sides[k], pos).length();
        if (ds <= bestDist) {
            bestDist = ds;
            best = 10 + k;
        }
    }
    return best;
}

void PdfView::selectObject(int page, int index) {
    m_selObjPage = index >= 0 ? page : -1;
    m_selObj = index;
    m_objDrag = QPointF();
    m_objGrab = 0;
    m_selObjType = 0;
    m_selGroup.clear();
    if (index >= 0) {
        const auto objs = m_doc->pageObjects(page);
        for (const auto& o : objs)
            if (o.index == index) {
                m_selObjRect = o.rect;
                m_selObjType = o.type;
            }
        m_selGroup = {index};
        m_selPara = textedit::Paragraph();
        // a piece of text: the whole paragraph it belongs to, as Acrobat's text box
        if (m_selObjType == FPDF_PAGEOBJ_TEXT) {
            const textedit::Paragraph para = textedit::paragraphAt(*m_doc, page, m_selObjRect.center());
            bool has = false;
            for (const auto& l : para.lines) has = has || l.objects.contains(index);
            if (para.valid() && has) {
                m_selPara = para;
                m_selGroup.clear();
                for (const auto& l : para.lines) m_selGroup += l.objects + l.underlines;
                // the number or bullet of a list item goes with it (it is often drawn apart, beside the words)
                for (const auto& o : objs) {
                    if (o.type != FPDF_PAGEOBJ_TEXT || m_selGroup.contains(o.index)) continue;
                    for (const auto& l : para.lines) {
                        const double size = l.fontSize;
                        const double gap = std::max(o.rect.left() - l.viewRect.right(), l.viewRect.left() - o.rect.right());
                        if (std::abs(o.rect.center().y() - l.viewRect.center().y()) < size * 0.5 && gap < size * 3 && o.rect.width() < size * 3) {
                            m_selGroup << o.index;
                            break;
                        }
                    }
                }
                for (const auto& o : objs)
                    if (m_selGroup.contains(o.index)) m_selObjRect = m_selObjRect.united(o.rect);
            }
        }
    }
    viewport()->update();
}

void PdfView::commitObjectMove() {
    if (m_selObj < 0 || m_objDrag.manhattanLength() < 0.01) return;
    const QPointF d = m_objDrag;
    m_objDrag = QPointF();
    m_selObjRect.translate(d);
    m_doc->transformPageObjects(m_selObjPage, m_selGroup, QTransform::fromTranslate(d.x(), d.y()), tr("Move object"));
}

// Right-click on a picture, a drawing or a piece of text with "Edit objects": what can be done to it
void PdfView::objectMenu(int page, QPoint globalPos) {
    const int i = m_selObj;
    QMenu m(this);
    const bool image = m_selObjType == FPDF_PAGEOBJ_IMAGE;
    QAction* left = m.addAction(Icons::get("rotate"), tr("Rotate left"));
    QAction* right = m.addAction(Icons::get("rotate-clockwise"), tr("Rotate right"));
    QAction* flipH = m.addAction(tr("Flip left to right"));
    QAction* flipV = m.addAction(tr("Flip upside down"));
    m.addSeparator();
    QAction* front = m.addAction(tr("Bring to front"));
    QAction* back = m.addAction(tr("Send to back (behind the text)"));
    m.addSeparator();
    const bool onePicture = image && m_selGroup.size() <= 1;
    QAction* replace = onePicture ? m.addAction(Icons::get("photo"), tr("Replace picture...")) : nullptr;
    QAction* save = onePicture ? m.addAction(Icons::get("photo-down"), tr("Save picture as...")) : nullptr;
    if (onePicture) m.addSeparator();
    QAction* del = m.addAction(Icons::get("trash"), tr("Delete"));
    QAction* got = m.exec(globalPos);
    if (!got) return;
    const QPointF c = m_selObjRect.center();
    if (got == left || got == right) {
        // a quarter turn about the middle (on the screen y goes down: +90 is clockwise)
        const QTransform t = got == right ? QTransform(0, 1, -1, 0, c.x() + c.y(), c.y() - c.x()) : QTransform(0, -1, 1, 0, c.x() - c.y(), c.y() + c.x());
        m_doc->transformPageObjects(page, m_selGroup, t, tr("Rotate object"));
    } else if (got == flipH || got == flipV) {
        const QTransform t = got == flipH ? QTransform(-1, 0, 0, 1, 2 * c.x(), 0) : QTransform(1, 0, 0, -1, 0, 2 * c.y());
        m_doc->transformPageObjects(page, m_selGroup, t, tr("Flip object"));
    } else if (got == front || got == back) {
        const QVector<int> now = m_doc->restackPageObjects(page, m_selGroup, got == front);
        if (!now.isEmpty()) selectObject(page, now.first());
        return;
    } else if (got == replace) {
        const QString f = QFileDialog::getOpenFileName(this, tr("Replace picture"), QString(),
                                                       tr("Images (*.png *.jpg *.jpeg *.bmp *.gif *.webp *.tif *.tiff)"));
        if (f.isEmpty()) return;
        QImageReader r(f);
        r.setAutoTransform(true);
        if (!m_doc->replacePageObjectImage(page, i, r.read())) QMessageBox::warning(this, tr("Replace picture"), tr("Cannot read the image."));
    } else if (got == save) {
        const QImage img = m_doc->pageObjectImage(page, i);
        const QString f = QFileDialog::getSaveFileName(this, tr("Save picture as"), tr("picture") + QStringLiteral(".png"),
                                                       tr("PNG image (*.png);;JPEG image (*.jpg)"));
        if (f.isEmpty()) return;
        if (img.isNull() || !img.save(f)) QMessageBox::warning(this, tr("Save picture as"), tr("The picture could not be saved."));
        else emit statusMessage(tr("Picture saved"));
        return;
    } else if (got == del) {
        deleteSelected();
        return;
    }
    // its new box (the line of text is found again from the first object, whose index is the same)
    selectObject(page, i);
}

void PdfView::deleteSelected() {
    if (!m_doc) return;
    if (m_selAnnot >= 0) {
        int p = m_selAnnotPage, i = m_selAnnot;
        m_selAnnot = m_selAnnotPage = -1;
        m_doc->removeAnnotation(p, i);
    } else if (m_selObj >= 0) {
        const int p = m_selObjPage;
        const QVector<int> group = m_selGroup.isEmpty() ? QVector<int>{m_selObj} : m_selGroup;
        m_selObj = m_selObjPage = -1;
        m_selGroup.clear();
        m_doc->removePageObjects(p, group);
    }
    viewport()->update();
}

// ------------------------------------------------------------------ rendering
void PdfView::requestRenders() {
    if (!m_doc) return;
    RenderWorker* w = RenderWorker::instance();
    w->clear(quintptr(this));
    QList<int> vis = visiblePages();
    const double scale = renderScale();
    QList<int> want = vis;
    if (!vis.isEmpty()) {  // prefetch neighbours
        if (vis.first() > 0) want.prepend(vis.first() - 1);
        if (vis.last() + 1 < m_pageRects.size()) want.prepend(vis.last() + 1);
    }
    // the last request is rendered first: queue neighbours first, the centre page last
    std::stable_sort(vis.begin(), vis.end(), [this](int a, int b) {
        return std::abs(a - m_currentPage) > std::abs(b - m_currentPage);
    });
    QList<int> ordered;
    for (int p : want)
        if (!vis.contains(p)) ordered << p;
    ordered += vis;
    // Order matters: the worker renders the newest request first. Whole pages go in first,
    // then the sharp detail of visible pages, so the detail of the centre page comes first.
    for (int p : ordered) {
        const bool tiled = isTiled(p, scale);
        const double s = tiled ? baseScale(p) : scale;
        auto it = m_cache.constFind(p);
        if (it != m_cache.constEnd() && std::abs(it->scale - s) < 1e-3) continue;
        w->request({quintptr(this), m_doc->core(), p, s, true, QRect(), m_pageColors});
    }
    for (int p : std::as_const(vis)) {
        if (!isTiled(p, scale)) {
            m_detail.remove(p);
            continue;
        }
        auto it = m_detail.constFind(p);
        if (it != m_detail.constEnd() && !it->stale && std::abs(it->scale - scale) < 1e-3
            && it->clip.contains(neededClip(p, scale, 0)))
            continue;
        w->request({quintptr(this), m_doc->core(), p, scale, true, neededClip(p, scale, 0.5), m_pageColors});
    }
    for (auto it = m_detail.begin(); it != m_detail.end();) {  // detail is only kept for visible pages
        if (!vis.contains(it.key())) it = m_detail.erase(it);
        else ++it;
    }
    evictCache();
}

void PdfView::evictCache() {
    const qint64 limit = qint64(Settings::instance().cacheMegabytes()) * 1024 * 1024;
    qint64 total = 0;
    for (const auto& e : std::as_const(m_cache)) total += e.image.sizeInBytes();
    if (total <= limit) return;
    QList<int> keys = m_cache.keys();
    std::sort(keys.begin(), keys.end(), [this](int a, int b) { return std::abs(a - m_currentPage) > std::abs(b - m_currentPage); });
    QList<int> vis = visiblePages();
    for (int k : keys) {
        if (total <= limit) break;
        if (vis.contains(k)) continue;
        total -= m_cache[k].image.sizeInBytes();
        m_cache.remove(k);
    }
}

// Pages bigger than this on screen are drawn from a fixed low-resolution backdrop plus a
// sharp render of just the visible part: fast and light on memory at any zoom.
static constexpr double kTileThresholdPx = 12e6;
static constexpr double kBasePx = 4e6;

bool PdfView::isTiled(int page, double scale) const {
    QSizeF px = m_pageSizes.value(page) * scale;
    return px.width() * px.height() > kTileThresholdPx;
}

double PdfView::baseScale(int page) const {
    QSizeF pt = m_pageSizes.value(page);
    double area = std::max(1.0, pt.width() * pt.height());
    return std::sqrt(kBasePx / area);
}

QRect PdfView::neededClip(int page, double scale, double margin) const {
    QRectF r = pageRectViewport(page);
    QRectF vp = QRectF(viewport()->rect());
    vp.adjust(-vp.width() * margin / 2, -vp.height() * margin / 2, vp.width() * margin / 2, vp.height() * margin / 2);
    QRectF local = r.intersected(vp).translated(-r.topLeft());
    if (local.isEmpty()) return {};
    // logical px -> device px at `scale` (the page rect is pxPerPt per point; scale includes the dpr)
    const double k = scale / pxPerPt();
    QRect clip = QRectF(local.x() * k, local.y() * k, local.width() * k, local.height() * k).toAlignedRect();
    QSizeF full = m_pageSizes.value(page) * scale;
    return clip.intersected(QRect(0, 0, int(std::lround(full.width())), int(std::lround(full.height()))));
}

void PdfView::onRendered(quintptr client, const void* core, int page, double scale, const QImage& img, const QRect& clip) {
    if (client != quintptr(this) || !m_doc || core != m_doc->core().get() || img.isNull()) return;
    if (!clip.isEmpty()) {
        if (std::abs(scale - renderScale()) > 1e-3) return;  // zoom changed meanwhile
        m_detail[page] = {img, scale, clip};
        viewport()->update();
        return;
    }
    m_cache[page] = {img, scale};
    QRectF r = pageRectViewport(page);
    if (r.intersects(viewport()->rect())) viewport()->update(r.toAlignedRect().adjusted(-2, -2, 2, 2));
}

void PdfView::onStructureChanged() {
    m_cache.clear();
    m_detail.clear();
    m_links.clear();
    m_selAnnot = m_selObj = -1;
    m_caret = Caret();
    clearSelection();
    relayout(true);
    if (m_currentPage >= m_pageRects.size()) m_currentPage = std::max(0, int(m_pageRects.size()) - 1);
    viewport()->update();
}

void PdfView::onPageChanged(int page) {
    // keep the stale image visible until the new one arrives (no flicker)
    if (m_cache.contains(page)) m_cache[page].scale = -1;
    if (m_detail.contains(page)) m_detail[page].stale = true;
    m_links.remove(page);
    if (m_doc && m_selAnnotPage == page && m_selAnnot >= m_doc->annotations(page).size()) m_selAnnot = m_selAnnotPage = -1;
    if (page < m_pageSizes.size() && m_doc) {
        QSizeF s = m_doc->pageSizeQuick(page);
        if (s != m_pageSizes[page]) {
            relayout(true);
            return;
        }
    }
    m_renderTimer.start();
    viewport()->update();
}

void PdfView::beginTextBox(int page, const QRectF& box, bool newBox, int replaceIndex, const QString& text, const tools::TextStyle& style,
                           int growLeft) {
    finishTextBox();
    if (!m_doc || page < 0) return;
    m_selAnnot = m_selAnnotPage = -1;
    auto* ed = new TextBoxEditor(viewport(), page, replaceIndex, box, newBox, text, style, m_doc->pageSize(page), this, growLeft);
    m_boxEditor = ed;
    colourEditors();
    connect(ed, &TextBoxEditor::changed, this, [this] { viewport()->update(); });
    connect(ed, &TextBoxEditor::finished, this, [this] { QTimer::singleShot(0, this, &PdfView::finishTextBox); });
    viewport()->update();
    ed->place([this, page](const QRectF& r) { return toViewport(page, r); }, pxPerPt());
    ed->focus();
    emit statusMessage(tr("Type the text. Enter starts a new line; Esc or a click outside the box finishes."));
}

void PdfView::finishTextBox() {
    TextBoxEditor* ed = m_boxEditor;
    if (!ed) return;
    m_boxEditor = nullptr;
    const int page = ed->page(), replace = ed->replaceIndex();
    const QRectF rect = ed->boxRect();
    const QString text = ed->text();
    const QString style = tools::encodeTextStyle(ed->style());
    const bool unchanged = replace >= 0 && text == m_doc->annotations(page).value(replace).contents &&
                           style == m_doc->annotations(page).value(replace).layer && std::abs(rect.height() - ed->originalRect().height()) < 0.5;
    const bool empty = text.trimmed().isEmpty() && replace < 0;
    delete ed;
    setFocus();
    viewport()->update();
    if (!unchanged && !empty) emit textBoxCommitted(page, replace, rect, text, style);
}

void PdfView::paintEvent(QPaintEvent* e) {
    placeTextEditor();  // keeps an open text editor on its line while scrolling and zooming
    if (m_boxEditor) {
        const int pg = m_boxEditor->page();
        m_boxEditor->place([this, pg](const QRectF& r) { return toViewport(pg, r); }, pxPerPt());
    }
    QPainter p(viewport());
    const QPalette& pal = palette();
    QColor bg = pal.color(QPalette::Window).darker(pal.color(QPalette::Window).lightness() > 128 ? 112 : 80);
    if (currentLook().desk.isValid()) bg = currentLook().desk;  // the theme's desk under the pages
    p.fillRect(e->rect(), bg);
    if (!m_doc) return;
    const double scale = renderScale();
    bool needRender = false;
    // the shadows first: in an open book they do not fall on the page beside
    for (int i : visiblePages()) p.fillRect(pageRectViewport(i).translated(2, 3), QColor(0, 0, 0, 50));
    for (int i : visiblePages()) {
        QRectF r = pageRectViewport(i);
        if (!r.intersects(e->rect())) continue;
        p.fillRect(r, Qt::white);
        auto it = m_cache.constFind(i);
        const bool tiled = isTiled(i, scale);
        if (it != m_cache.constEnd()) {
            const bool exact = std::abs(it->scale - scale) < 1e-3;
            p.setRenderHint(QPainter::SmoothPixmapTransform, !exact);
            p.drawImage(r, it->image);
            if (!exact && (!tiled || std::abs(it->scale - baseScale(i)) > 1e-3)) needRender = true;
        } else {
            needRender = true;
        }
        if (tiled) {
            auto d = m_detail.constFind(i);
            if (d != m_detail.constEnd() && std::abs(d->scale - scale) < 1e-3) {
                const double k = pxPerPt() / scale;  // device px -> logical px
                QRectF target(r.x() + d->clip.x() * k, r.y() + d->clip.y() * k, d->clip.width() * k, d->clip.height() * k);
                p.setRenderHint(QPainter::SmoothPixmapTransform, false);
                p.drawImage(target, d->image);
                if (d->stale || !d->clip.contains(neededClip(i, scale, 0))) needRender = true;
            } else {
                needRender = true;
            }
        }
        p.setPen(QPen(QColor(0, 0, 0, 60), 1));
        p.setBrush(Qt::NoBrush);
        const QRectF edge = r.adjusted(-0.5, -0.5, 0.5, 0.5);
        if (m_layout != LayoutMode::Facing) p.drawRect(edge);
        else {  // no line at the spine: a picture across both pages is whole
            const bool right = onRightSide(i);
            p.drawLine(edge.topLeft(), edge.topRight());
            p.drawLine(edge.bottomLeft(), edge.bottomRight());
            const bool alone = firstOfRow(i) == i && (i + 1 >= m_pageRects.size() || firstOfRow(i + 1) != i);
            if (right || alone) p.drawLine(edge.topRight(), edge.bottomRight());
            if (!right || alone) p.drawLine(edge.topLeft(), edge.bottomLeft());
        }

        // search hits
        for (int h = 0; h < m_hits.size(); ++h) {
            if (m_hits[h].page != i) continue;
            QColor c = h == m_currentHit ? QColor(255, 140, 0, 130) : QColor(255, 230, 0, 100);
            for (const QRectF& hr : m_hits[h].rects) p.fillRect(toViewport(i, hr), c);
        }
        // a text box being typed in: its old drawing is hidden under the editor
        if (m_boxEditor && m_boxEditor->page() == i && !m_boxEditor->originalRect().isNull())
            p.fillRect(toViewport(i, m_boxEditor->originalRect()).adjusted(-1, -1, 1, 1), m_pageColors == kColorsDark ? QColor(28, 28, 28) : m_pageColors == kColorsSepia ? QColor(245, 236, 214) : QColor(Qt::white));
        // comparison marks
        for (const Mark& mk : std::as_const(m_marks)) {
            if (mk.page != i) continue;
            const QRectF vr = toViewport(i, mk.rect);
            p.fillRect(vr, mk.color);
            if (mk.group == m_currentMarkGroup) {
                QColor edge = mk.color;
                edge.setAlpha(255);
                p.setPen(QPen(edge.darker(170), 2.5));
                p.setBrush(Qt::NoBrush);
                p.drawRect(vr.adjusted(-3, -3, 3, 3));
            }
        }
        // text selection
        if (m_selPage == i && hasSelection()) {
            QColor sc = pal.color(QPalette::Highlight);
            sc.setAlpha(90);
            for (const QRectF& sr : selectionRects()) p.fillRect(toViewport(i, sr), sc);
        }
        // proof-reading: where the typed letters go, and the mark that is being written
        if (m_caret.page == i && !hasSelection()) {
            const QPointF a = toViewport(i, QRectF(m_caret.at - QPointF(0, m_caret.height * 0.6), QSizeF())).topLeft();
            const QPointF b = toViewport(i, QRectF(m_caret.at + QPointF(0, m_caret.height * 0.6), QSizeF())).topLeft();
            p.setPen(QPen(proof::standardColor(proof::Kind::Insert), 2));
            p.drawLine(a, b);
        }
        if (m_pending && m_pending->page == i) {
            const proof::Mark& k = *m_pending;
            const QColor c = k.color.isValid() ? k.color : proof::standardColor(k.kind);
            for (const QRectF& r : k.rects) {
                const QRectF vr = toViewport(i, r);
                if (k.kind == proof::Kind::Highlight || k.kind == proof::Kind::CommentOn) {
                    QColor f = c;
                    f.setAlpha(120);
                    p.fillRect(vr, f);
                } else {
                    const double y = k.kind == proof::Kind::Underline ? vr.bottom() : vr.center().y();
                    p.setPen(QPen(c, std::max(1.5, vr.height() / 9)));
                    p.drawLine(QPointF(vr.left(), y), QPointF(vr.right(), y));
                }
            }
            if (k.kind == proof::Kind::Replace || k.kind == proof::Kind::Insert) {
                const QPointF tip = toViewport(i, QRectF(k.caret + QPointF(0, k.lineHeight * 0.3), QSizeF())).topLeft();
                const double h = std::clamp(k.lineHeight * 0.85, 5.5, 40.0) * pxPerPt();
                p.setRenderHint(QPainter::Antialiasing);
                p.setPen(Qt::NoPen);
                p.setBrush(c);
                p.drawPolygon(QPolygonF({tip, tip + QPointF(h * 0.45, h), tip + QPointF(-h * 0.45, h)}));
                p.setBrush(Qt::NoBrush);
            }
            if (k.kind == proof::Kind::Note) {
                const QRectF box(toViewport(i, QRectF(k.caret, QSizeF())).topLeft(), QSizeF(20, 20) * pxPerPt());
                p.setPen(QPen(c.darker(230), 1.5));
                p.setBrush(c);
                p.drawRoundedRect(box, 4, 4);
                p.setBrush(Qt::NoBrush);
            }
        }
        // redaction marks
        if (m_redactions.contains(i)) {
            for (const QRectF& rr : m_redactions[i]) {
                QRectF vr = toViewport(i, rr);
                p.fillRect(vr, QBrush(QColor(220, 0, 0, 60), Qt::BDiagPattern));
                p.setPen(QPen(QColor(220, 0, 0), 1.5));
                p.drawRect(vr);
            }
        }
        // selected annotation / object
        if (m_selAnnotPage == i && m_selAnnot >= 0) {
            QRectF ar;
            bool resizable = false;
            const bool movable = annotMovable(i, m_selAnnot, &ar, &resizable);
            for (const auto& a : m_doc->annotations(i))
                if (a.index == m_selAnnot && !movable) {
                    QRectF all = a.rect;  // with the other half of a replacement
                    for (const auto& b : m_doc->annotations(i))
                        if (b.replyTo == a.index && b.group) all = all.united(b.rect);
                    p.setPen(QPen(pal.color(QPalette::Highlight), 1.5, Qt::DashLine));
                    p.drawRect(toViewport(i, all).adjusted(-3, -3, 3, 3));
                }
            QPointF la, lb;
            if (movable && selectedLine(&la, &lb, m_annotGrab == 1 ? m_annotRect : QRectF())) {
                const QColor hl = pal.color(QPalette::Highlight);
                if (m_annotGrab == 6 || m_annotGrab == 7) {
                    la = m_lineA;
                    lb = m_lineB;
                }
                const QPointF va = toViewport(i, QRectF(la, QSizeF())).topLeft(), vb = toViewport(i, QRectF(lb, QSizeF())).topLeft();
                p.setRenderHint(QPainter::Antialiasing);
                p.setPen(QPen(hl, 2, Qt::DashLine));
                p.drawLine(va, vb);
                p.setPen(QPen(hl, 1.5));
                p.setBrush(pal.color(QPalette::Base));
                for (const QPointF& c : {va, vb}) p.drawEllipse(c, 6, 6);
                p.setBrush(Qt::NoBrush);
            } else if (movable) {
                const QColor hl = pal.color(QPalette::Highlight);
                if (m_annotGrab) {  // where it goes
                    QColor fill = hl;
                    fill.setAlpha(40);
                    p.fillRect(toViewport(i, m_annotRect), fill);
                    ar = m_annotRect;
                }
                const QRectF vr = toViewport(i, m_annotGrab == 9 ? m_annotStart : ar);
                p.setRenderHint(QPainter::Antialiasing);
                if (m_annotGrab == 9) {  // where it goes while it is turned
                    QTransform t;
                    t.translate(vr.center().x(), vr.center().y());
                    t.rotate(m_annotAngle);
                    t.translate(-vr.center().x(), -vr.center().y());
                    QColor fill = hl;
                    fill.setAlpha(40);
                    p.setPen(QPen(hl, 2, Qt::DashLine));
                    p.setBrush(fill);
                    p.drawPolygon(t.map(QPolygonF(vr)));
                }
                p.setPen(QPen(hl, 1, Qt::DotLine));
                p.setBrush(Qt::NoBrush);
                p.drawRect(vr);
                // a turned layer: its own turned box, which is what is grabbed
                for (const auto& a : m_doc->annotations(i))
                    if (a.index == m_selAnnot && std::abs(tools::layerRotation(a.layer)) > 0.01 && m_annotGrab != 9) {
                        const QRectF own = tools::layerOwnRect(a.layer, m_annotGrab ? m_annotRect : a.rect);
                        QTransform t;
                        t.translate(own.center().x(), own.center().y());
                        t.rotate(tools::layerRotation(a.layer));
                        t.translate(-own.center().x(), -own.center().y());
                        QPolygonF poly;
                        for (const QPointF& c : t.map(QPolygonF(own))) poly << toViewport(i, QRectF(c, QSizeF())).topLeft();
                        p.setPen(QPen(hl, 2, Qt::DashLine));
                        p.drawPolygon(poly);
                    }
                if (resizable) {
                    p.setPen(QPen(hl, 1.5));
                    p.setBrush(pal.color(QPalette::Base));
                    for (const QPointF& c : {vr.topLeft(), vr.topRight(), vr.bottomRight(), vr.bottomLeft()}) p.drawRect(QRectF(c - QPointF(5, 5), QSizeF(10, 10)));
                    for (const QPointF& c : {QPointF(vr.center().x(), vr.top()), QPointF(vr.right(), vr.center().y()), QPointF(vr.center().x(), vr.bottom()),
                                             QPointF(vr.left(), vr.center().y())})
                        p.drawEllipse(c, 4.5, 4.5);
                    bool layer = false;
                    for (const auto& a : m_doc->annotations(i))
                        if (a.index == m_selAnnot) layer = !a.layer.isEmpty();
                    if (layer) {  // the round handle turns it
                        const QPointF turn(vr.center().x(), vr.top() - 26);
                        p.drawLine(QPointF(vr.center().x(), vr.top() - 2), turn + QPointF(0, 7));
                        p.setBrush(hl);
                        p.drawEllipse(turn, 7, 7);
                    }
                    p.setBrush(Qt::NoBrush);
                }
            }
        }
        if (m_selObjPage == i && m_selObj >= 0) {
            const QColor blue(0, 120, 215);
            const QRectF shown = m_objResize.isValid() && m_objGrab >= 2 && m_objGrab != 9 ? m_objResize : m_selObjRect.translated(m_objDrag);
            const QRectF vr = toViewport(i, shown);
            p.setRenderHint(QPainter::Antialiasing);
            if (m_objGrab == 9) {  // where it goes while it is turned
                QTransform t;
                t.translate(vr.center().x(), vr.center().y());
                t.rotate(m_objAngle);
                t.translate(-vr.center().x(), -vr.center().y());
                p.setPen(QPen(blue, 2, Qt::DashLine));
                p.setBrush(QColor(0, 120, 215, 30));
                p.drawPolygon(t.map(QPolygonF(vr)));
            }
            p.setPen(QPen(blue, 1.5, Qt::DashLine));
            p.setBrush(Qt::NoBrush);
            p.drawRect(vr.adjusted(-2, -2, 2, 2));
            p.setPen(QPen(blue, 1.5));
            p.setBrush(pal.color(QPalette::Base));
            for (const QPointF& c : {vr.topLeft(), vr.topRight(), vr.bottomRight(), vr.bottomLeft()}) p.drawRect(QRectF(c - QPointF(5, 5), QSizeF(10, 10)));
            // the sides (a paragraph: only its width), and the round handle that turns it
            QVector<QPointF> sides{QPointF(vr.right(), vr.center().y()), QPointF(vr.left(), vr.center().y())};
            if (!m_selPara.valid()) sides << QPointF(vr.center().x(), vr.top()) << QPointF(vr.center().x(), vr.bottom());
            for (const QPointF& c : sides) p.drawEllipse(c, 4.5, 4.5);
            const QPointF turn(vr.center().x(), vr.top() - 26);
            p.drawLine(QPointF(vr.center().x(), vr.top() - 2), turn + QPointF(0, 7));
            p.setBrush(blue);
            p.drawEllipse(turn, 7, 7);
            p.setBrush(Qt::NoBrush);
        }
    }
    // in-progress ink
    if (m_inkPage >= 0 && m_inkStroke.size() > 1) {
        QPainterPath path(toViewport(m_inkPage, m_inkStroke.first()));
        for (int k = 1; k < m_inkStroke.size(); ++k) path.lineTo(toViewport(m_inkPage, m_inkStroke[k]));
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(QPen(m_color, std::max(1.0, m_strokeWidth * pxPerPt()), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPath(path);
    }
    // rubber band
    if (!m_rubber.isNull()) {
        p.setRenderHint(QPainter::Antialiasing);
        QColor c = m_tool == Tool::Redact ? QColor(220, 0, 0) : pal.color(QPalette::Highlight);
        p.setPen(QPen(c, 1.5, Qt::DashLine));
        QColor fill = c;
        fill.setAlpha(40);
        p.setBrush(fill);
        if (m_tool == Tool::Ellipse) p.drawEllipse(m_rubber);
        else if (m_tool == Tool::Line || m_tool == Tool::Arrow) {
            p.setPen(QPen(m_color, std::max(1.0, m_strokeWidth * pxPerPt())));
            p.drawLine(m_pressPos, m_lastPos);
        } else p.drawRect(m_rubber);
    }
    if (needRender) m_renderTimer.start();
}

void PdfView::resizeEvent(QResizeEvent* e) {
    QAbstractScrollArea::resizeEvent(e);
    relayout(true);
}

void PdfView::scrollContentsBy(int, int) {
    updateCurrentPage();
    m_renderTimer.start();
    viewport()->update();
}

void PdfView::updateCurrentPage() {
    if (m_pageRects.isEmpty()) return;
    const double mid = scrollY() + viewport()->height() / 2.0;
    int best = m_currentPage;
    for (int i : visiblePages()) {
        const QRectF& r = m_pageRects[i];
        if (r.top() - kGap <= mid && r.bottom() + kGap >= mid) {
            best = i;
            break;
        }
    }
    if (scrollY() <= 0) best = 0;
    if (scrollY() >= verticalScrollBar()->maximum() && verticalScrollBar()->maximum() > 0) best = int(m_pageRects.size()) - 1;
    if (best != m_currentPage) {
        m_currentPage = best;
        emit currentPageChanged(best);
    }
}

void PdfView::changeEvent(QEvent* e) {
    QAbstractScrollArea::changeEvent(e);
    if (e->type() == QEvent::LayoutDirectionChange || e->type() == QEvent::PaletteChange) relayout(true);
}

bool PdfView::focusNextPrevChild(bool next) {
    // While a form field has focus, Tab belongs to the form (next/previous field); on a page with
    // fields, Tab goes into the first one (see keyPressEvent)
    if (m_doc && (m_doc->formHasFocus() || ((m_tool == Tool::Select || m_tool == Tool::Hand) && m_doc->hasForm()))) return false;
    // with Edit objects, Tab goes from object to object (see keyPressEvent), not out of the page
    if (m_tool == Tool::EditObjects && m_doc) return false;
    return QAbstractScrollArea::focusNextPrevChild(next);
}

bool PdfView::viewportEvent(QEvent* e) {
    if (e->type() == QEvent::Leave) emit statusMessage(QString());
    return QAbstractScrollArea::viewportEvent(e);
}

// ------------------------------------------------------------------ input
const QVector<LinkInfo>& PdfView::linksFor(int page) {
    auto it = m_links.find(page);
    if (it == m_links.end()) it = m_links.insert(page, m_doc->links(page));
    return it.value();
}

int PdfView::formModifiers(Qt::KeyboardModifiers m) const {
    int f = 0;
    if (m & Qt::ShiftModifier) f |= FWL_EVENTFLAG_ShiftKey;
    if (m & Qt::ControlModifier) f |= FWL_EVENTFLAG_ControlKey;
    if (m & Qt::AltModifier) f |= FWL_EVENTFLAG_AltKey;
    return f;
}

void PdfView::updateCursor(QPoint pos) {
    if (!m_doc) {
        viewport()->unsetCursor();
        return;
    }
    if (m_painter == Painter::Apply) {
        viewport()->setCursor(QCursor(Icons::get("brush").pixmap(24), 4, 20));
        return;
    }
    if (m_painter == Painter::PickSource) {
        viewport()->setCursor(Qt::PointingHandCursor);
        return;
    }
    QPointF pt;
    int page = pageAtViewport(pos, &pt);
    Qt::CursorShape shape = Qt::ArrowCursor;
    switch (m_tool) {
    case Tool::Hand: shape = m_dragging ? Qt::ClosedHandCursor : Qt::OpenHandCursor; break;
    case Tool::Select:  // the arrow, a text cursor over words
        shape = page >= 0 && m_doc->charIndexAt(page, pt, 2.0) >= 0 ? Qt::IBeamCursor : Qt::ArrowCursor;
        break;
    case Tool::Highlight:
    case Tool::Underline:
    case Tool::Strikeout:
    case Tool::ReplaceText:
    case Tool::InsertText:
    case Tool::CommentText: shape = Qt::IBeamCursor; break;
    case Tool::EditObjects: shape = Qt::ArrowCursor; break;
    case Tool::EditText: shape = Qt::IBeamCursor; break;
    default: shape = Qt::CrossCursor; break;
    }
    if (m_tool == Tool::EditObjects && page >= 0 && page == m_selObjPage) {
        switch (objHandleAt(pos)) {
        case 9: viewport()->setCursor(Qt::CrossCursor); return;
        case 2:
        case 4: viewport()->setCursor(Qt::SizeFDiagCursor); return;
        case 3:
        case 5: viewport()->setCursor(Qt::SizeBDiagCursor); return;
        case 10:
        case 12: viewport()->setCursor(Qt::SizeVerCursor); return;
        case 11:
        case 13: viewport()->setCursor(Qt::SizeHorCursor); return;
        default: break;
        }
    }
    if (page >= 0 && (m_tool == Tool::Hand || m_tool == Tool::Select) && page == m_selAnnotPage) {
        switch (annotHandleAt(pos)) {
        case 1: viewport()->setCursor(Qt::SizeAllCursor); return;
        case 2:
        case 4: viewport()->setCursor(Qt::SizeFDiagCursor); return;
        case 3:
        case 5: viewport()->setCursor(Qt::SizeBDiagCursor); return;
        case 6:
        case 7:
        case 9: viewport()->setCursor(Qt::CrossCursor); return;
        case 10:
        case 12: viewport()->setCursor(Qt::SizeVerCursor); return;
        case 11:
        case 13: viewport()->setCursor(Qt::SizeHorCursor); return;
        default: break;
        }
    }
    if (page >= 0 && (m_tool == Tool::Hand || m_tool == Tool::Select)) {
        int ft = m_doc->formFieldTypeAt(page, pt);
        if (ft > 0) shape = (ft == FPDF_FORMFIELD_TEXTFIELD || ft == FPDF_FORMFIELD_COMBOBOX) ? Qt::IBeamCursor : Qt::PointingHandCursor;
        for (const auto& l : linksFor(page))
            if (l.rect.contains(pt)) {
                shape = Qt::PointingHandCursor;
                emit statusMessage(l.uri.isEmpty() ? tr("Go to page %1").arg(l.destPage + 1) : l.uri);
            }
    }
    viewport()->setCursor(shape);
}

void PdfView::mousePressEvent(QMouseEvent* e) {
    setFocus();
    if (!m_doc) return;
    QPoint pos = e->position().toPoint();
    m_pressPos = m_lastPos = pos;
    m_pressPage = pageAtViewport(pos, &m_pressPt, false);
    if (e->button() == Qt::MiddleButton || (e->button() == Qt::LeftButton && m_tool == Tool::Hand && m_pressPage < 0)) {
        m_dragging = true;
        viewport()->setCursor(Qt::ClosedHandCursor);
        return;
    }
    if (e->button() != Qt::LeftButton) return;
    // a click outside the text box being typed in finishes it (and with the text tool starts the next one)
    if (m_boxEditor) {
        finishTextBox();
        if (m_tool != Tool::TextBox) return;
    }
    // the text tool on a text box that is already there: type in it
    if (m_tool == Tool::TextBox && m_pressPage >= 0) {
        const int ai = m_doc->annotationAt(m_pressPage, m_pressPt);
        if (ai >= 0 && tools::isTextLayer(m_doc->annotations(m_pressPage).value(ai).layer)) {
            emit annotationActivated(m_pressPage, ai);
            return;
        }
    }

    // forms + links get priority in Hand/Select
    if (m_pressPage >= 0 && (m_tool == Tool::Hand || m_tool == Tool::Select)) {
        if (m_doc->formFieldTypeAt(m_pressPage, m_pressPt) > 0) {
            m_formCapture = true;
            m_formPage = m_pressPage;
            m_doc->formMouseDown(m_pressPage, m_pressPt, formModifiers(e->modifiers()));
            return;
        }
        if (m_doc->formHasFocus()) m_doc->formKillFocus();
        if (const int grab = annotHandleAt(pos); grab && m_pressPage == m_selAnnotPage) {
            annotMovable(m_selAnnotPage, m_selAnnot, &m_annotStart);
            m_annotRect = m_annotStart;
            m_annotGrab = grab;
            if (grab == 6 || grab == 7) selectedLine(&m_lineA, &m_lineB);
            return;
        }
        int ai = m_doc->annotationAt(m_pressPage, m_pressPt);
        if (ai >= 0) {
            // a turned layer is there only inside its turned box; a watermark gives way to the text under it
            const AnnotInfo hit = m_doc->annotations(m_pressPage).value(ai);
            tools::TextStyle hs;
            if (!hit.layer.isEmpty() && !tools::layerContains(hit.layer, hit.rect, m_pressPt)) ai = -1;
            else if (tools::decodeTextStyle(hit.layer, &hs) && hs.watermark && m_tool == Tool::Select && m_doc->charIndexAt(m_pressPage, m_pressPt, 1.0) >= 0)
                ai = -1;
        }
        if (ai >= 0) {
            m_selAnnotPage = m_pressPage;
            m_selAnnot = ai;
            m_caret = Caret();
            emit annotationPicked(m_pressPage, ai);
            // a movable one can be dragged straight away
            if (annotMovable(m_pressPage, ai, &m_annotStart)) {
                m_annotRect = m_annotStart;
                m_annotGrab = annotHandleAt(pos) ? annotHandleAt(pos) : 1;
                if (m_annotGrab == 6 || m_annotGrab == 7) selectedLine(&m_lineA, &m_lineB);
                QPointF la, lb;
                const int sub = m_doc->annotations(m_pressPage).value(ai).subtype;
                if (selectedLine(&la, &lb))
                    emit statusMessage(tr("Drag the line to move it, or a round end to change it. Right-click: colour, width, arrow head. Delete removes it."));
                else if (sub == FPDF_ANNOT_SQUARE || sub == FPDF_ANNOT_CIRCLE)
                    emit statusMessage(tr("Drag to move it, a corner to resize it. Right-click to change its colour. Delete removes it."));
            }
            viewport()->update();
            return;
        }
        if (m_selAnnot >= 0) {
            m_selAnnot = m_selAnnotPage = -1;
            viewport()->update();
        }
    }

    switch (m_tool) {
    case Tool::Hand: m_dragging = true; viewport()->setCursor(Qt::ClosedHandCursor); break;
    case Tool::Select:
    case Tool::Highlight:
    case Tool::Underline:
    case Tool::Strikeout:
    case Tool::ReplaceText:
    case Tool::CommentText: {
        clearSelection();
        m_rubber = QRect();
        m_caret = m_proofing && m_tool == Tool::Select ? caretAt(m_pressPage, m_pressPt) : Caret();
        if (m_pressPage >= 0) {
            int ci = m_doc->charIndexAt(m_pressPage, m_pressPt, m_tool == Tool::Select ? 6.0 : 10.0);
            if (ci >= 0) {
                m_selPage = m_pressPage;
                m_selStart = m_selEnd = ci;
                m_selFrom = gapAt(m_pressPage, ci, m_pressPt);
                m_selFromLetter = ci;
            } else if (m_tool != Tool::Select && m_tool != Tool::ReplaceText) {
                m_rubber = QRect(pos, pos);  // area highlight for scanned pages
            }
        }
        break;
    }
    case Tool::Ink:
        if (m_pressPage >= 0) {
            m_inkPage = m_pressPage;
            m_inkStroke = {m_pressPt};
        }
        break;
    case Tool::Note:
        if (m_pressPage >= 0) emit requestNote(m_pressPage, m_pressPt);
        break;
    case Tool::InsertText: {
        const Caret c = caretAt(m_pressPage, m_pressPt);
        if (c.page >= 0) insertAt(c);
        else emit statusMessage(tr("Click between two letters of the text, where words are missing."));
        break;
    }
    case Tool::EditObjects: {
        commitObjectMove();  // a move made with the arrow keys
        if (m_selObj >= 0 && m_pressPage == m_selObjPage) {
            if (const int h = objHandleAt(pos)) {
                m_objGrab = h;
                m_objResize = m_selObjRect;
                m_objAngle = 0;
                return;
            }
        }
        if (m_pressPage >= 0) {
            selectObject(m_pressPage, m_doc->pageObjectAt(m_pressPage, m_pressPt));
            m_objGrab = m_selObj >= 0 ? 1 : 0;
            if (m_selObj >= 0)
                emit statusMessage(tr("Drag to move, drag a corner to resize (Shift: freely), arrow keys move a little; right-click for more."));
        }
        break;
    }
    case Tool::EditText: {
        if (m_textEditor) endTextEdit(true);
        if (m_pressPage < 0) break;
        if (m_painter != Painter::Off) {
            paintAt(m_pressPage, m_pressPt, e->modifiers() & Qt::ControlModifier);
            break;
        }
        textedit::Paragraph para = textedit::paragraphAt(*m_doc, m_pressPage, m_pressPt);
        if (para.valid() && textedit::isScanText(*m_doc, m_pressPage, para.lines.first().objects.first())) emit scannedPageEdit(m_pressPage);
        else if (para.valid()) beginTextEdit(para);
        // a scanned page is a picture: its words are not text yet
        else if (m_doc->charCount(m_pressPage) < 20) emit scannedPageEdit(m_pressPage);  // a scan: its picture is the page
        else if (const int obj = m_doc->pageObjectAt(m_pressPage, m_pressPt); obj >= 0) {
            // a picture or a drawing of the page, as in Acrobat's Edit: selected, to be moved
            const int page = m_pressPage;
            setTool(Tool::EditObjects);
            selectObject(page, obj);
            m_objGrab = m_selObj >= 0 ? 1 : 0;
            emit statusMessage(tr("A picture or drawing of the page is selected: drag to move, a corner to resize; right-click for more. (Edit objects)"));
        } else if (m_doc->charCount(m_pressPage) < 20) {
            emit scannedPageEdit(m_pressPage);
        } else {
            emit statusMessage(tr("There is no text here. Click on a line of text to edit it."));
        }
        break;
    }
    default:
        if (m_pressPage >= 0) m_rubber = QRect(pos, pos);
        break;
    }
}

// ------------------------------------------------------------------ in-place text editing
// Dark or sepia pages: the box that is typed in is painted with the same colours. Without it, it is a white hole in a dark page,
// and black words typed into a box without a ground of its own are not seen at all.
class PageColoursEffect : public QGraphicsEffect {
public:
    PageColoursEffect(int mode, QObject* parent) : QGraphicsEffect(parent), m_mode(mode) {}

protected:
    void draw(QPainter* p) override {
        QPoint at;
        QImage img = sourcePixmap(Qt::DeviceCoordinates, &at, QGraphicsEffect::NoPad).toImage().convertToFormat(QImage::Format_ARGB32);
        const qreal dpr = img.devicePixelRatio();
        applyPageColors(img, m_mode);
        img.setDevicePixelRatio(dpr);
        const QTransform was = p->worldTransform();
        p->setWorldTransform(QTransform());
        p->drawImage(at, img);
        p->setWorldTransform(was);
    }

private:
    int m_mode;
};

void PdfView::colourEditors() {
    for (QWidget* w : {m_textEditor ? static_cast<QWidget*>(m_textEditor->editor()) : nullptr, m_boxEditor ? static_cast<QWidget*>(m_boxEditor->editor()) : nullptr})
        if (w) w->setGraphicsEffect(m_pageColors == kColorsNormal ? nullptr : new PageColoursEffect(m_pageColors, w));
}

void PdfView::beginTextEdit(const textedit::Paragraph& para) {
    m_editPara = para;
    auto* ed = new ParagraphEditor(
        viewport(), para, [this, page = para.page()](const QRectF& r) { return toViewport(page, r); }, [this] { return pxPerPt(); }, this);
    m_textEditor = ed;
    colourEditors();
    connect(ed, &ParagraphEditor::finished, this, [this](bool commit) { endTextEdit(commit); });
    connect(ed, &ParagraphEditor::painterRequested, this, [this] {
        const int page = m_editPara.page();
        const QPointF at = m_editPara.lines.first().viewRect.center();
        endTextEdit(true);
        startPainter(page, at);
    });
    connect(ed, &ParagraphEditor::boxRequested, this, [this] {
        // what was typed is kept, then the paragraph is taken as a box
        const int page = m_editPara.page();
        const QPointF at = m_editPara.lines.first().viewRect.center();
        endTextEdit(true);
        const textedit::Paragraph again = textedit::paragraphAt(*m_doc, page, at);
        if (again.valid()) selectParagraphAsBox(again);
    });
    emit statusMessage(para.lines.size() > 1
                           ? tr("Edit the paragraph and press Enter (Shift+Enter starts a new line). The bar above changes its look. Esc cancels.")
                           : tr("Type the new text and press Enter. The bar above changes its look. Esc cancels."));
}

// ------------------------------------------------------------------ format painter (as in Word)
void PdfView::formatPainter() {
    if (!m_doc) return;
    if (m_textEditor) {  // the paragraph being edited is the look to copy
        const int page = m_editPara.page();
        const QPointF at = m_editPara.lines.first().viewRect.center();
        endTextEdit(true);
        startPainter(page, at);
        return;
    }
    setTool(Tool::EditText);
    m_painter = Painter::PickSource;
    viewport()->setCursor(Qt::PointingHandCursor);
    emit statusMessage(tr("Format painter: click the text whose look to copy (Esc stops)."));
}

void PdfView::startPainter(int page, QPointF at) {
    setTool(Tool::EditText);
    m_painter = Painter::Apply;
    m_painterPage = page;
    m_painterAt = at;
    viewport()->setCursor(QCursor(Icons::get("brush").pixmap(24), 4, 20));
    emit statusMessage(tr("Format painter: click the text that should look like this (Ctrl+click: more texts after it; Esc stops)."));
}

void PdfView::stopPainter() {
    if (m_painter == Painter::Off) return;
    m_painter = Painter::Off;
    updateCursor(viewport()->mapFromGlobal(QCursor::pos()));
}

void PdfView::paintAt(int page, QPointF pt, bool keepOn) {
    const textedit::Paragraph target = textedit::paragraphAt(*m_doc, page, pt);
    if (!target.valid()) {
        emit statusMessage(tr("There is no text here. Click on text (Esc stops the format painter)."));
        return;
    }
    if (m_painter == Painter::PickSource) {
        startPainter(page, target.lines.first().viewRect.center());
        return;
    }
    const textedit::Paragraph source = textedit::paragraphAt(*m_doc, m_painterPage, m_painterAt);
    if (!source.valid()) {
        stopPainter();
        emit statusMessage(tr("The text whose look was copied is not there any more."));
        return;
    }
    const bool same = page == m_painterPage && source.lines.first().objects == target.lines.first().objects;
    if (!same && textedit::copyLook(*m_doc, source, target) == textedit::EditResult::Failed)
        QMessageBox::warning(this, tr("Format painter"), tr("This text could not be changed."));
    if (keepOn) {
        emit statusMessage(tr("Done. Click more text to give it the same look, or Esc to stop."));
    } else {
        stopPainter();
        emit statusMessage(tr("Done: the text has the same look."));
    }
}

void PdfView::placeTextEditor() {
    if (m_textEditor) m_textEditor->place();
}

void PdfView::endTextEdit(bool commit) {
    if (!m_textEditor) return;
    ParagraphEditor* ed = m_textEditor;
    m_textEditor = nullptr;  // focus-out fires again while the editor goes away
    const QString text = ed->text();
    const bool styled = ed->formatChanged();
    const textedit::ParagraphFormat fmt = ed->format();
    ed->deleteLater();
    setFocus();
    if (!commit || !m_doc) return;
    if (!styled && text.trimmed() == m_editPara.text) return;
    // only the words changed: the line that changed keeps the document's own font where it can, the
    // other lines are not touched; a new look is typeset with the editor's look (words in their own
    // look, lists, headings)
    const textedit::EditResult r = !styled ? textedit::replaceParagraph(*m_doc, m_editPara, text)
                                           : textedit::replaceParagraph(*m_doc, m_editPara, text, fmt);
    switch (r) {
    case textedit::EditResult::SameFont: emit statusMessage(tr("Text changed")); break;
    case textedit::EditResult::NewFont:
        emit statusMessage(text.trimmed().isEmpty() ? tr("Text deleted")
                           : styled                 ? tr("Text changed")
                           : m_editPara.lines.size() > 1 || text.contains('\n')
                               ? tr("Text changed and re-wrapped to the paragraph width.")
                               : tr("Text changed. The document's font does not have all of these letters, so the words with new letters are in a similar font."));
        break;
    case textedit::EditResult::Failed: QMessageBox::warning(this, tr("Edit text"), tr("This text could not be changed.")); break;
    }
}

void PdfView::mouseMoveEvent(QMouseEvent* e) {
    if (!m_doc) return;
    QPoint pos = e->position().toPoint();
    QPoint delta = pos - m_lastPos;
    m_lastPos = pos;
    if ((m_annotGrab == 6 || m_annotGrab == 7) && (e->buttons() & Qt::LeftButton)) {
        const QPointF d = (QPointF(pos) - QPointF(m_pressPos)) / pxPerPt();
        QPointF a, b;
        if (selectedLine(&a, &b, m_annotStart)) {
            m_lineA = m_annotGrab == 6 ? a + d : a;
            m_lineB = m_annotGrab == 7 ? b + d : b;
        }
        viewport()->update();
        return;
    }
    if (m_annotGrab == 9 && (e->buttons() & Qt::LeftButton)) {
        const QPointF c = toViewport(m_selAnnotPage, m_annotStart).center();
        double deg = (std::atan2(pos.y() - c.y(), pos.x() - c.x()) - std::atan2(m_pressPos.y() - c.y(), m_pressPos.x() - c.x())) * 180.0 / M_PI;
        if (!(e->modifiers() & Qt::ShiftModifier)) {
            const double snap = std::round(deg / 15.0) * 15.0;
            if (std::abs(deg - snap) < 4) deg = snap;
        }
        m_annotAngle = deg;
        emit statusMessage(tr("Turned %1 degrees").arg(std::lround(deg)));
        viewport()->update();
        return;
    }
    if (m_annotGrab && (e->buttons() & Qt::LeftButton)) {
        const QPointF d = (QPointF(pos) - QPointF(m_pressPos)) / pxPerPt();
        QRectF r = m_annotStart;
        const double minSide = 8;
        switch (m_annotGrab) {
        case 10: r.setTop(r.top() + d.y()); break;
        case 11: r.setRight(r.right() + d.x()); break;
        case 12: r.setBottom(r.bottom() + d.y()); break;
        case 13: r.setLeft(r.left() + d.x()); break;
        case 1: r.translate(d); break;
        case 2: r.setTopLeft(r.topLeft() + d); break;
        case 3: r.setTopRight(r.topRight() + d); break;
        case 4: r.setBottomRight(r.bottomRight() + d); break;
        case 5: r.setBottomLeft(r.bottomLeft() + d); break;
        }
        r = r.normalized();
        if (r.width() < minSide) r.setWidth(minSide);
        if (r.height() < minSide) r.setHeight(minSide);
        m_annotRect = r;
        viewport()->update();
        return;
    }
    if (m_dragging) {
        verticalScrollBar()->setValue(verticalScrollBar()->value() - delta.y());
        horizontalScrollBar()->setValue(horizontalScrollBar()->value() + (isRightToLeft() ? delta.x() : -delta.x()));
        return;
    }
    if (m_formCapture) {
        QPointF pt = (QPointF(pos) - pageRectViewport(m_formPage).topLeft()) / pxPerPt();
        m_doc->formMouseMove(m_formPage, pt, formModifiers(e->modifiers()) | FWL_EVENTFLAG_LeftButtonDown);
        return;
    }
    if (!(e->buttons() & Qt::LeftButton)) {
        QPointF pt;
        int page = pageAtViewport(pos, &pt);
        if (page >= 0 && (m_tool == Tool::Hand || m_tool == Tool::Select)) {
            // only form fields hear the mouse: over other annotations PDFium would open its own
            // yellow comment pop-up
            if (m_doc->formFieldTypeAt(page, pt) > 0) {
                m_doc->formMouseMove(page, pt, formModifiers(e->modifiers()));
                m_formHoverPage = page;
            } else if (m_formHoverPage >= 0) {  // left the field: let it know
                m_doc->formMouseMove(m_formHoverPage, QPointF(-1000, -1000), formModifiers(e->modifiers()));
                m_formHoverPage = -1;
            }
        }
        updateCursor(pos);
        return;
    }
    if (m_selPage >= 0 && selectsText(m_tool)) {
        QPointF pt = (QPointF(pos) - pageRectViewport(m_selPage).topLeft()) / pxPerPt();
        int ci = m_doc->charIndexAt(m_selPage, pt, 12.0);
        if (ci < 0) return;
        // from gap to gap, so that exactly the letters passed over are taken, even a single one
        int gap = gapAt(m_selPage, ci, pt), from = m_selFrom;
        // "85 כתרים", passed over from the right: the number is taken whole. Inside a number: its digits, one by one
        const auto run = foreignRun(m_selPage, ci), fromRun = foreignRun(m_selPage, m_selFromLetter);
        auto middle = [&](int i) { return m_doc->textRects(m_selPage, i, 1).value(0).center().x(); };
        auto side = [&](const QPair<int, int>& r, double x) { return x > (middle(r.first) + middle(r.second)) / 2 ? r.first : r.second + 1; };
        if (run.first >= 0 && run == fromRun) {
            gap = pt.x() < middle(ci) ? ci : ci + 1;
            from = m_pressPt.x() < middle(m_selFromLetter) ? m_selFromLetter : m_selFromLetter + 1;
        } else {
            if (run.first >= 0) gap = side(run, pt.x());
            if (fromRun.first >= 0) from = side(fromRun, m_pressPt.x());
        }
        const int a = std::min(gap, from), b = std::max(gap, from) - 1;
        const int start = b < a ? ci : a, end = b < a ? ci : b;
        if (start != m_selStart || end != m_selEnd || m_selOne != (a == b)) {
            m_selStart = start;
            m_selEnd = end;
            m_selOne = a == b;
            emit selectionChanged();
            viewport()->update();
        }
        return;
    }
    if (m_tool == Tool::Ink && m_inkPage >= 0) {
        QPointF pt = (QPointF(pos) - pageRectViewport(m_inkPage).topLeft()) / pxPerPt();
        if (m_inkStroke.isEmpty() || QLineF(m_inkStroke.last(), pt).length() * pxPerPt() > 1.5) m_inkStroke << pt;
        viewport()->update();
        return;
    }
    if (m_tool == Tool::EditObjects && m_selObj >= 0 && (e->buttons() & Qt::LeftButton) && m_objGrab == 9) {
        const QPointF c = toViewport(m_selObjPage, m_selObjRect).center();
        const double a0 = std::atan2(m_pressPos.y() - c.y(), m_pressPos.x() - c.x());
        const double a1 = std::atan2(pos.y() - c.y(), pos.x() - c.x());
        double deg = (a1 - a0) * 180.0 / M_PI;
        if (!(e->modifiers() & Qt::ShiftModifier)) {  // to the nearest 15 degrees when close to it (Shift: freely)
            const double snap = std::round(deg / 15.0) * 15.0;
            if (std::abs(deg - snap) < 4) deg = snap;
        }
        m_objAngle = deg;
        emit statusMessage(tr("Turned %1 degrees").arg(std::lround(deg)));
        viewport()->update();
        return;
    }
    if (m_tool == Tool::EditObjects && m_selObj >= 0 && (e->buttons() & Qt::LeftButton) && m_objGrab >= 10) {
        const QPointF d = (QPointF(pos) - QPointF(m_pressPos)) / pxPerPt();
        QRectF r = m_selObjRect;
        switch (m_objGrab) {
        case 10: r.setTop(r.top() + d.y()); break;
        case 11: r.setRight(r.right() + d.x()); break;
        case 12: r.setBottom(r.bottom() + d.y()); break;
        case 13: r.setLeft(r.left() + d.x()); break;
        }
        r = r.normalized();
        if (r.width() >= 4 && r.height() >= 4) m_objResize = r;
        viewport()->update();
        return;
    }
    if (m_tool == Tool::EditObjects && m_selObj >= 0 && (e->buttons() & Qt::LeftButton) && m_objGrab >= 2) {
        const QPointF d = (QPointF(pos) - QPointF(m_pressPos)) / pxPerPt();
        QRectF r = m_selObjRect;
        switch (m_objGrab) {
        case 2: r.setTopLeft(r.topLeft() + d); break;
        case 3: r.setTopRight(r.topRight() + d); break;
        case 4: r.setBottomRight(r.bottomRight() + d); break;
        case 5: r.setBottomLeft(r.bottomLeft() + d); break;
        }
        r = r.normalized();
        // a picture keeps its proportions (Shift: freely); the corner across stays put
        if (m_selObjType == FPDF_PAGEOBJ_IMAGE && !(e->modifiers() & Qt::ShiftModifier) && m_selObjRect.width() > 0 && m_selObjRect.height() > 0) {
            const double k = std::max(r.width() / m_selObjRect.width(), r.height() / m_selObjRect.height());
            const QSizeF s(m_selObjRect.width() * k, m_selObjRect.height() * k);
            switch (m_objGrab) {
            case 2: r = QRectF(m_selObjRect.bottomRight() - QPointF(s.width(), s.height()), s); break;
            case 3: r = QRectF(QPointF(m_selObjRect.left(), m_selObjRect.bottom() - s.height()), s); break;
            case 4: r = QRectF(m_selObjRect.topLeft(), s); break;
            case 5: r = QRectF(QPointF(m_selObjRect.right() - s.width(), m_selObjRect.top()), s); break;
            }
        }
        if (r.width() >= 4 && r.height() >= 4) m_objResize = r;
        viewport()->update();
        return;
    }
    if (m_tool == Tool::EditObjects && m_selObj >= 0 && (e->buttons() & Qt::LeftButton) && m_objGrab == 1) {
        m_objDrag = (QPointF(pos) - QPointF(m_pressPos)) / pxPerPt();
        viewport()->update();
        return;
    }
    if (!m_rubber.isNull() || (m_pressPage >= 0 && m_tool != Tool::Hand && m_tool != Tool::Select)) {
        m_rubber = QRect(m_pressPos, pos).normalized();
        viewport()->update();
    }
}

void PdfView::finishRubberBand(QPoint endPos) {
    QRect band = QRect(m_pressPos, endPos).normalized();
    m_rubber = QRect();
    viewport()->update();
    if (m_pressPage < 0) return;
    QRectF pr = pageRectViewport(m_pressPage);
    QRectF r = QRectF(band).intersected(pr);
    QRectF pt((r.topLeft() - pr.topLeft()) / pxPerPt(), r.size() / pxPerPt());
    const bool tiny = band.width() < 4 && band.height() < 4;
    switch (m_tool) {
    case Tool::Whiteout:
        if (!tiny) {
            tools::ShapeStyle ws;
            ws.stroke = Qt::transparent;
            ws.fill = Qt::white;
            ws.width = 0;
            tools::addShapeLayer(*m_doc, m_pressPage, pt, ws);
        }
        break;
    case Tool::Rect:
    case Tool::Ellipse:
        if (!tiny) {
            tools::ShapeStyle ss;
            ss.shape = m_tool == Tool::Rect ? QStringLiteral("rect") : QStringLiteral("ellipse");
            ss.stroke = m_color;
            ss.width = m_strokeWidth;
            tools::addShapeLayer(*m_doc, m_pressPage, pt, ss);
        }
        break;
    case Tool::Line:
    case Tool::Arrow: {
        QPointF a = m_pressPt;
        QPointF b = (QPointF(endPos) - pr.topLeft()) / pxPerPt();
        if (QLineF(a, b).length() > 3) tools::addLine(*m_doc, m_pressPage, a, b, m_color, m_strokeWidth, m_tool == Tool::Arrow);
        break;
    }
    case Tool::TextBox:
        if (tiny) pt = QRectF(m_pressPt, QSizeF(200, 40));
        emit requestTextBox(m_pressPage, pt);
        break;
    case Tool::Image:
        if (tiny) pt = QRectF(m_pressPt, QSizeF(150, 150));
        emit requestImage(m_pressPage, pt);
        break;
    case Tool::Signature:
        if (tiny) pt = QRectF(m_pressPt - QPointF(90, 30), QSizeF(180, 60));
        emit requestSignature(m_pressPage, pt);
        break;
    case Tool::Redact:
        if (!tiny) {
            m_redactions[m_pressPage] << pt;
            emit redactionMarksChanged();
        }
        break;
    case Tool::Crop:
        if (!tiny) emit requestCrop(m_pressPage, pt);
        break;
    case Tool::Snapshot:
        if (!tiny) emit requestSnapshot(m_pressPage, pt);
        break;
    case Tool::FormField:
        if (tiny) emit formFieldClicked(m_pressPage, m_pressPt, viewport()->mapToGlobal(endPos));
        else emit requestFormField(m_pressPage, pt);
        break;
    case Tool::Highlight:
    case Tool::Underline:
    case Tool::Strikeout:
    case Tool::CommentText:
        if (band.width() >= 4 && band.height() >= 4) {  // a place on a scanned page
            proof::Mark m;
            m.kind = kindOf(m_tool);
            m.page = m_pressPage;
            m.rects = {pt};
            if (m.kind == proof::Kind::Highlight) m.color = m_color;
            emit proofRequested(m, QString());
        }
        break;
    default: break;
    }
}

void PdfView::mouseReleaseEvent(QMouseEvent* e) {
    if (!m_doc) return;
    QPoint pos = e->position().toPoint();
    if (m_annotGrab == 6 || m_annotGrab == 7) {  // a line's end was dragged: the line is drawn again
        m_annotGrab = 0;
        QPointF a, b;
        if ((pos - m_pressPos).manhattanLength() > 2 && selectedLine(&a, &b, m_annotStart)) {
            tools::LineShape ln;
            for (const auto& an : m_doc->annotations(m_selAnnotPage))
                if (an.index == m_selAnnot) tools::decodeLineLayer(an.layer, an.rect, &ln);
            ln.a = m_lineA;
            ln.b = m_lineB;
            const int idx = tools::addLineLayer(*m_doc, m_selAnnotPage, ln, m_selAnnot);
            if (idx >= 0) m_selAnnot = idx;
        }
        viewport()->update();
        return;
    }
    if (m_annotGrab == 9) {
        m_annotGrab = 0;
        if (std::abs(m_annotAngle) > 0.3) emit annotationTurnRequested(m_selAnnotPage, m_selAnnot, m_annotAngle);
        m_annotAngle = 0;
        viewport()->update();
        return;
    }
    if (m_annotGrab) {
        const int grab = m_annotGrab;
        m_annotGrab = 0;
        const QRectF r = m_annotRect;
        const bool changed = std::abs(r.left() - m_annotStart.left()) + std::abs(r.top() - m_annotStart.top()) + std::abs(r.width() - m_annotStart.width()) +
                                 std::abs(r.height() - m_annotStart.height()) > 1.0;
        Q_UNUSED(grab);
        viewport()->update();
        if (changed) emit annotationGeometryRequested(m_selAnnotPage, m_selAnnot, r);
        return;
    }
    if (m_dragging) {
        m_dragging = false;
        updateCursor(pos);
        if ((pos - m_pressPos).manhattanLength() < 5) {
            QPointF pt;
            if (const int page = pageAtViewport(pos, &pt); page >= 0) emit pageClicked(page, pt);
        }
        return;
    }
    if (m_formCapture) {
        QPointF pt = (QPointF(pos) - pageRectViewport(m_formPage).topLeft()) / pxPerPt();
        m_doc->formMouseUp(m_formPage, pt, formModifiers(e->modifiers()));
        m_formCapture = false;
        return;
    }
    if (e->button() != Qt::LeftButton) return;

    // link activation (click without drag)
    if ((m_tool == Tool::Hand || m_tool == Tool::Select) && m_pressPage >= 0 && (pos - m_pressPos).manhattanLength() < 4 && !hasSelection()) {
        for (const auto& l : linksFor(m_pressPage)) {
            if (!l.rect.contains(m_pressPt)) continue;
            if (l.destPage >= 0) {
                goToPage(l.destPage);
            } else if (!l.uri.isEmpty()) {
                QUrl url(l.uri);
                const QString scheme = url.scheme().toLower();
                if (scheme != "http" && scheme != "https" && scheme != "mailto") {
                    QMessageBox::warning(this, tr("Blocked link"), tr("For your security, links of type \"%1\" are not opened.").arg(scheme));
                } else if (!Settings::instance().confirmLinks() ||
                           QMessageBox::question(this, tr("Open link"), tr("The document wants to open:\n%1\n\nOpen it in your browser?").arg(l.uri)) ==
                               QMessageBox::Yes) {
                    QDesktopServices::openUrl(url);
                }
            }
            return;
        }
    }

    switch (m_tool) {
    case Tool::Highlight:
    case Tool::Underline:
    case Tool::Strikeout:
    case Tool::ReplaceText:
    case Tool::CommentText:
        if (hasSelection()) {
            markSelection(kindOf(m_tool));
        } else if (!m_rubber.isNull()) {
            finishRubberBand(pos);
        }
        break;
    case Tool::Ink:
        if (m_inkPage >= 0 && m_inkStroke.size() > 1) m_doc->addInk(m_inkPage, {m_inkStroke}, m_color, m_strokeWidth);
        m_inkStroke.clear();
        m_inkPage = -1;
        viewport()->update();
        break;
    case Tool::EditObjects:
        if (m_selObj >= 0 && m_objGrab == 9) {  // turned around its middle
            if (std::abs(m_objAngle) > 0.3) {
                const QPointF c = m_selObjRect.center();
                QTransform t;
                t.translate(c.x(), c.y());
                t.rotate(m_objAngle);
                t.translate(-c.x(), -c.y());
                if (m_doc->transformPageObjects(m_selObjPage, m_selGroup, t, tr("Turn object"))) {
                    m_selObjRect = t.mapRect(m_selObjRect);
                    m_selPara = textedit::Paragraph();  // turned text is a box now
                }
            }
            m_objAngle = 0;
            m_objGrab = 0;
            viewport()->update();
            break;
        }
        if (m_selObj >= 0 && m_objGrab >= 10 && m_selPara.valid() && m_objResize.isValid()) {
            // the sides of a paragraph: the lines wrap again at the new width
            textedit::ParagraphFormat f = textedit::formatOf(m_selPara);
            f.width = m_objResize.width();
            f.offset = QPointF(m_selPara.alignRight || m_selPara.rtl ? m_objResize.right() - m_selObjRect.right() : m_objResize.left() - m_selObjRect.left(), 0);
            const int page = m_selObjPage;
            const QPointF at(m_objResize.right() - 2, m_selPara.lines.first().viewRect.center().y());
            if (textedit::replaceParagraph(*m_doc, m_selPara, m_selPara.text, f) != textedit::EditResult::Failed) {
                const textedit::Paragraph again = textedit::paragraphAt(*m_doc, page, m_selPara.rtl ? at : QPointF(m_objResize.left() + 2, at.y()));
                if (again.valid()) selectObject(page, again.lines.first().objects.first());
                else selectObject(-1, -1);
            }
            m_objResize = QRectF();
            m_objGrab = 0;
            viewport()->update();
            break;
        }
        if (m_selObj >= 0 && m_objGrab >= 2) {
            if (m_objResize.isValid() && m_objResize != m_selObjRect && m_selObjRect.width() > 0 && m_selObjRect.height() > 0) {
                const QRectF& a = m_selObjRect;
                const QRectF& b = m_objResize;
                const double sx = b.width() / a.width(), sy = b.height() / a.height();
                if (m_doc->transformPageObjects(m_selObjPage, m_selGroup, QTransform(sx, 0, 0, sy, b.left() - a.left() * sx, b.top() - a.top() * sy),
                                                tr("Resize object")))
                    m_selObjRect = m_objResize;
            }
            m_objResize = QRectF();
        } else if (m_selObj >= 0 && m_objDrag.manhattanLength() > 0.5) {
            commitObjectMove();
        } else {
            m_objDrag = QPointF();
        }
        m_objGrab = 0;
        viewport()->update();
        break;
    case Tool::Hand:
    case Tool::Select:
    case Tool::InsertText:
    case Tool::Note: break;
    default: finishRubberBand(pos); break;
    }
}

void PdfView::mouseDoubleClickEvent(QMouseEvent* e) {
    if (!m_doc) return;
    QPointF pt;
    int page = pageAtViewport(e->position().toPoint(), &pt);
    if (page < 0) return;
    if (m_doc->formFieldTypeAt(page, pt) > 0) {
        m_doc->formDoubleClick(page, pt, formModifiers(e->modifiers()));
        return;
    }
    int ai = m_doc->annotationAt(page, pt);
    if (ai >= 0) {
        emit annotationActivated(page, ai);
        return;
    }
    // a double click on text edits it (as in Word; Acrobat edits after choosing Edit); a proof-reader selects the word
    if (!m_proofing && (m_tool == Tool::Select || m_tool == Tool::Hand || m_tool == Tool::EditObjects)) {
        textedit::Paragraph para = textedit::paragraphAt(*m_doc, page, pt);
        if (para.valid() && !textedit::isScanText(*m_doc, page, para.lines.first().objects.first())) {
            clearSelection();
            setTool(Tool::EditText);
            beginTextEdit(para);
            return;
        }
    }
    if (selectsText(m_tool) || m_tool == Tool::Hand) {  // select word
        int ci = m_doc->charIndexAt(page, pt, 4.0);
        if (ci < 0) return;
        QString text = m_doc->pageText(page);
        int a = ci, b = ci;
        auto isWord = [&](int i) { return i >= 0 && i < text.size() && wordLetter(text[i]); };
        while (isWord(a - 1)) --a;
        while (isWord(b + 1)) ++b;
        m_selPage = page;
        m_selStart = a;
        m_selEnd = b;
        m_selOne = a == b;
        m_caret = Caret();
        if (m_tool != Tool::Select && m_tool != Tool::Hand && markSelection(kindOf(m_tool))) return;
        emit selectionChanged();
        viewport()->update();
    }
}

void PdfView::wheelEvent(QWheelEvent* e) {
    if (e->modifiers() & Qt::ControlModifier) {
        double steps = e->angleDelta().y() / 120.0;
        if (steps == 0) return;
        setZoom(m_zoom * std::pow(1.15, steps), e->position().toPoint());
        return;
    }
    // Whole pages: a notch of the wheel is a page (or a pair of an open book), as in Acrobat
    if (wholePages() && e->angleDelta().y() != 0 && !(e->modifiers() & Qt::ShiftModifier)) {
        const int dy = e->angleDelta().y();
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        e->accept();
        if (std::abs(dy) % 120 == 0) return turnPages(-dy / 120);
        // a touchpad, or a wheel without notches: small steps add up to a page, and do not run on over the next ones
        if ((dy > 0) != (m_wheelTurn > 0)) m_wheelTurn = 0;
        if (now - m_lastTurn < 300) return;
        m_wheelTurn += dy;
        if (std::abs(m_wheelTurn) < 120) return;
        turnPages(m_wheelTurn > 0 ? -1 : 1);
        m_wheelTurn = 0;
        m_lastTurn = now;
        return;
    }
    // A mouse wheel glides instead of jumping; touchpads (pixel deltas) already scroll smoothly.
    if (e->pixelDelta().isNull() && e->angleDelta().y() != 0 && !(e->modifiers() & Qt::ShiftModifier)) {
        const int notch = std::max(48, viewport()->height() / 7);
        smoothScrollBy(int(std::lround(-e->angleDelta().y() / 120.0 * notch)));
        e->accept();
        return;
    }
    QAbstractScrollArea::wheelEvent(e);
}

static bool animationsEnabled() {
    BOOL on = TRUE;  // Windows: Settings > Accessibility > Visual effects > Animation effects
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &on, 0);
    return on;
}

void PdfView::smoothScrollBy(int dy) {
    QScrollBar* sb = verticalScrollBar();
    const bool running = m_scrollAnim && m_scrollAnim->state() == QAbstractAnimation::Running;
    m_scrollTarget = std::clamp((running ? m_scrollTarget : sb->value()) + dy, sb->minimum(), sb->maximum());
    if (!animationsEnabled()) {
        sb->setValue(m_scrollTarget);
        return;
    }
    if (!m_scrollAnim) {
        m_scrollAnim = new QVariantAnimation(this);
        m_scrollAnim->setEasingCurve(QEasingCurve::OutCubic);
        connect(m_scrollAnim, &QVariantAnimation::valueChanged, this, [this](const QVariant& v) { verticalScrollBar()->setValue(v.toInt()); });
    }
    m_scrollAnim->stop();
    m_scrollAnim->setDuration(180);
    m_scrollAnim->setStartValue(sb->value());
    m_scrollAnim->setEndValue(m_scrollTarget);
    m_scrollAnim->start();
}

void PdfView::setPageColors(int mode) {
    if (mode == m_pageColors) return;
    m_pageColors = mode;
    colourEditors();
    m_cache.clear();
    m_detail.clear();
    m_renderTimer.start();
    viewport()->update();
}

void PdfView::keyPressEvent(QKeyEvent* e) {
    // Tab and Shift+Tab: from field to field in reading order (also into the form from the page)
    if (m_doc && (e->key() == Qt::Key_Tab || e->key() == Qt::Key_Backtab) && !(e->modifiers() & (Qt::ControlModifier | Qt::AltModifier)) &&
        (m_doc->formHasFocus() || ((m_tool == Tool::Select || m_tool == Tool::Hand) && m_doc->hasForm()))) {
        QRectF r;
        const bool back = e->key() == Qt::Key_Backtab || (e->modifiers() & Qt::ShiftModifier);
        const int page = m_doc->focusNextField(!back, &r);
        if (page >= 0) {
            m_formPage = page;
            if (!viewport()->rect().contains(toViewport(page, r).toAlignedRect())) goToPage(page, std::max(0.0, r.top() - 60));
            viewport()->update();
            return;
        }
    }
    if (m_doc && m_doc->formHasFocus()) {
        int page = m_formPage >= 0 ? m_formPage : m_currentPage;
        int vk = int(e->nativeVirtualKey());
        if (e->key() == Qt::Key_Escape) {
            m_doc->formKillFocus();
            return;
        }
        bool handled = vk ? m_doc->formKeyDown(page, vk, formModifiers(e->modifiers())) : false;
        const QString text = e->text();
        if (!text.isEmpty() && !(e->modifiers() & Qt::ControlModifier)) {
            // PDFium edits text (including backspace and Enter) through OnChar;
            // Tab is handled by OnKeyDown (moves to the next field).
            for (QChar ch : text)
                if (ch.unicode() >= 32 || ch == '\r' || ch == '\b')
                    m_doc->formChar(page, ch.unicode(), formModifiers(e->modifiers()));
            handled = true;
        }
        if (handled || vk) return;
    }
    // proof-reading: the correction is typed straight away
    if (m_proofing && m_tool == Tool::Select && !(e->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier))) {
        const QString typed = e->text();
        const bool letters = !typed.isEmpty() && typed.at(0).isPrint() && !typed.at(0).isSpace();
        if (hasSelection()) {
            if (e->key() == Qt::Key_Delete || e->key() == Qt::Key_Backspace) return void(markSelection(proof::Kind::Strike));
            if (e->key() == Qt::Key_Insert) return void(markSelection(proof::Kind::Insert));
            if (letters) return void(markSelection(proof::Kind::Replace, typed));
        } else if (m_caret.page >= 0 && (letters || typed == QLatin1String(" ") || e->key() == Qt::Key_Insert)) {
            return insertAt(m_caret, e->key() == Qt::Key_Insert ? QString() : typed);  // (also a space that is missing)
        }
    }
    // Edit objects without a mouse: Tab / Shift+Tab go from object to object on the page
    if (m_tool == Tool::EditObjects && (e->key() == Qt::Key_Tab || e->key() == Qt::Key_Backtab) && !(e->modifiers() & Qt::ControlModifier)) {
        commitObjectMove();
        const int page = m_selObj >= 0 ? m_selObjPage : m_currentPage;
        const QSizeF ps = m_doc->pageSize(page);
        QVector<int> order;
        for (const auto& o : m_doc->pageObjects(page))
            if (o.rect.width() * o.rect.height() < ps.width() * ps.height() * 0.95 && (o.rect.width() > 2 || o.rect.height() > 2)) order << o.index;
        if (order.isEmpty()) return;
        const bool back = e->key() == Qt::Key_Backtab || (e->modifiers() & Qt::ShiftModifier);
        int at = int(order.indexOf(m_selObj));
        const QVector<int> was = m_selGroup;
        for (int tries = 0; tries < order.size(); ++tries) {
            at = at < 0 ? (back ? int(order.size()) - 1 : 0) : (at + (back ? -1 : 1) + int(order.size())) % int(order.size());
            if (!was.contains(order[at])) break;  // the next one outside the line already selected
        }
        selectObject(page, order[at]);
        const QString kind = m_selObjType == FPDF_PAGEOBJ_IMAGE ? tr("A picture") : m_selObjType == FPDF_PAGEOBJ_TEXT ? tr("A line of text") : tr("A drawing");
        emit statusMessage(tr("%1 is selected: the arrow keys move it, Delete removes it, the menu key shows what else can be done; Tab goes to the next one.")
                               .arg(kind));
        return;
    }
    // a selected object of the page (Edit objects): arrows move it, Delete removes it, Esc lets go
    if (m_tool == Tool::EditObjects && m_selObj >= 0 && !(e->modifiers() & (Qt::ControlModifier | Qt::AltModifier))) {
        const double step = e->modifiers() & Qt::ShiftModifier ? 10 : 1;
        QPointF d;
        switch (e->key()) {
        case Qt::Key_Left: d = {-step, 0}; break;
        case Qt::Key_Right: d = {step, 0}; break;
        case Qt::Key_Up: d = {0, -step}; break;
        case Qt::Key_Down: d = {0, step}; break;
        case Qt::Key_Delete:
        case Qt::Key_Backspace: commitObjectMove(); deleteSelected(); return;
        case Qt::Key_Escape: commitObjectMove(); selectObject(-1, -1); return;
        default: break;
        }
        if (!d.isNull()) {
            // shown at once; kept as one move when the keys stop (one undo step, not one per press)
            m_objDrag += d;
            if (!m_nudgeTimer) {
                m_nudgeTimer = new QTimer(this);
                m_nudgeTimer->setSingleShot(true);
                m_nudgeTimer->setInterval(600);
                connect(m_nudgeTimer, &QTimer::timeout, this, [this] { commitObjectMove(); viewport()->update(); });
            }
            m_nudgeTimer->start();
            viewport()->update();
            return;
        }
    }
    // a selected text box, shape or note: arrows move it (Shift: further), Enter edits it
    if (m_selAnnot >= 0 && !(e->modifiers() & (Qt::ControlModifier | Qt::AltModifier))) {
        QRectF r;
        if (annotMovable(m_selAnnotPage, m_selAnnot, &r)) {
            const double step = e->modifiers() & Qt::ShiftModifier ? 10 : 1;
            QPointF d;
            switch (e->key()) {
            case Qt::Key_Left: d = {-step, 0}; break;
            case Qt::Key_Right: d = {step, 0}; break;
            case Qt::Key_Up: d = {0, -step}; break;
            case Qt::Key_Down: d = {0, step}; break;
            case Qt::Key_Return:
            case Qt::Key_Enter: emit annotationActivated(m_selAnnotPage, m_selAnnot); return;
            default: break;
            }
            if (!d.isNull()) {
                emit annotationGeometryRequested(m_selAnnotPage, m_selAnnot, r.translated(d));
                return;
            }
        }
    }
    const int screenStep = std::max(40, viewport()->height() - 48);  // keep a little of the previous screen in view
    const int lineStep = std::max(40, viewport()->height() / 12);
    if (wholePages() && !(e->modifiers() & (Qt::ControlModifier | Qt::AltModifier))) {
        const int k = e->key();
        if (k == Qt::Key_PageDown || k == Qt::Key_Down || (k == Qt::Key_Space && !(e->modifiers() & Qt::ShiftModifier))) return turnPages(1);
        if (k == Qt::Key_PageUp || k == Qt::Key_Up || k == Qt::Key_Space) return turnPages(-1);
    }
    switch (e->key()) {
    case Qt::Key_PageDown:
        smoothScrollBy(screenStep);
        return;
    case Qt::Key_Space:
        smoothScrollBy((e->modifiers() & Qt::ShiftModifier) ? -screenStep : screenStep);
        return;
    case Qt::Key_PageUp:
        smoothScrollBy(-screenStep);
        return;
    case Qt::Key_Down:
        if (!(e->modifiers() & (Qt::ControlModifier | Qt::AltModifier))) {
            smoothScrollBy(lineStep);
            return;
        }
        break;
    case Qt::Key_Up:
        if (!(e->modifiers() & (Qt::ControlModifier | Qt::AltModifier))) {
            smoothScrollBy(-lineStep);
            return;
        }
        break;
    case Qt::Key_Home:
        goToPage(0);
        return;
    case Qt::Key_End: goToPage(int(m_pageRects.size()) - 1); return;
    case Qt::Key_Delete:
        deleteSelected();
        return;
    case Qt::Key_Escape:
        if (m_painter != Painter::Off) {  // first Esc: only the format painter stops
            stopPainter();
            emit statusMessage(tr("Format painter stopped."));
            return;
        }
        clearSelection();
        m_caret = Caret();
        m_rubber = QRect();
        m_selAnnot = m_selObj = -1;
        if (m_tool != Tool::Select) setTool(Tool::Select);  // back to the arrow, the everyday tool
        viewport()->update();
        return;
    default: break;
    }
    if (e->matches(QKeySequence::Copy)) {
        copySelection();
        return;
    }
    QAbstractScrollArea::keyPressEvent(e);
}

void PdfView::keyReleaseEvent(QKeyEvent* e) {
    if (m_doc && m_doc->formHasFocus() && e->nativeVirtualKey()) {
        m_doc->formKeyUp(m_formPage >= 0 ? m_formPage : m_currentPage, int(e->nativeVirtualKey()), formModifiers(e->modifiers()));
        return;
    }
    QAbstractScrollArea::keyReleaseEvent(e);
}

void PdfView::contextMenuEvent(QContextMenuEvent* e) {
    if (!m_doc) return;
    QPointF pt;
    int page = pageAtViewport(e->pos(), &pt);
    // from the keyboard (the menu key, Shift+F10): the menu of the selected object, at the object
    if (m_tool == Tool::EditObjects && e->reason() == QContextMenuEvent::Keyboard && m_selObj >= 0) {
        commitObjectMove();
        const QRectF vr = toViewport(m_selObjPage, m_selObjRect);
        objectMenu(m_selObjPage, viewport()->mapToGlobal(vr.center().toPoint()));
        return;
    }
    if (m_tool == Tool::EditObjects && page >= 0) {
        commitObjectMove();
        const int oi = m_doc->pageObjectAt(page, pt);
        if (oi >= 0) {
            selectObject(page, oi);
            objectMenu(page, e->globalPos());
            return;
        }
    }
    int ai = page >= 0 ? m_doc->annotationAt(page, pt) : -1;
    if (ai >= 0) {
        m_selAnnotPage = page;
        m_selAnnot = ai;
        viewport()->update();
    }
    emit contextMenuRequestedAt(page, pt, e->globalPos());
}

}  // namespace yeria
