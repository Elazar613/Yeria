#include "ui/ParagraphEditor.h"

#include "app/Icons.h"
#include "app/SpellCheck.h"

#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QColorDialog>
#include <QComboBox>
#include <QFontComboBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLocale>
#include <QMenu>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QTextBlock>
#include <QTimer>
#include <QToolButton>

#include <cmath>

namespace yeria {

namespace {
const double kSizes[] = {6, 7, 8, 9, 10, 10.5, 11, 12, 14, 16, 18, 20, 24, 28, 32, 36, 48, 60, 72};

// Enter keeps the text, Shift+Enter starts a new line, Esc cancels; the formatting keys of a
// word processor work here too
class WordsEdit : public QPlainTextEdit {
public:
    using QPlainTextEdit::QPlainTextEdit;
    std::function<void()> onCommit, onCancel, onFocusOut;
    std::function<bool(QKeyEvent*, bool)> onShortcut;  // (key, only asking): true = this editor's key

protected:
    // the editor's keys come before the window's shortcuts (Ctrl+B is "bold" here, not "bookmark")
    bool event(QEvent* e) override {
        if (e->type() == QEvent::ShortcutOverride && onShortcut && onShortcut(static_cast<QKeyEvent*>(e), true)) {
            e->accept();
            return true;
        }
        return QPlainTextEdit::event(e);
    }
    void keyPressEvent(QKeyEvent* e) override {
        if (onShortcut && onShortcut(e, false)) return;
        if (e->key() == Qt::Key_Escape && onCancel) return onCancel();
        if ((e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) && !(e->modifiers() & Qt::ShiftModifier) && onCommit) return onCommit();
        QPlainTextEdit::keyPressEvent(e);
    }
    void focusOutEvent(QFocusEvent* e) override {
        QPlainTextEdit::focusOutEvent(e);
        if (e->reason() != Qt::PopupFocusReason && e->reason() != Qt::ActiveWindowFocusReason && onFocusOut) onFocusOut();
    }
    void contextMenuEvent(QContextMenuEvent* e) override {
        QMenu* m = createStandardContextMenu(e->pos());
        addSpellingSuggestions(this, e->pos(), m);
        m->exec(e->globalPos());
        delete m;
    }
};

QToolButton* toolButton(QWidget* parent, const QString& icon, const QString& text, const QString& tip, bool checkable) {
    auto* b = new QToolButton(parent);
    if (!icon.isEmpty()) b->setIcon(Icons::get(icon));
    else b->setText(text);
    b->setToolTip(tip);
    b->setAccessibleName(tip);
    b->setCheckable(checkable);
    b->setMinimumSize(30, 28);
    b->setFocusPolicy(Qt::TabFocus);
    return b;
}
}  // namespace

ParagraphEditor::ParagraphEditor(QWidget* viewport, const textedit::Paragraph& para, std::function<QRectF(const QRectF&)> toViewport,
                                 std::function<double()> pxPerPt, QObject* parent)
    : QObject(parent), m_para(para), m_toViewport(std::move(toViewport)), m_pxPerPt(std::move(pxPerPt)) {
    m_format = m_original = textedit::formatOf(para);

    auto* ed = new WordsEdit(viewport);
    m_edit = ed;
    ed->setAccessibleName(tr("Text on the page"));
    ed->setLayoutDirection(para.rtl ? Qt::RightToLeft : Qt::LeftToRight);
    ed->document()->setDocumentMargin(1);
    ed->setLineWrapMode(para.lines.size() > 1 ? QPlainTextEdit::WidgetWidth : QPlainTextEdit::NoWrap);
    ed->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    ed->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    ed->setFrameShape(QFrame::NoFrame);
    ed->setPlainText(para.text);
    new SpellHighlighter(ed->document());
    ed->onCommit = [this] {
        if (!m_done) {
            m_done = true;
            emit finished(true);
        }
    };
    ed->onCancel = [this] {
        if (!m_done) {
            m_done = true;
            emit finished(false);
        }
    };
    ed->onFocusOut = [this] { QTimer::singleShot(0, this, &ParagraphEditor::checkFocus); };
    ed->onShortcut = [this](QKeyEvent* e, bool ask) {
        const auto mods = e->modifiers();
        // the key itself, whatever the keyboard language (Hebrew letters on the same keys)
        const quint32 vk = e->nativeVirtualKey();
        std::function<void()> act;
        if ((mods & Qt::AltModifier) && !(mods & Qt::ControlModifier)) {  // Alt+arrows move the paragraph
            const double step = (mods & Qt::ShiftModifier) ? 10 : 1;
            switch (e->key()) {
            case Qt::Key_Left: act = [this, step] { moveBy({-step, 0}); }; break;
            case Qt::Key_Right: act = [this, step] { moveBy({step, 0}); }; break;
            case Qt::Key_Up: act = [this, step] { moveBy({0, -step}); }; break;
            case Qt::Key_Down: act = [this, step] { moveBy({0, step}); }; break;
            default: break;
            }
        } else if ((mods & Qt::ControlModifier) && !(mods & Qt::AltModifier)) {
            const bool shift = mods & Qt::ShiftModifier;
            switch (vk) {
            case 'B': if (!shift) act = [this] { m_bold->toggle(); }; break;
            case 'I': if (!shift) act = [this] { m_italic->toggle(); }; break;
            case 'U': if (!shift) act = [this] { m_underline->toggle(); }; break;
            case 'R': if (!shift) act = [this] { setAlign(Qt::AlignRight); }; break;
            case 'E': if (!shift) act = [this] { setAlign(Qt::AlignHCenter); }; break;
            case 'L': if (!shift) act = [this] { setAlign(Qt::AlignLeft); }; break;
            case 0xDD: act = [this] { changeSize(1); }; break;   // "]" (and Ctrl+Shift+] too)
            case 0xDB: act = [this] { changeSize(-1); }; break;  // "["
            case 0xBE: if (shift) act = [this] { changeSize(1); }; break;   // Ctrl+Shift+> as in Word
            case 0xBC: if (shift) act = [this] { changeSize(-1); }; break;  // Ctrl+Shift+<
            default: break;
            }
        }
        if (!act) return false;
        if (!ask) act();
        return true;
    };
    connect(ed, &QPlainTextEdit::textChanged, this, &ParagraphEditor::place);

    // ---- the formatting bar
    auto* bar = new QFrame(viewport);
    m_bar = bar;
    bar->setObjectName(QStringLiteral("yeriaParaBar"));
    bar->setStyleSheet(QStringLiteral("QFrame#yeriaParaBar { background: palette(window); border: 1px solid palette(mid); border-radius: 6px; }"));
    bar->setAccessibleName(tr("Text formatting"));
    auto* lay = new QHBoxLayout(bar);
    lay->setContentsMargins(4, 3, 4, 3);
    lay->setSpacing(3);
    m_font = new QFontComboBox(bar);
    m_font->setCurrentFont(QFont(m_format.family));
    m_font->setAccessibleName(tr("Font"));
    m_font->setMinimumWidth(150);
    m_font->setMaximumWidth(220);
    m_size = new QComboBox(bar);
    m_size->setEditable(true);
    m_size->setAccessibleName(tr("Text size"));
    for (double s : kSizes) m_size->addItem(QLocale().toString(s));
    m_size->setCurrentText(QLocale().toString(std::round(m_format.size * 10) / 10));
    m_size->setMinimumContentsLength(3);
    m_bold = toolButton(bar, {}, tr("B", "bold"), tr("Bold (Ctrl+B)"), true);
    m_italic = toolButton(bar, {}, tr("I", "italic"), tr("Italic (Ctrl+I)"), true);
    m_underline = toolButton(bar, "underline", {}, tr("Underline (Ctrl+U)"), true);
    QFont bf = m_bold->font();
    bf.setBold(true);
    m_bold->setFont(bf);
    QFont itf = m_italic->font();
    itf.setItalic(true);
    m_italic->setFont(itf);
    m_bold->setChecked(m_format.bold);
    m_italic->setChecked(m_format.italic);
    m_color = toolButton(bar, {}, {}, tr("Text colour"), false);
    m_color->setIcon(Icons::colorSwatch(m_format.color));
    m_color->setPopupMode(QToolButton::InstantPopup);
    auto* menu = new QMenu(m_color);
    const std::pair<QColor, const char*> colors[] = {
        {Qt::black, QT_TR_NOOP("Black")}, {QColor(0, 51, 153), QT_TR_NOOP("Dark blue")}, {QColor(0, 102, 204), QT_TR_NOOP("Blue")},
        {QColor(200, 0, 0), QT_TR_NOOP("Red")}, {QColor(0, 128, 0), QT_TR_NOOP("Green")}, {QColor(230, 110, 0), QT_TR_NOOP("Orange")},
        {QColor(110, 40, 150), QT_TR_NOOP("Purple")}, {QColor(100, 100, 100), QT_TR_NOOP("Grey")}, {Qt::white, QT_TR_NOOP("White")}};
    for (const auto& c : colors) {
        const QColor col = c.first;
        menu->addAction(Icons::colorSwatch(col), tr(c.second), this, [this, col] {
            m_format.color = col;
            applyFormat();
        });
    }
    menu->addSeparator();
    menu->addAction(tr("More colours..."), this, [this] {
        const QColor c = QColorDialog::getColor(m_format.color, m_edit, tr("Text colour"));
        if (c.isValid()) {
            m_format.color = c;
            applyFormat();
        }
        if (m_edit) m_edit->setFocus();
    });
    m_color->setMenu(menu);
    // alignment: the buttons as they look on the page, right first in a Hebrew window
    m_right = toolButton(bar, "align-right", {}, tr("Align right (Ctrl+R)"), true);
    m_center = toolButton(bar, "align-center", {}, tr("Centre (Ctrl+E)"), true);
    m_left = toolButton(bar, "align-left", {}, tr("Align left (Ctrl+L)"), true);
    m_spacing = new QComboBox(bar);
    m_spacing->setAccessibleName(tr("Line spacing"));
    m_spacing->setToolTip(tr("Line spacing"));
    const double base = m_format.size > 0 ? m_format.size : 12;
    m_spacing->addItem(tr("Spacing as it is"), m_format.lineSpacing);
    for (double k : {1.0, 1.15, 1.5, 2.0}) m_spacing->addItem(QLocale().toString(k), base * 1.2 * k);
    m_spacing->setVisible(para.lines.size() > 1);
    m_move = toolButton(bar, "arrows-move", {}, tr("Move: drag this button, or Alt+arrow keys"), false);
    m_move->setCursor(Qt::SizeAllCursor);
    m_move->installEventFilter(this);
    auto* del = toolButton(bar, "trash", {}, tr("Delete this text"), false);
    auto* ok = toolButton(bar, "check", {}, tr("Keep the change (Enter)"), false);
    auto* cancel = toolButton(bar, "x", {}, tr("Cancel (Esc)"), false);
    for (QWidget* w : std::initializer_list<QWidget*>{m_font, m_size, m_bold, m_italic, m_underline, m_color, m_right, m_center, m_left,
                                                       m_spacing, m_move, del, ok, cancel})
        lay->addWidget(w);
    bar->adjustSize();

    auto refocus = [this] {
        if (m_edit) m_edit->setFocus();
    };
    connect(m_font, &QFontComboBox::currentFontChanged, this, [this, refocus](const QFont& f) {
        m_format.family = f.family();
        applyFormat();
        refocus();
    });
    connect(m_size, &QComboBox::currentTextChanged, this, [this](const QString& s) {
        bool okNum = false;
        double v = QLocale().toDouble(s, &okNum);
        if (!okNum) v = s.toDouble(&okNum);
        if (okNum && v >= 4 && v <= 300) {
            m_format.size = v;
            applyFormat();
        }
    });
    connect(m_size, &QComboBox::activated, this, refocus);
    connect(m_bold, &QToolButton::toggled, this, [this, refocus](bool on) {
        m_format.bold = on;
        applyFormat();
        refocus();
    });
    connect(m_italic, &QToolButton::toggled, this, [this, refocus](bool on) {
        m_format.italic = on;
        applyFormat();
        refocus();
    });
    connect(m_underline, &QToolButton::toggled, this, [this, refocus](bool on) {
        m_format.underline = on;
        applyFormat();
        refocus();
    });
    connect(m_right, &QToolButton::clicked, this, [this] { setAlign(Qt::AlignRight); });
    connect(m_center, &QToolButton::clicked, this, [this] { setAlign(Qt::AlignHCenter); });
    connect(m_left, &QToolButton::clicked, this, [this] { setAlign(Qt::AlignLeft); });
    connect(m_spacing, &QComboBox::activated, this, [this, refocus](int i) {
        m_format.lineSpacing = m_spacing->itemData(i).toDouble();
        applyFormat();
        refocus();
    });
    connect(del, &QToolButton::clicked, this, [this] {
        if (m_edit) m_edit->clear();
        if (!m_done) {
            m_done = true;
            emit finished(true);
        }
    });
    connect(ok, &QToolButton::clicked, this, [this] {
        if (!m_done) {
            m_done = true;
            emit finished(true);
        }
    });
    connect(cancel, &QToolButton::clicked, this, [this] {
        if (!m_done) {
            m_done = true;
            emit finished(false);
        }
    });
    applyFormat();
    ed->show();
    bar->show();
    ed->setFocus();
    ed->selectAll();
}

ParagraphEditor::~ParagraphEditor() {
    delete m_edit.data();
    delete m_bar.data();
}

QPlainTextEdit* ParagraphEditor::editor() const { return m_edit; }

QString ParagraphEditor::text() const { return m_edit ? m_edit->toPlainText() : QString(); }

bool ParagraphEditor::formatChanged() const {
    const auto& a = m_format;
    const auto& b = m_original;
    return a.family != b.family || std::abs(a.size - b.size) > 0.05 || a.color != b.color || a.bold != b.bold || a.italic != b.italic ||
           a.underline != b.underline || a.align != b.align || std::abs(a.lineSpacing - b.lineSpacing) > 0.05 || !a.offset.isNull();
}

void ParagraphEditor::setAlign(Qt::Alignment a) {
    m_format.align = a;
    applyFormat();
    if (m_edit) m_edit->setFocus();
}

void ParagraphEditor::changeSize(int steps) {
    double v = m_format.size;
    if (steps > 0) {
        for (double s : kSizes)
            if (s > v + 0.01) {
                v = s;
                break;
            }
    } else {
        for (int i = int(std::size(kSizes)) - 1; i >= 0; --i)
            if (kSizes[i] < v - 0.01) {
                v = kSizes[i];
                break;
            }
    }
    m_size->setCurrentText(QLocale().toString(v));  // applies it
}

void ParagraphEditor::moveBy(QPointF d) {
    m_format.offset += d;
    place();
}

void ParagraphEditor::applyFormat() {
    if (!m_edit) return;
    QFont f(m_format.family);
    f.setBold(m_format.bold);
    f.setItalic(m_format.italic);
    f.setUnderline(m_format.underline);
    f.setPixelSize(std::max(4, int(std::lround(m_format.size * m_pxPerPt()))));
    m_edit->setFont(f);
    QTextOption opt = m_edit->document()->defaultTextOption();
    opt.setTextDirection(m_para.rtl ? Qt::RightToLeft : Qt::LeftToRight);
    opt.setAlignment(m_format.align | Qt::AlignAbsolute);
    m_edit->document()->setDefaultTextOption(opt);
    QPalette pal = m_edit->palette();
    pal.setColor(QPalette::Base, Qt::white);
    pal.setColor(QPalette::Text, m_format.color);
    m_edit->setPalette(pal);
    // a light grey behind white text, so it can be seen while typing
    const bool pale = m_format.color.lightness() > 220;
    m_edit->setStyleSheet(QStringLiteral("QPlainTextEdit { border: 1px solid palette(highlight); background: %1; color: %2; }")
                              .arg(pale ? QStringLiteral("#808080") : QStringLiteral("white"), m_format.color.name()));
    m_color->setIcon(Icons::colorSwatch(m_format.color));
    const auto h = m_format.align & Qt::AlignHorizontal_Mask;
    m_right->setChecked(h == Qt::AlignRight);
    m_center->setChecked(h == Qt::AlignHCenter);
    m_left->setChecked(h == Qt::AlignLeft);
    place();
}

void ParagraphEditor::place() {
    if (!m_edit) return;
    // the text keeps its size on the page when zooming
    const int px = std::max(4, int(std::lround(m_format.size * m_pxPerPt())));
    if (m_edit->font().pixelSize() != px) {
        QFont f = m_edit->font();
        f.setPixelSize(px);
        m_edit->setFont(f);
    }
    const QRectF r = m_toViewport(m_para.viewRect.translated(m_format.offset));
    const QFontMetrics fm(m_edit->font());
    const int pad = 8;
    int w = int(r.width()) + pad;
    if (m_para.lines.size() == 1) {  // one line grows with its text
        int textW = 0;
        for (const QString& l : m_edit->toPlainText().split('\n')) textW = std::max(textW, fm.horizontalAdvance(l));
        w = std::max(w, textW + fm.averageCharWidth() * 3 + pad);
    }
    int lines = 0;
    for (QTextBlock b = m_edit->document()->begin(); b.isValid(); b = b.next()) lines += std::max(1, b.layout() ? b.layout()->lineCount() : 1);
    const int h = std::max(int(r.height()) + 6, lines * fm.lineSpacing() + 8);
    QRect g(0, 0, w, h);
    const int top = m_para.lines.size() == 1 ? int(r.center().y() - h / 2.0) : int(r.top()) - 3;
    if (m_para.rtl) g.moveTopRight(QPoint(int(r.right()) + pad / 2, top));
    else g.moveTopLeft(QPoint(int(r.left()) - pad / 2, top));
    if (m_edit->geometry() != g) m_edit->setGeometry(g);
    if (m_bar) {
        // above the text, or under it near the top of the window; kept inside the window
        QWidget* vp = m_edit->parentWidget();
        QPoint at(m_para.rtl ? g.right() - m_bar->width() : g.left(), g.top() - m_bar->height() - 4);
        if (at.y() < 2) at.setY(g.bottom() + 4);
        at.setX(std::clamp(at.x(), 2, std::max(2, vp->width() - m_bar->width() - 2)));
        m_bar->move(at);
        m_bar->raise();
    }
}

void ParagraphEditor::checkFocus() {
    if (m_done || !m_edit) return;
    // still in the editor, its bar, or a list opened from the bar: go on
    QWidget* f = QApplication::focusWidget();
    for (QWidget* w = f; w; w = w->parentWidget())
        if (w == m_edit || w == m_bar) return;
    if (QApplication::activePopupWidget() || QApplication::activeModalWidget()) return;
    m_done = true;
    emit finished(true);  // a click elsewhere keeps the change, as in a word processor
}

bool ParagraphEditor::eventFilter(QObject* o, QEvent* e) {
    if (o == m_move) {  // drag the move button to move the paragraph
        if (e->type() == QEvent::MouseButtonPress) {
            m_dragFrom = static_cast<QMouseEvent*>(e)->globalPosition().toPoint();
            return true;
        }
        if (e->type() == QEvent::MouseMove && (static_cast<QMouseEvent*>(e)->buttons() & Qt::LeftButton)) {
            const QPoint now = static_cast<QMouseEvent*>(e)->globalPosition().toPoint();
            moveBy(QPointF(now - m_dragFrom) / m_pxPerPt());
            m_dragFrom = now;
            return true;
        }
        if (e->type() == QEvent::MouseButtonRelease) {
            if (m_edit) m_edit->setFocus();
            return true;
        }
    }
    return QObject::eventFilter(o, e);
}

}  // namespace yeria
