#include "ui/TextBoxEditor.h"

#include "app/Icons.h"
#include "app/SpellCheck.h"

#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QColorDialog>
#include <QComboBox>
#include <QFontComboBox>
#include "ui/FontChoice.h"
#include <QFrame>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QContextMenuEvent>
#include <QMenu>
#include <QPlainTextEdit>
#include <QTimer>
#include <QToolButton>

#include <algorithm>
#include <cmath>

namespace yeria {

namespace {

// Enter starts a new line; Esc or Ctrl+Enter finish; leaving the box finishes as well.
class BoxEdit : public QPlainTextEdit {
public:
    using QPlainTextEdit::QPlainTextEdit;
    std::function<void()> onFinish, onFocusOut;

protected:
    void keyPressEvent(QKeyEvent* e) override {
        if (e->key() == Qt::Key_Escape || ((e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) && (e->modifiers() & Qt::ControlModifier))) {
            if (onFinish) onFinish();
            return;
        }
        QPlainTextEdit::keyPressEvent(e);
    }
    void focusOutEvent(QFocusEvent* e) override {
        QPlainTextEdit::focusOutEvent(e);
        if (e->reason() != Qt::PopupFocusReason && onFocusOut) onFocusOut();
    }
    // right-click on a word with a red line: the suggested spellings come first
    void contextMenuEvent(QContextMenuEvent* e) override {
        QMenu* m = createStandardContextMenu(e->pos());
        addSpellingSuggestions(this, e->pos(), m);
        m->exec(e->globalPos());
        delete m;
    }
};

const double kSizes[] = {8, 9, 10, 11, 12, 14, 16, 18, 20, 24, 28, 32, 36, 48, 60, 72};

}  // namespace

TextBoxEditor::TextBoxEditor(QWidget* viewport, int page, int replaceIndex, const QRectF& box, bool newBox, const QString& text,
                             const tools::TextStyle& style, const QSizeF& pageSize, QObject* parent, int growLeft)
    : QObject(parent), m_page(page), m_replace(replaceIndex), m_style(style), m_pageSize(pageSize) {
    if (m_style.font.pointSizeF() <= 0) m_style.font.setPointSizeF(12);
    // where the box stays while it grows: right-to-left text grows to the left
    m_fixedSide = growLeft >= 0;  // beside a label the side is known, whatever is typed (also numbers)
    const bool rtl = m_fixedSide ? growLeft == 1 : tools::textDirection(m_style, text) == Qt::RightToLeft;
    if (newBox) {
        m_width = box.width() > 8 ? box.width() : 0;
        m_rtlAnchor = rtl && m_width == 0;
        m_anchor = m_rtlAnchor ? QPointF(box.left(), box.top()) : box.topLeft();
        if (m_width > 0) m_anchor = box.topLeft();
    } else {
        m_original = box;
        m_width = box.width();
        m_anchor = box.topLeft();
    }

    auto* edit = new BoxEdit(viewport);
    m_edit = edit;
    edit->setFrameShape(QFrame::NoFrame);
    edit->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    edit->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    edit->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    edit->document()->setDocumentMargin(2);
    edit->setAccessibleName(tr("Text box"));
    new SpellHighlighter(edit->document());  // red wavy line under misspelled words (Windows dictionaries)
    edit->setPlainText(text);
    edit->onFinish = [this] {
        if (!m_done) {
            m_done = true;
            emit finished();
        }
    };
    edit->onFocusOut = [this] { QTimer::singleShot(0, this, &TextBoxEditor::checkFocus); };
    connect(edit, &QPlainTextEdit::textChanged, this, [this] {
        // the first letters decide which way a new box grows
        if (m_original.isNull() && m_width == 0 && !m_fixedSide) {
            const QString t = this->text();
            if (!t.isEmpty()) {
                const bool rtl = tools::textDirection(m_style, t) == Qt::RightToLeft;
                if (rtl != m_rtlAnchor) {
                    const QRectF r = boxRect();
                    m_rtlAnchor = rtl;
                    m_anchor = rtl ? QPointF(r.right(), r.top()) : r.topLeft();
                }
            }
        }
        emit changed();
    });

    // the formatting bar
    auto* bar = new QFrame(viewport);
    m_bar = bar;
    bar->setObjectName(QStringLiteral("yeriaTextBar"));
    // its own background: it floats over the (white) page in light and dark themes alike
    bar->setStyleSheet(QStringLiteral("QFrame#yeriaTextBar { background: palette(window); border: 1px solid palette(mid); border-radius: 6px; }"));
    bar->setAccessibleName(tr("Text formatting"));
    auto* lay = new QHBoxLayout(bar);
    lay->setContentsMargins(4, 3, 4, 3);
    lay->setSpacing(4);
    m_font = new QFontComboBox(bar);
    onlyEmbeddable(m_font);
    m_font->setCurrentFont(m_style.font);
    m_font->setAccessibleName(tr("Font"));
    m_font->setMinimumWidth(170);
    m_font->setMaximumWidth(240);
    m_size = new QComboBox(bar);
    m_size->setEditable(true);
    m_size->setAccessibleName(tr("Text size"));
    for (double s : kSizes) m_size->addItem(QString::number(s));
    m_size->setCurrentText(QString::number(m_style.font.pointSizeF()));
    m_size->setMinimumContentsLength(3);
    m_size->setMinimumWidth(64);
    m_bold = new QToolButton(bar);
    m_bold->setText(tr("B", "bold"));
    m_bold->setToolTip(tr("Bold"));
    m_bold->setAccessibleName(tr("Bold"));
    m_bold->setCheckable(true);
    m_bold->setChecked(m_style.font.bold());
    QFont bf = m_bold->font();
    bf.setBold(true);
    m_bold->setFont(bf);
    m_italic = new QToolButton(bar);
    m_italic->setText(tr("I", "italic"));
    m_italic->setToolTip(tr("Italic"));
    m_italic->setAccessibleName(tr("Italic"));
    m_italic->setCheckable(true);
    m_italic->setChecked(m_style.font.italic());
    QFont itf = m_italic->font();
    itf.setItalic(true);
    m_italic->setFont(itf);
    auto* color = new QToolButton(bar);
    color->setToolTip(tr("Text colour"));
    color->setAccessibleName(tr("Text colour"));
    color->setPopupMode(QToolButton::InstantPopup);
    color->setIcon(Icons::colorSwatch(m_style.color));
    auto* menu = new QMenu(color);
    const std::pair<QColor, const char*> colors[] = {
        {Qt::black, QT_TR_NOOP("Black")}, {QColor(0, 51, 153), QT_TR_NOOP("Dark blue")}, {QColor(0, 102, 204), QT_TR_NOOP("Blue")},
        {QColor(200, 0, 0), QT_TR_NOOP("Red")}, {QColor(0, 128, 0), QT_TR_NOOP("Green")}, {QColor(230, 110, 0), QT_TR_NOOP("Orange")},
        {QColor(110, 40, 150), QT_TR_NOOP("Purple")}, {QColor(100, 100, 100), QT_TR_NOOP("Grey")}};
    for (const auto& c : colors) {
        const QColor col = c.first;
        menu->addAction(Icons::colorSwatch(col), tr(c.second), this, [this, color, col] {
            m_style.color = col;
            color->setIcon(Icons::colorSwatch(col));
            applyStyle();
        });
    }
    menu->addSeparator();
    menu->addAction(tr("More colours..."), this, [this, color] {
        const QColor c = QColorDialog::getColor(m_style.color, m_edit, tr("Text colour"));
        if (c.isValid()) {
            m_style.color = c;
            color->setIcon(Icons::colorSwatch(c));
            applyStyle();
        }
        focus();
    });
    color->setMenu(menu);
    // a white background covers what is under the box (a word on a scan, a mistake on the page)
    auto* cover = new QToolButton(bar);
    cover->setText(tr("White background"));
    cover->setToolTip(tr("White background: covers what is under the box"));
    cover->setAccessibleName(tr("White background"));
    cover->setCheckable(true);
    cover->setChecked(m_style.background.alpha() > 0);
    connect(cover, &QToolButton::toggled, this, [this](bool on) {
        m_style.background = on ? QColor(Qt::white) : QColor(255, 255, 255, 0);
        applyStyle();
        focus();
    });
    // the writing direction: right to left (Hebrew) unless chosen otherwise
    auto* dir = new QToolButton(bar);
    dir->setCheckable(true);
    dir->setAccessibleName(tr("Writing direction"));
    auto showDir = [this, dir] {
        const bool rtl = tools::textDirection(m_style, this->text()) == Qt::RightToLeft;
        dir->setText(rtl ? tr("Right to left") : tr("Left to right"));
        dir->setToolTip(rtl ? tr("Writing right to left. Click to write left to right.") : tr("Writing left to right. Click to write right to left."));
    };
    showDir();
    connect(dir, &QToolButton::clicked, this, [this, showDir] {
        m_style.direction = tools::textDirection(m_style, this->text()) == Qt::RightToLeft ? Qt::LeftToRight : Qt::RightToLeft;
        showDir();
        applyStyle();
        focus();
    });
    for (QToolButton* b : {m_bold, m_italic, color, cover, dir}) b->setMinimumSize(30, 28);
    for (QWidget* w : std::initializer_list<QWidget*>{m_font, m_size, m_bold, m_italic, color, cover, dir}) lay->addWidget(w);
    // a header or footer: what changes from page to page is put in with a button
    if (!m_style.group.isEmpty()) {
        const std::pair<const char*, const char*> fields[] = {
            {QT_TR_NOOP("Page number"), "{page}"}, {QT_TR_NOOP("Number of pages"), "{pages}"}, {QT_TR_NOOP("Date"), "{date}"}};
        for (const auto& f : fields) {
            auto* b = new QToolButton(bar);
            b->setText(tr(f.first));
            b->setToolTip(tr("Puts in %1: it shows on each page as it is there").arg(QString::fromLatin1(f.second)));
            b->setMinimumSize(30, 28);
            const QString token = QString::fromLatin1(f.second);
            connect(b, &QToolButton::clicked, this, [this, token] {
                if (m_edit) m_edit->insertPlainText(token);
                focus();
            });
            lay->addWidget(b);
        }
    }
    bar->adjustSize();

    connect(m_font, &QFontComboBox::currentFontChanged, this, [this](const QFont& f) {
        const double pt = m_style.font.pointSizeF();
        const bool b = m_style.font.bold(), i = m_style.font.italic();
        m_style.font = f;
        m_style.font.setPointSizeF(pt);
        m_style.font.setBold(b);
        m_style.font.setItalic(i);
        applyStyle();
        focus();
    });
    connect(m_size, &QComboBox::currentTextChanged, this, [this](const QString& s) {
        bool ok = false;
        const double v = QLocale().toDouble(s, &ok);
        const double pt = ok ? v : s.toDouble(&ok);
        if (ok && pt >= 4 && pt <= 300) {
            m_style.font.setPointSizeF(pt);
            applyStyle();
        }
    });
    connect(m_size, &QComboBox::activated, this, [this] { focus(); });
    connect(m_bold, &QToolButton::toggled, this, [this](bool on) {
        m_style.font.setBold(on);
        applyStyle();
        focus();
    });
    connect(m_italic, &QToolButton::toggled, this, [this](bool on) {
        m_style.font.setItalic(on);
        applyStyle();
        focus();
    });
    applyStyle();
    edit->show();
    bar->show();
}

TextBoxEditor::~TextBoxEditor() {
    delete m_edit.data();
    delete m_bar.data();
}

QString TextBoxEditor::text() const { return m_edit ? m_edit->toPlainText() : QString(); }

QPlainTextEdit* TextBoxEditor::editor() const { return m_edit; }

void TextBoxEditor::applyStyle() {
    if (!m_edit) return;
    QFont f = m_style.font;
    f.setPixelSize(std::max(4, int(std::lround(m_style.font.pointSizeF() * m_pxPerPt))));
    m_edit->setFont(f);
    QTextOption opt = m_edit->document()->defaultTextOption();
    const Qt::LayoutDirection dir = tools::textDirection(m_style, text());
    opt.setTextDirection(dir);
    m_edit->setLayoutDirection(dir);
    opt.setAlignment(Qt::Alignment(int(m_style.align) & int(Qt::AlignHorizontal_Mask)));  // "leading" follows the direction
    m_edit->document()->setDefaultTextOption(opt);
    const QColor bg = m_style.background.alpha() > 0 ? m_style.background : QColor(255, 255, 255, 0);
    m_edit->setStyleSheet(QStringLiteral("QPlainTextEdit { background: %1; color: %2; border: 1px dashed palette(highlight); }")
                              .arg(bg.alpha() > 0 ? bg.name() : QStringLiteral("transparent"), m_style.color.name()));
    emit changed();
}

QRectF TextBoxEditor::boxRect() const {
    const QString t = text().isEmpty() ? QStringLiteral("M") : text();
    QSizeF size;
    if (m_width > 0) {
        size = tools::textBoxSize(t, m_style, m_width);
    } else {
        // grows with the text up to the edge of the page, then wraps
        const double room = std::max(60.0, m_rtlAnchor ? m_anchor.x() - 8 : m_pageSize.width() - m_anchor.x() - 8);
        size = tools::textBoxSize(t, m_style);
        size.setWidth(std::max(size.width(), 40.0));
        if (size.width() > room) size = tools::textBoxSize(t, m_style, room);
    }
    if (!m_original.isNull()) size.setHeight(std::max(size.height(), 8.0));
    return m_rtlAnchor ? QRectF(QPointF(m_anchor.x() - size.width(), m_anchor.y()), size) : QRectF(m_anchor, size);
}

void TextBoxEditor::place(const std::function<QRectF(const QRectF&)>& toViewport, double pxPerPt) {
    if (!m_edit || !m_bar) return;
    if (std::abs(pxPerPt - m_pxPerPt) > 1e-6) {
        m_pxPerPt = pxPerPt;
        applyStyle();
    }
    // a little extra room so the editor never wraps sooner than the box will
    const QRectF r = toViewport(boxRect());
    const QRect g = r.adjusted(-2, -2, 2 + m_edit->font().pixelSize() * 0.6, 2).toAlignedRect();
    if (m_edit->geometry() != g) m_edit->setGeometry(g);
    m_bar->layout()->activate();
    const QSize bs = m_bar->sizeHint().expandedTo(m_bar->minimumSizeHint());
    QPoint bp(g.left(), g.top() - bs.height() - 6);
    if (bp.y() < 0) bp.setY(g.bottom() + 6);
    const QWidget* vp = m_edit->parentWidget();
    bp.setX(std::clamp(bp.x(), 0, std::max(0, vp->width() - bs.width())));
    m_bar->setGeometry(QRect(bp, bs));
}

void TextBoxEditor::focus() {
    if (!m_edit) return;
    m_edit->setFocus();
    m_edit->activateWindow();
}

bool TextBoxEditor::focusInside() const {
    QWidget* f = QApplication::focusWidget();
    if (QApplication::activePopupWidget() || QApplication::activeModalWidget()) return true;
    if (!f) return false;
    return f == m_edit || (m_bar && (f == m_bar || m_bar->isAncestorOf(f)));
}

void TextBoxEditor::checkFocus() {
    if (m_done || focusInside()) return;
    // the window lost focus to another program: keep typing when it comes back
    if (!QApplication::activeWindow()) return;
    m_done = true;
    emit finished();
}

}  // namespace yeria
