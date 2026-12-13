#include "ui/ReaderView.h"

#include "app/Icons.h"
#include "app/Settings.h"
#include "core/PdfDocument.h"
#include "core/RenderWorker.h"

#include <QApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QScrollBar>
#include <QTextBlock>
#include <QTextDocument>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QtConcurrent>

#include <algorithm>
#include <cmath>

namespace yeria {

// ===================================================================== ReaderBrowser
void ReaderBrowser::wheelEvent(QWheelEvent* e) {
    if (e->modifiers() & Qt::ControlModifier) {
        if (e->angleDelta().y() != 0) emit fontStep(e->angleDelta().y() > 0 ? 1 : -1);
        e->accept();
        return;
    }
    QTextBrowser::wheelEvent(e);
}

void ReaderBrowser::keyPressEvent(QKeyEvent* e) {
    if (e->modifiers() & Qt::ControlModifier) {
        if (e->key() == Qt::Key_Plus || e->key() == Qt::Key_Equal) return emit fontStep(1);
        if (e->key() == Qt::Key_Minus) return emit fontStep(-1);
    }
    QTextBrowser::keyPressEvent(e);
}

// Lines stay readable: about 70 characters wide, centred, however wide the window is.
void ReaderBrowser::resizeEvent(QResizeEvent* e) {
    QTextBrowser::resizeEvent(e);
    const int maxW = QFontMetrics(document()->defaultFont()).averageCharWidth() * 72;
    const int side = std::max(16, (viewport()->width() + viewportMargins().left() + viewportMargins().right() - maxW) / 2);
    if (side != viewportMargins().left()) setViewportMargins(side, 12, side, 12);
}

// ===================================================================== ReaderView
ReaderView::ReaderView(QWidget* parent) : QWidget(parent) {
    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(0);
    auto* bar = new QHBoxLayout;
    bar->setContentsMargins(8, 6, 8, 6);
    auto* title = new QLabel(tr("<b>Reading view</b>"), this);
    m_status = new QLabel(this);
    m_smaller = new QToolButton(this);
    m_larger = new QToolButton(this);
    m_close = new QToolButton(this);
    m_smaller->setText(tr("A-"));
    m_larger->setText(tr("A+"));
    m_smaller->setToolTip(tr("Smaller text (Ctrl+minus)"));
    m_larger->setToolTip(tr("Larger text (Ctrl+plus)"));
    m_smaller->setAccessibleName(tr("Smaller text"));
    m_larger->setAccessibleName(tr("Larger text"));
    m_close->setIcon(Icons::get(QStringLiteral("file")));
    m_close->setText(tr("Back to the pages"));
    m_close->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    for (QToolButton* b : {m_smaller, m_larger}) {
        QFont f = b->font();
        f.setBold(true);
        f.setPointSizeF(f.pointSizeF() * 1.2);
        b->setFont(f);
        b->setMinimumSize(36, 32);
    }
    bar->addWidget(title);
    bar->addSpacing(12);
    bar->addWidget(m_status, 1);
    bar->addWidget(m_smaller);
    bar->addWidget(m_larger);
    bar->addSpacing(12);
    bar->addWidget(m_close);
    lay->addLayout(bar);
    m_text = new ReaderBrowser(this);
    m_text->setOpenLinks(false);
    m_text->setFrameShape(QFrame::NoFrame);
    m_text->setAccessibleName(tr("Document text"));
    lay->addWidget(m_text, 1);

    m_pt = Settings::instance().raw().value(QStringLiteral("reader/fontPt"), 16.0).toDouble();
    connect(m_smaller, &QToolButton::clicked, this, [this] { changeFont(-1); });
    connect(m_larger, &QToolButton::clicked, this, [this] { changeFont(1); });
    connect(m_text, &ReaderBrowser::fontStep, this, &ReaderView::changeFont);
    connect(m_close, &QToolButton::clicked, this, &ReaderView::closeRequested);
    connect(&m_watcher, &QFutureWatcherBase::finished, this, [this] { build(m_watcher.result()); });
    applyFont();
}

void ReaderView::changeFont(int step) {
    static const double sizes[] = {10, 12, 14, 16, 18, 20, 24, 28, 32, 40, 48, 60, 72};
    const double* it = step > 0 ? std::upper_bound(std::begin(sizes), std::end(sizes), m_pt) : std::lower_bound(std::begin(sizes), std::end(sizes), m_pt);
    if (step > 0 && it != std::end(sizes)) m_pt = *it;
    else if (step < 0 && it != std::begin(sizes)) m_pt = *(it - 1);
    Settings::instance().raw().setValue(QStringLiteral("reader/fontPt"), m_pt);
    // keep the reading position while the text reflows
    const QTextCursor top = m_text->cursorForPosition(QPoint(4, 4));
    applyFont();
    QTextCursor c = top;
    m_text->setTextCursor(c);
    m_text->verticalScrollBar()->setValue(m_text->cursorRect(c).top() + m_text->verticalScrollBar()->value() - 4);
}

void ReaderView::applyFont() {
    QFont f = m_text->document()->defaultFont();
    f.setPointSizeF(m_pt);
    m_text->document()->setDefaultFont(f);
    m_status->setText(tr("Text size %1").arg(m_pt));
    m_smaller->setEnabled(m_pt > 10);
    m_larger->setEnabled(m_pt < 72);
    QResizeEvent ev(m_text->size(), m_text->size());
    QApplication::sendEvent(m_text, &ev);
}

void ReaderView::setPageColors(int mode) {
    m_colors = mode;
    applyColors();
}

void ReaderView::applyColors() {
    // a style sheet: the Windows 11 style would otherwise keep its own (dim) colours
    const char* css = m_colors == kColorsDark    ? "QTextBrowser { background: #1c1c1c; color: #ececec; selection-background-color: #3a6ea5; }"
                      : m_colors == kColorsSepia ? "QTextBrowser { background: #f5ecd6; color: #281e14; selection-background-color: #c9a96e; }"
                                                 : "QTextBrowser { background: #ffffff; color: #000000; selection-background-color: #9cc3f5; }";
    m_text->setStyleSheet(QString::fromLatin1(css));
}

int ReaderView::currentPage() const {
    // the last page marker above the top of the view
    const QTextCursor c = m_text->cursorForPosition(QPoint(4, 4));
    int page = m_startPage;
    for (QTextBlock b = m_text->document()->begin(); b.isValid() && b.position() <= c.position(); b = b.next()) {
        const QVariant v = b.blockFormat().property(QTextFormat::UserProperty);
        if (v.isValid()) page = v.toInt();
    }
    return page;
}

void ReaderView::load(PdfDocument* doc, int page) {
    m_doc = doc;
    m_startPage = page;
    applyColors();
    m_text->setPlainText(tr("Preparing the text..."));
    m_watcher.setFuture(QtConcurrent::run([doc] { return layout::analyze(*doc); }));
    m_text->setFocus();
}

void ReaderView::build(const QVector<layout::Page>& pages) {
    QTextDocument* d = m_text->document();
    d->clear();
    QString html;
    int image = 0;
    auto dir = [](bool rtl) { return rtl ? QStringLiteral("rtl") : QStringLiteral("ltr"); };
    for (int pi = 0; pi < pages.size(); ++pi) {
        html += QStringLiteral("<p align=\"center\" style=\"color:gray; margin-top:18px; margin-bottom:6px; font-size:small;\"><a name=\"p%1\"></a>%2</p>")
                    .arg(pi)
                    .arg(tr("Page %1").arg(pi + 1));
        const auto& blocks = pages[pi].blocks;
        for (int i = 0; i < blocks.size(); ++i) {
            const layout::Block& b = blocks[i];
            const QString text = b.text.toHtmlEscaped();
            switch (b.kind) {
            case layout::Block::Kind::Heading:
                html += QStringLiteral("<h%1 dir=\"%2\">%3</h%1>").arg(std::clamp(b.level, 1, 3)).arg(dir(b.rtl), text);
                break;
            case layout::Block::Kind::ListItem: {
                const bool first = i == 0 || blocks[i - 1].kind != layout::Block::Kind::ListItem || blocks[i - 1].ordered != b.ordered;
                const bool last = i + 1 == blocks.size() || blocks[i + 1].kind != layout::Block::Kind::ListItem || blocks[i + 1].ordered != b.ordered;
                if (first) html += b.ordered ? QStringLiteral("<ol dir=\"%1\">").arg(dir(b.rtl)) : QStringLiteral("<ul dir=\"%1\">").arg(dir(b.rtl));
                html += QStringLiteral("<li>%1</li>").arg(text);
                if (last) html += b.ordered ? QStringLiteral("</ol>") : QStringLiteral("</ul>");
                break;
            }
            case layout::Block::Kind::Image: {
                const QString name = QStringLiteral("yeria-image-%1").arg(++image);
                QImage img = b.image;
                if (img.width() > 900) img = img.scaledToWidth(900, Qt::SmoothTransformation);
                d->addResource(QTextDocument::ImageResource, QUrl(name), img);
                html += QStringLiteral("<p align=\"center\"><img src=\"%1\" width=\"%2\"></p>").arg(name).arg(std::min(900, img.width()));
                break;
            }
            case layout::Block::Kind::Table: {
                html += QStringLiteral("<table dir=\"%1\" border=\"1\" cellspacing=\"0\" cellpadding=\"6\" width=\"100%\" "
                                       "style=\"border-color:gray; border-style:solid; margin-top:10px; margin-bottom:10px;\">")
                            .arg(dir(b.rtl));
                for (int r = 0; r < b.rows; ++r) {
                    html += QStringLiteral("<tr>");
                    // Qt lays tables out left to right whatever their direction: a right-to-left
                    // table is written in the order it is seen, its first column last
                    QVector<layout::TableCell> row;
                    for (const layout::TableCell& c : b.cells)
                        if (c.row == r) row.push_back(c);
                    if (b.rtl) std::reverse(row.begin(), row.end());
                    for (const layout::TableCell& c : std::as_const(row)) {
                        QString cell = c.text.toHtmlEscaped().replace('\n', QLatin1String("<br>"));
                        if (c.bold) cell = QStringLiteral("<b>%1</b>").arg(cell);
                        html += QStringLiteral("<td dir=\"%1\" align=\"%2\" colspan=\"%3\" rowspan=\"%4\">%5</td>")
                                    .arg(dir(c.text.isEmpty() ? b.rtl : c.rtl), (c.text.isEmpty() ? b.rtl : c.rtl) ? QStringLiteral("right") : QStringLiteral("left"))
                                    .arg(c.colSpan)
                                    .arg(c.rowSpan)
                                    .arg(cell.isEmpty() ? QStringLiteral("&nbsp;") : cell);
                    }
                    html += QStringLiteral("</tr>");
                }
                html += QStringLiteral("</table>");
                break;
            }
            default:
                html += QStringLiteral("<p dir=\"%1\" style=\"line-height:150%;\">%2</p>").arg(dir(b.rtl), text);
                break;
            }
        }
    }
    if (pages.isEmpty() || html.count(QLatin1String("<p dir")) + html.count(QLatin1String("<h")) + html.count(QLatin1String("<li>")) + html.count(QLatin1String("<td")) == 0)
        html += QStringLiteral("<p align=\"center\">%1</p>").arg(tr("This document has no text to show. If it is a scan, use Tools > Recognize text (OCR) first."));
    m_text->setHtml(html);
    // remember which page each part comes from (for "back to the pages" at the same place)
    int page = 0;
    for (QTextBlock b = d->begin(); b.isValid(); b = b.next()) {
        const QString t = b.text();
        if (b.blockFormat().alignment() & Qt::AlignHCenter) {
            bool ok = false;
            const int n = t.section(' ', -1).toInt(&ok);
            if (ok && t == tr("Page %1").arg(n)) {
                page = n - 1;
                QTextBlockFormat f = b.blockFormat();
                f.setProperty(QTextFormat::UserProperty, page);
                QTextCursor(b).setBlockFormat(f);
            }
        }
    }
    applyFont();
    m_text->scrollToAnchor(QStringLiteral("p%1").arg(m_startPage));
}

}  // namespace yeria
