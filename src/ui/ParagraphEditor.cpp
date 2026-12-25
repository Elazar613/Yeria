#include "ui/ParagraphEditor.h"

#include "app/Icons.h"
#include "app/SpellCheck.h"

#include <QAbstractTextDocumentLayout>
#include <QActionGroup>
#include <QApplication>
#include <QColorDialog>
#include <QComboBox>
#include <QFontComboBox>
#include "ui/FontChoice.h"
#include <QFrame>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLineEdit>
#include <QLocale>
#include <QMap>
#include <QMenu>
#include <QMouseEvent>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextEdit>
#include <QTimer>
#include <QToolButton>

#include <cmath>

namespace yeria {

namespace {
const double kSizes[] = {6, 7, 8, 9, 10, 10.5, 11, 12, 14, 16, 18, 20, 24, 28, 32, 36, 48, 60, 72};
// the size of the words in points (the editor shows them in pixels, at the zoom)
const int kPt = QTextFormat::UserProperty + 7;

// Enter keeps the text, Shift+Enter starts a new line, Esc cancels; the formatting keys of a
// word processor work here too
class WordsEdit : public QTextEdit {
public:
    using QTextEdit::QTextEdit;
    std::function<void()> onCommit, onCancel, onFocusOut, onNewLine;
    std::function<bool(QKeyEvent*, bool)> onShortcut;  // (key, only asking): true = this editor's key

protected:
    // the editor's keys come before the window's shortcuts (Ctrl+B is "bold" here, not "bookmark")
    bool event(QEvent* e) override {
        if (e->type() == QEvent::ShortcutOverride && onShortcut && onShortcut(static_cast<QKeyEvent*>(e), true)) {
            e->accept();
            return true;
        }
        return QTextEdit::event(e);
    }
    void keyPressEvent(QKeyEvent* e) override {
        if (onShortcut && onShortcut(e, false)) return;
        if (e->key() == Qt::Key_Escape && onCancel) return onCancel();
        if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) {
            if (!(e->modifiers() & Qt::ShiftModifier)) {
                if (onCommit) return onCommit();
            } else if (onNewLine) {
                return onNewLine();
            }
        }
        QTextEdit::keyPressEvent(e);
    }
    void focusOutEvent(QFocusEvent* e) override {
        QTextEdit::focusOutEvent(e);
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

// the same words look the same (the runs may be cut in other places)
bool sameRuns(const QVector<textedit::TextRun>& a, const QVector<textedit::TextRun>& b) {
    auto key = [](const QVector<textedit::TextRun>& runs) {
        QMap<int, QString> perChar;
        for (const auto& r : runs)
            for (int i = r.start; i < r.start + r.length; ++i)
                perChar[i] = QStringLiteral("%1|%2|%3|%4%5%6").arg(r.family).arg(r.size, 0, 'f', 1).arg(r.color.name()).arg(r.bold).arg(r.italic).arg(r.underline);
        return perChar;
    };
    return key(a) == key(b);
}

// every piece of text with the same look
struct Piece {
    int start, length;
    QTextCharFormat format;
};
QVector<Piece> pieces(QTextDocument* d) {
    QVector<Piece> out;
    for (QTextBlock b = d->begin(); b.isValid(); b = b.next())
        for (auto it = b.begin(); !it.atEnd(); ++it) {
            const QTextFragment fr = it.fragment();
            if (fr.isValid()) out.push_back({fr.position(), fr.length(), fr.charFormat()});
        }
    return out;
}
}  // namespace

ParagraphEditor::ParagraphEditor(QWidget* viewport, const textedit::Paragraph& para, std::function<QRectF(const QRectF&)> toViewport,
                                 std::function<double()> pxPerPt, QObject* parent)
    : QObject(parent), m_para(para), m_toViewport(std::move(toViewport)), m_pxPerPt(std::move(pxPerPt)) {
    m_format = m_original = textedit::formatOf(para);

    auto* ed = new WordsEdit(viewport);
    m_edit = ed;
    ed->setAccessibleName(tr("Text on the page"));
    ed->setAcceptRichText(false);
    ed->setLayoutDirection(para.rtl ? Qt::RightToLeft : Qt::LeftToRight);
    ed->document()->setDocumentMargin(1);
    ed->setLineWrapMode(para.lines.size() > 1 ? QTextEdit::WidgetWidth : QTextEdit::NoWrap);
    ed->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    ed->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    ed->setFrameShape(QFrame::NoFrame);
    ed->setPlainText(para.text);
    {
        // the paragraph's look, on every letter (the words that will look different start from it)
        QTextCharFormat base;
        base.setFontFamilies(QStringList{m_format.family});
        base.setFontWeight(m_format.bold ? QFont::Bold : QFont::Normal);
        base.setFontItalic(m_format.italic);
        base.setFontUnderline(m_format.underline);
        base.setForeground(m_format.color);
        base.setProperty(kPt, m_format.size);
        base.setProperty(QTextFormat::FontPixelSize, std::max(4, int(std::lround(m_format.size * m_pxPerPt()))));
        QTextCursor all(ed->document());
        all.select(QTextCursor::Document);
        all.setCharFormat(base);
        ed->setCurrentCharFormat(base);
        // lines that look different (an underlined line, a smaller line of a heading ...)
        for (const textedit::TextRun& r : m_original.runs) {
            QTextCursor rc(ed->document());
            rc.setPosition(std::clamp(r.start, 0, all.document()->characterCount() - 1));
            rc.setPosition(std::clamp(r.start + r.length, 0, all.document()->characterCount() - 1), QTextCursor::KeepAnchor);
            QTextCharFormat cf;
            if (!r.family.isEmpty()) cf.setFontFamilies(QStringList{r.family});
            if (r.size > 0) {
                cf.setProperty(kPt, r.size);
                cf.setProperty(QTextFormat::FontPixelSize, std::max(4, int(std::lround(r.size * m_pxPerPt()))));
            }
            if (r.color.isValid()) cf.setForeground(r.color);
            cf.setFontWeight(r.bold ? QFont::Bold : QFont::Normal);
            cf.setFontItalic(r.italic);
            cf.setFontUnderline(r.underline);
            rc.mergeCharFormat(cf);
        }
        QFont df(m_format.family);
        df.setPixelSize(std::max(4, int(std::lround(m_format.size * m_pxPerPt()))));
        ed->document()->setDefaultFont(df);
        ed->document()->clearUndoRedoStacks();
    }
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
    ed->onNewLine = [this] { newLine(); };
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
            case 'B': if (!shift) act = [this] { m_bold->click(); }; break;
            case 'I': if (!shift) act = [this] { m_italic->click(); }; break;
            case 'U': if (!shift) act = [this] { m_underline->click(); }; break;
            case 'R': if (!shift) act = [this] { setAlign(Qt::AlignRight); }; break;
            case 'E': if (!shift) act = [this] { setAlign(Qt::AlignHCenter); }; break;
            case 'L': if (!shift) act = [this] { setAlign(Qt::AlignLeft); }; break;
            case 'J': if (!shift) act = [this] { setAlign(Qt::AlignJustify); }; break;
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
    connect(ed, &QTextEdit::textChanged, this, &ParagraphEditor::place);
    connect(ed, &QTextEdit::currentCharFormatChanged, this, &ParagraphEditor::showCharFormat);
    connect(ed, &QTextEdit::cursorPositionChanged, this, &ParagraphEditor::showCharFormat);

    // ---- the formatting bar
    auto* bar = new QFrame(viewport);
    m_bar = bar;
    bar->setObjectName(QStringLiteral("yeriaParaBar"));
    bar->setStyleSheet(QStringLiteral("QFrame#yeriaParaBar { background: palette(window); border: 1px solid palette(mid); border-radius: 6px; }"));
    bar->setAccessibleName(tr("Text formatting"));
    bar->setToolTip(tr("Select words to change only them; with nothing selected the whole paragraph changes."));
    auto* lay = new QHBoxLayout(bar);
    lay->setContentsMargins(4, 3, 4, 3);
    lay->setSpacing(3);
    m_font = new QFontComboBox(bar);
    onlyEmbeddable(m_font);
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
        menu->addAction(Icons::colorSwatch(col), tr(c.second), this, [this, col] { setColor(col); });
    }
    menu->addSeparator();
    menu->addAction(tr("More colours..."), this, [this] {
        const QColor c = QColorDialog::getColor(m_format.color, m_edit, tr("Text colour"));
        if (c.isValid()) setColor(c);
        if (m_edit) m_edit->setFocus();
    });
    m_color->setMenu(menu);
    // alignment: the buttons as they look on the page, right first in a Hebrew window
    m_right = toolButton(bar, "align-right", {}, tr("Align right (Ctrl+R)"), true);
    m_center = toolButton(bar, "align-center", {}, tr("Centre (Ctrl+E)"), true);
    m_left = toolButton(bar, "align-left", {}, tr("Align left (Ctrl+L)"), true);
    m_justify = toolButton(bar, "align-justified", {}, tr("Justify: even on both sides (Ctrl+J)"), true);
    m_spacing = new QComboBox(bar);
    m_spacing->setAccessibleName(tr("Line spacing"));
    m_spacing->setToolTip(tr("Line spacing"));
    const double base = m_format.size > 0 ? m_format.size : 12;
    m_spacing->addItem(tr("Spacing as it is"), m_format.lineSpacing);
    for (double k : {1.0, 1.15, 1.5, 2.0}) m_spacing->addItem(QLocale().toString(k), base * 1.2 * k);
    m_spacing->setVisible(para.lines.size() > 1);

    // ---- more: letter spacing and width, the paragraph's width, lists
    m_more = toolButton(bar, "dots", {}, tr("More: letter spacing, letter width, paragraph width, lists"), false);
    m_more->setPopupMode(QToolButton::InstantPopup);
    auto* more = new QMenu(m_more);
    QMenu* letters = more->addMenu(tr("Letter spacing"));
    auto* lg = new QActionGroup(letters);
    const std::pair<double, const char*> spacings[] = {
        {-0.05, QT_TR_NOOP("Tighter")}, {0, QT_TR_NOOP("Normal")}, {0.1, QT_TR_NOOP("Wider")}, {0.25, QT_TR_NOOP("Much wider")}};
    for (const auto& sp : spacings) {
        QAction* a = letters->addAction(tr(sp.second));
        a->setCheckable(true);
        a->setChecked(std::abs(sp.first) < 0.001);
        lg->addAction(a);
        const double k = sp.first;
        connect(a, &QAction::triggered, this, [this, k] {
            m_format.letterSpacing = k * m_format.size;
            m_scale = 0;
            applyParagraph();
        });
    }
    QMenu* widths = more->addMenu(tr("Letter width"));
    auto* wg = new QActionGroup(widths);
    for (int pct : {80, 90, 100, 110, 120}) {
        QAction* a = widths->addAction(QStringLiteral("%1%").arg(pct));
        a->setCheckable(true);
        a->setChecked(pct == 100);
        wg->addAction(a);
        connect(a, &QAction::triggered, this, [this, pct] {
            m_format.stretch = pct;
            m_scale = 0;
            applyParagraph();
        });
    }
    more->addSeparator();
    more->addAction(Icons::get("arrows-horizontal"), tr("Make the paragraph wider"), this, [this] { changeWidth(m_para.viewRect.width() * 0.1); });
    more->addAction(tr("Make the paragraph narrower"), this, [this] { changeWidth(-m_para.viewRect.width() * 0.1); });
    more->addSeparator();
    auto toggleList = [this](bool numbered) {
        if (!m_edit) return;
        QTextDocument* d = m_edit->document();
        bool allItems = true;
        for (QTextBlock b = d->begin(); b.isValid(); b = b.next())
            if (!b.text().trimmed().isEmpty() && textedit::listMarker(b.text()).isEmpty()) allItems = false;
        QTextCursor c(d);
        c.beginEditBlock();
        int n = 0;
        for (QTextBlock b = d->begin(); b.isValid(); b = b.next()) {
            if (b.text().trimmed().isEmpty()) continue;
            c.setPosition(b.position());
            const QString marker = textedit::listMarker(b.text());
            if (!marker.isEmpty()) {
                c.setPosition(b.position() + int(marker.size()), QTextCursor::KeepAnchor);
                c.removeSelectedText();
            }
            if (!allItems) c.insertText(numbered ? QStringLiteral("%1. ").arg(++n) : QStringLiteral("• "));
        }
        c.endEditBlock();
        if (m_edit->lineWrapMode() == QTextEdit::NoWrap && d->blockCount() > 1) m_edit->setLineWrapMode(QTextEdit::WidgetWidth);
        m_edit->setFocus();
    };
    more->addAction(Icons::get("list"), tr("Bulleted list (or back to plain lines)"), this, [toggleList] { toggleList(false); });
    more->addAction(Icons::get("list-numbers"), tr("Numbered list (or back to plain lines)"), this, [toggleList] { toggleList(true); });
    m_more->setMenu(more);

    auto* painter = toolButton(bar, "brush", {}, tr("Format painter: then click other text to give it this look"), false);
    connect(painter, &QToolButton::clicked, this, [this] {
        if (!m_done) {
            m_done = true;
            emit painterRequested();
        }
    });
    auto* box = toolButton(bar, "rotate", {}, tr("As a box: drag, stretch, enlarge or turn the whole text"), false);
    connect(box, &QToolButton::clicked, this, [this] {
        if (!m_done) {
            m_done = true;
            emit boxRequested();
        }
    });
    m_move = toolButton(bar, "arrows-move", {}, tr("Move: drag this button, or Alt+arrow keys"), false);
    m_move->setCursor(Qt::SizeAllCursor);
    m_move->installEventFilter(this);
    auto* del = toolButton(bar, "trash", {}, tr("Delete this text"), false);
    auto* ok = toolButton(bar, "check", {}, tr("Keep the change (Enter)"), false);
    auto* cancel = toolButton(bar, "x", {}, tr("Cancel (Esc)"), false);
    for (QWidget* w : std::initializer_list<QWidget*>{m_font, m_size, m_bold, m_italic, m_underline, m_color, m_right, m_center, m_left,
                                                       m_justify, m_spacing, m_more, painter, box, m_move, del, ok, cancel})
        lay->addWidget(w);
    showOwnFont();
    bar->adjustSize();

    // the side of the paragraph that is not its reading start: dragged, the lines get wider or narrower
    auto* grip = new QFrame(viewport);
    m_widthGrip = grip;
    grip->setObjectName(QStringLiteral("yeriaWidthGrip"));
    grip->setStyleSheet(QStringLiteral("QFrame#yeriaWidthGrip { background: palette(highlight); border-radius: 2px; }"));
    grip->setCursor(Qt::SizeHorCursor);
    grip->setToolTip(tr("Drag to make the paragraph wider or narrower"));
    grip->installEventFilter(this);

    auto refocus = [this] {
        if (m_edit) m_edit->setFocus();
    };
    connect(m_font, &QFontComboBox::currentFontChanged, this, [this, refocus](const QFont& f) {
        if (m_syncing) return;
        const QString fam = f.family();
        applyChars([fam](QTextCharFormat& cf) { cf.setFontFamilies(QStringList{fam}); }, [this, fam] { m_format.family = fam; });
        refocus();
    });
    connect(m_size, &QComboBox::currentTextChanged, this, [this](const QString& s) {
        if (m_syncing) return;
        bool okNum = false;
        double v = QLocale().toDouble(s, &okNum);
        if (!okNum) v = s.toDouble(&okNum);
        if (okNum && v >= 4 && v <= 300) setSize(v);
    });
    connect(m_size, &QComboBox::activated, this, refocus);
    connect(m_bold, &QToolButton::toggled, this, [this, refocus](bool on) {
        if (m_syncing) return;
        applyChars([on](QTextCharFormat& cf) { cf.setFontWeight(on ? QFont::Bold : QFont::Normal); }, [this, on] { m_format.bold = on; });
        refocus();
    });
    connect(m_italic, &QToolButton::toggled, this, [this, refocus](bool on) {
        if (m_syncing) return;
        applyChars([on](QTextCharFormat& cf) { cf.setFontItalic(on); }, [this, on] { m_format.italic = on; });
        refocus();
    });
    connect(m_underline, &QToolButton::toggled, this, [this, refocus](bool on) {
        if (m_syncing) return;
        applyChars([on](QTextCharFormat& cf) { cf.setFontUnderline(on); }, [this, on] { m_format.underline = on; });
        refocus();
    });
    connect(m_right, &QToolButton::clicked, this, [this] { setAlign(Qt::AlignRight); });
    connect(m_center, &QToolButton::clicked, this, [this] { setAlign(Qt::AlignHCenter); });
    connect(m_left, &QToolButton::clicked, this, [this] { setAlign(Qt::AlignLeft); });
    connect(m_justify, &QToolButton::clicked, this, [this] { setAlign(Qt::AlignJustify); });
    connect(m_spacing, &QComboBox::activated, this, [this, refocus](int i) {
        m_format.lineSpacing = m_spacing->itemData(i).toDouble();
        applyParagraph();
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
    applyParagraph();
    ed->show();
    bar->show();
    grip->show();
    ed->setFocus();
    ed->selectAll();
}

ParagraphEditor::~ParagraphEditor() {
    delete m_edit.data();
    delete m_bar.data();
    delete m_widthGrip.data();
}

QTextEdit* ParagraphEditor::editor() const { return m_edit; }

QString ParagraphEditor::text() const { return m_edit ? m_edit->toPlainText() : QString(); }

textedit::ParagraphFormat ParagraphEditor::format() const {
    textedit::ParagraphFormat f = m_format;
    f.runs.clear();
    if (!m_edit) return f;
    for (const Piece& p : pieces(m_edit->document())) {
        const QTextCharFormat& cf = p.format;
        textedit::TextRun r;
        r.start = p.start;
        r.length = p.length;
        bool differs = false;
        const QString fam = cf.fontFamilies().toStringList().value(0);
        if (!fam.isEmpty() && fam != m_format.family) {
            r.family = fam;
            differs = true;
        }
        const double pt = cf.property(kPt).toDouble();
        if (pt > 0 && std::abs(pt - m_format.size) > 0.05) {
            r.size = pt;
            differs = true;
        }
        const QColor col = cf.foreground().style() != Qt::NoBrush ? cf.foreground().color() : m_format.color;
        if (col != m_format.color) {
            r.color = col;
            differs = true;
        }
        r.bold = cf.fontWeight() >= QFont::DemiBold;
        r.italic = cf.fontItalic();
        r.underline = cf.fontUnderline();
        differs = differs || r.bold != m_format.bold || r.italic != m_format.italic || r.underline != m_format.underline;
        if (differs) f.runs.push_back(r);
    }
    return f;
}

bool ParagraphEditor::formatChanged() const {
    const auto& a = m_format;
    const auto& b = m_original;
    return a.family != b.family || std::abs(a.size - b.size) > 0.05 || a.color != b.color || a.bold != b.bold || a.italic != b.italic ||
           a.underline != b.underline || a.align != b.align || std::abs(a.lineSpacing - b.lineSpacing) > 0.05 || !a.offset.isNull() ||
           std::abs(a.letterSpacing - b.letterSpacing) > 0.001 || a.stretch != b.stretch || std::abs(a.width - b.width) > 0.5 ||
           !sameRuns(format().runs, b.runs);
}

void ParagraphEditor::applyChars(const std::function<void(QTextCharFormat&)>& set, const std::function<void()>& whole) {
    if (!m_edit) return;
    QTextCursor c = m_edit->textCursor();
    const int len = m_edit->document()->characterCount() - 1;
    const bool part = c.hasSelection() && c.selectionEnd() - c.selectionStart() < len;
    QTextCharFormat f;
    set(f);
    if (part) {
        c.mergeCharFormat(f);
    } else {
        whole();
        QTextCursor all(m_edit->document());
        all.select(QTextCursor::Document);
        all.mergeCharFormat(f);
        m_edit->mergeCurrentCharFormat(f);
        applyParagraph();
    }
    place();
}

void ParagraphEditor::setSize(double pt) {
    const int px = std::max(4, int(std::lround(pt * m_pxPerPt())));
    applyChars(
        [pt, px](QTextCharFormat& cf) {
            cf.setProperty(kPt, pt);
            cf.setProperty(QTextFormat::FontPixelSize, px);
        },
        [this, pt] { m_format.size = pt; });
}

void ParagraphEditor::setColor(const QColor& col) {
    applyChars([col](QTextCharFormat& cf) { cf.setForeground(col); }, [this, col] { m_format.color = col; });
    if (m_edit) m_edit->setFocus();
}

void ParagraphEditor::setAlign(Qt::Alignment a) {
    m_format.align = a;
    applyParagraph();
    if (m_edit) m_edit->setFocus();
}

void ParagraphEditor::changeSize(int steps) {
    double v = m_format.size;
    if (m_edit && m_edit->textCursor().hasSelection()) {
        const double at = m_edit->currentCharFormat().property(kPt).toDouble();
        if (at > 0) v = at;
    }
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

void ParagraphEditor::changeWidth(double byPt) {
    const double now = m_format.width > 0 ? m_format.width : m_para.viewRect.width();
    m_format.width = std::clamp(now + byPt, std::max(20.0, m_format.size * 3), 3000.0);
    if (m_edit) {
        m_edit->setLineWrapMode(QTextEdit::WidgetWidth);
        m_edit->setFocus();
    }
    place();
}

void ParagraphEditor::moveBy(QPointF d) {
    m_format.offset += d;
    place();
}

void ParagraphEditor::newLine() {
    if (!m_edit) return;
    QTextCursor c = m_edit->textCursor();
    const QString line = c.block().text();
    const QString marker = textedit::listMarker(line);
    c.beginEditBlock();
    if (!marker.isEmpty() && line.trimmed() == marker.trimmed()) {
        // an empty item ends the list, as in a word processor
        c.movePosition(QTextCursor::StartOfBlock);
        c.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
        c.removeSelectedText();
    } else {
        c.insertBlock();
        if (!marker.isEmpty()) {
            c.insertText(textedit::nextListMarker(marker));
            // the numbers after it go on counting
            QString prev = textedit::nextListMarker(marker);
            for (QTextBlock b = c.block().next(); b.isValid(); b = b.next()) {
                const QString m = textedit::listMarker(b.text());
                if (m.isEmpty() || !m.trimmed().front().isDigit()) break;
                const QString want = textedit::nextListMarker(prev);
                QTextCursor r(b);
                r.setPosition(b.position() + int(m.size()), QTextCursor::KeepAnchor);
                r.insertText(want);
                prev = want;
            }
        }
    }
    c.endEditBlock();
    m_edit->setTextCursor(c);
    if (m_edit->lineWrapMode() == QTextEdit::NoWrap) m_edit->setLineWrapMode(QTextEdit::WidgetWidth);
}

void ParagraphEditor::applyParagraph() {
    if (!m_edit) return;
    QTextOption opt = m_edit->document()->defaultTextOption();
    opt.setTextDirection(m_para.rtl ? Qt::RightToLeft : Qt::LeftToRight);
    const Qt::Alignment h = m_format.align & Qt::AlignHorizontal_Mask & ~Qt::AlignAbsolute;
    opt.setAlignment(h == Qt::AlignJustify ? Qt::Alignment(Qt::AlignJustify) : (h | Qt::AlignAbsolute));
    m_edit->document()->setDefaultTextOption(opt);
    // a light grey behind white text, so it can be seen while typing
    const bool pale = m_format.color.lightness() > 220;
    m_edit->setStyleSheet(QStringLiteral("QTextEdit { border: 1px solid palette(highlight); background: %1; color: %2; selection-background-color: %3; selection-color: %4; }")
                              // (the cursor takes this colour: in a dark theme it was white on white)
                              .arg(pale ? QStringLiteral("#808080") : QStringLiteral("white"), pale ? QStringLiteral("white") : QStringLiteral("black"), pale ? QStringLiteral("#305a8a") : QStringLiteral("#b5d3f7"),
                                   pale ? QStringLiteral("white") : QStringLiteral("black")));
    m_edit->setCursorWidth(2);  // (easier to find)
    m_color->setIcon(Icons::colorSwatch(m_format.color));
    m_right->setChecked(h == Qt::AlignRight);
    m_center->setChecked(h == Qt::AlignHCenter);
    m_left->setChecked(h == Qt::AlignLeft);
    m_justify->setChecked(h == Qt::AlignJustify);
    m_scale = 0;  // letter spacing and width are set with the sizes
    place();
}

void ParagraphEditor::rescale() {
    if (!m_edit) return;
    const double px = m_pxPerPt();
    if (std::abs(px - m_scale) < 1e-6) return;
    m_scale = px;
    // every piece of text at its size in points, at this zoom
    const QSignalBlocker block(m_edit);
    QTextCursor c(m_edit->document());
    c.joinPreviousEditBlock();
    for (const Piece& p : pieces(m_edit->document())) {
        const double pt = p.format.property(kPt).toDouble() > 0 ? p.format.property(kPt).toDouble() : m_format.size;
        QTextCharFormat f;
        f.setProperty(QTextFormat::FontPixelSize, std::max(4, int(std::lround(pt * px))));
        f.setFontLetterSpacingType(QFont::AbsoluteSpacing);
        f.setFontLetterSpacing(m_format.letterSpacing * px);
        f.setFontStretch(m_format.stretch);
        c.setPosition(p.start);
        c.setPosition(p.start + p.length, QTextCursor::KeepAnchor);
        c.mergeCharFormat(f);
    }
    c.endEditBlock();
    QTextCharFormat cur;
    cur.setFontLetterSpacingType(QFont::AbsoluteSpacing);
    cur.setFontLetterSpacing(m_format.letterSpacing * px);
    cur.setFontStretch(m_format.stretch);
    const double curPt = m_edit->currentCharFormat().property(kPt).toDouble();
    cur.setProperty(QTextFormat::FontPixelSize, std::max(4, int(std::lround((curPt > 0 ? curPt : m_format.size) * px))));
    m_edit->mergeCurrentCharFormat(cur);
    QFont df = m_edit->document()->defaultFont();
    df.setPixelSize(std::max(4, int(std::lround(m_format.size * px))));
    m_edit->document()->setDefaultFont(df);
}

void ParagraphEditor::showCharFormat() {
    if (!m_edit || m_syncing) return;
    m_syncing = true;
    const QTextCharFormat cf = m_edit->currentCharFormat();
    m_bold->setChecked(cf.fontWeight() >= QFont::DemiBold);
    m_italic->setChecked(cf.fontItalic());
    m_underline->setChecked(cf.fontUnderline());
    const double pt = cf.property(kPt).toDouble();
    if (pt > 0) m_size->setCurrentText(QLocale().toString(std::round(pt * 10) / 10));
    const QString fam = cf.fontFamilies().toStringList().value(0);
    if (!fam.isEmpty() && m_font->currentFont().family() != fam) m_font->setCurrentFont(QFont(fam));
    showOwnFont();
    if (cf.foreground().style() != Qt::NoBrush) m_color->setIcon(Icons::colorSwatch(cf.foreground().color()));
    m_syncing = false;
}

void ParagraphEditor::showOwnFont() {
    const QString own = m_para.valid() ? m_para.lines.first().fontFamily : QString();
    const bool here = !textedit::installedFamily(own).isEmpty();
    if (own.isEmpty() || here || m_font->currentFont().family() != m_original.family) {
        m_font->setToolTip(tr("Font"));
        return;
    }
    // (only the words in the box: the font itself stays the one that stands in)
    const QSignalBlocker quiet(m_font);
    m_font->lineEdit()->setText(own);
    m_font->lineEdit()->setCursorPosition(0);
    m_font->setToolTip(tr("The document is written in the font \"%1\", which is not on this computer. Words that you do not change keep it; new letters that "
                          "the document does not have are written in \"%2\". Install the font to write with it.").arg(own, m_original.family));
}

void ParagraphEditor::place() {
    if (!m_edit) return;
    rescale();  // the text keeps its size on the page when zooming
    const double px = m_pxPerPt();
    const QRectF r = m_toViewport(m_para.viewRect.translated(m_format.offset));
    const QFontMetrics fm(m_edit->document()->defaultFont());
    const int pad = 8;
    const bool ownWidth = m_format.width > 0 && std::abs(m_format.width - m_para.viewRect.width()) > 0.5;
    int w = int(ownWidth ? m_format.width * px : r.width()) + pad;
    if (m_edit->lineWrapMode() == QTextEdit::NoWrap) {  // one line grows with its text
        w = std::max(w, int(std::ceil(m_edit->document()->idealWidth())) + fm.averageCharWidth() * 3 + pad);
    }
    QRect g(0, 0, w, 10);
    if (m_edit->geometry().width() != w) m_edit->setGeometry(QRect(m_edit->geometry().topLeft(), QSize(w, std::max(10, m_edit->height()))));
    m_edit->document()->setTextWidth(m_edit->lineWrapMode() == QTextEdit::NoWrap ? -1 : m_edit->viewport()->width());
    const int h = std::max(int(r.height()) + 6, int(std::ceil(m_edit->document()->size().height())) + 4);
    g.setHeight(h);
    const int top = m_para.lines.size() == 1 && !ownWidth ? int(r.center().y() - h / 2.0) : int(r.top()) - 3;
    if (m_para.rtl) g.moveTopRight(QPoint(int(r.right()) + pad / 2, top));
    else g.moveTopLeft(QPoint(int(r.left()) - pad / 2, top));
    if (m_edit->geometry() != g) m_edit->setGeometry(g);
    if (m_widthGrip) {
        const int gx = m_para.rtl ? g.left() - 7 : g.right() + 2;
        m_widthGrip->setGeometry(gx, g.top() + 2, 5, std::max(12, g.height() - 4));
        m_widthGrip->raise();
    }
    if (m_bar) {
        // at the top of the window, so the words around the text (a table's titles above it) stay in
        // sight; under the text when the text itself is at the top; kept inside the window
        QWidget* vp = m_edit->parentWidget();
        QPoint at(m_para.rtl ? g.right() - m_bar->width() : g.left(), 2);
        if (g.top() < m_bar->height() + 10) at.setY(g.bottom() + 4);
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
    if (o == m_move || o == m_widthGrip) {  // drag the move button to move the paragraph, the grip to widen it
        if (e->type() == QEvent::MouseButtonPress) {
            m_dragFrom = static_cast<QMouseEvent*>(e)->globalPosition().toPoint();
            return true;
        }
        if (e->type() == QEvent::MouseMove && (static_cast<QMouseEvent*>(e)->buttons() & Qt::LeftButton)) {
            const QPoint now = static_cast<QMouseEvent*>(e)->globalPosition().toPoint();
            const QPointF d = QPointF(now - m_dragFrom) / m_pxPerPt();
            if (o == m_move) moveBy(d);
            else changeWidth(m_para.rtl ? -d.x() : d.x());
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
