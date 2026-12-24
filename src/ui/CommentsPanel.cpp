#include "ui/CommentsPanel.h"

#include "app/Icons.h"
#include "app/Settings.h"

#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QComboBox>
#include <QFontComboBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QLocale>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QRegularExpression>
#include <QScrollBar>
#include <QStyledItemDelegate>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextFragment>
#include <QToolButton>
#include <QVBoxLayout>

#include <fpdf_annot.h>

#include <algorithm>
#include <cmath>

namespace yeria {

namespace {

constexpr int kKey = Qt::UserRole;            // page, annotation
constexpr int kHead = Qt::UserRole + 1;       // the bold first line
constexpr int kBody = Qt::UserRole + 2;       // what is under it
constexpr int kIcon = Qt::UserRole + 3;
constexpr int kDone = Qt::UserRole + 4;       // 0, 1; not there: no tick box (a reply, a heading)

QString kindName(const proof::Comment& c) {
    switch (c.kind) {
    case proof::Kind::Replace: return CommentsPanel::tr("Replace");
    case proof::Kind::Insert: return CommentsPanel::tr("Insert");
    case proof::Kind::Strike: return CommentsPanel::tr("Delete");
    case proof::Kind::Underline: return CommentsPanel::tr("Underline");
    case proof::Kind::Highlight: return CommentsPanel::tr("Highlight");
    case proof::Kind::CommentOn: return CommentsPanel::tr("Comment");
    case proof::Kind::Note: return CommentsPanel::tr("Note");
    default: return annotSubtypeName(c.subtype);
    }
}

QString kindIcon(const proof::Comment& c) {
    switch (c.kind) {
    case proof::Kind::Replace: return QStringLiteral("proof-replace");
    case proof::Kind::Insert: return QStringLiteral("proof-insert");
    case proof::Kind::Strike: return QStringLiteral("strikethrough");
    case proof::Kind::Underline: return QStringLiteral("underline");
    case proof::Kind::Highlight: return QStringLiteral("highlight");
    case proof::Kind::CommentOn: return QStringLiteral("proof-comment");
    case proof::Kind::Note: return QStringLiteral("note");
    default: break;
    }
    switch (c.subtype) {
    case FPDF_ANNOT_INK: return QStringLiteral("pencil");
    case FPDF_ANNOT_SQUARE: return QStringLiteral("square");
    case FPDF_ANNOT_CIRCLE: return QStringLiteral("circle");
    case FPDF_ANNOT_LINE: return QStringLiteral("line");
    case FPDF_ANNOT_FREETEXT: return QStringLiteral("typography");
    case FPDF_ANNOT_STAMP: return QStringLiteral("stamp");
    case FPDF_ANNOT_FILEATTACHMENT: return QStringLiteral("paperclip");
    default: return QStringLiteral("message");
    }
}

// Words of the page or of a correction inside a sentence of the program: each keeps its own direction, and
// spaces at its ends are seen
QString quoted(QString s) {
    int a = 0, b = 0;
    while (a < s.size() && s[a] == QLatin1Char(' ')) ++a;
    while (b < s.size() - a && s[s.size() - 1 - b] == QLatin1Char(' ')) ++b;
    s = QString(a, QChar(0x2423)) + s.mid(a, s.size() - a - b) + QString(b, QChar(0x2423));
    return QChar(0x2068) + s + QChar(0x2069);
}

QString bodyOf(const proof::Comment& c) {
    QStringList l;
    using K = proof::Kind;
    const QString marked = c.marked.isEmpty() ? QString() : quoted(c.marked);
    if (c.kind == K::Replace) {
        if (!marked.isEmpty()) l << CommentsPanel::tr("Instead of: %1").arg(marked);
        l << CommentsPanel::tr("Write: %1").arg(quoted(c.text));
    } else if (c.kind == K::Insert) {
        l << CommentsPanel::tr("Write: %1").arg(quoted(c.text));
        if (c.insideWord) l << CommentsPanel::tr("Inside the word: %1").arg(quoted(c.before + QLatin1Char('|') + c.after));
        else if (!c.before.isEmpty() && !c.after.isEmpty()) l << CommentsPanel::tr("Between %1 and %2").arg(quoted(c.before), quoted(c.after));
        else if (!c.before.isEmpty()) l << CommentsPanel::tr("After %1").arg(quoted(c.before));
        else if (!c.after.isEmpty()) l << CommentsPanel::tr("Before %1").arg(quoted(c.after));
    } else {
        if (!marked.isEmpty()) l << (c.kind == K::Strike ? CommentsPanel::tr("Delete: %1") : CommentsPanel::tr("On: %1")).arg(marked);
        if (!c.text.isEmpty()) l << c.text;
    }
    QString s = l.join(QLatin1Char('\n'));
    return s.size() > 1500 ? s.left(1500) + QStringLiteral(" …") : s;
}

QString whenText(const QDateTime& t) { return t.isValid() ? QLocale().toString(t, QLocale::ShortFormat) : QString(); }

// An item with a bold line, wrapped text under it, and a tick box at the end of the bold line
class CommentDelegate : public QStyledItemDelegate {
public:
    CommentDelegate(QTreeWidget* list, std::function<void(const QModelIndex&)> tick) : QStyledItemDelegate(list), m_list(list), m_tick(std::move(tick)) {}

    QSize sizeHint(const QStyleOptionViewItem& o, const QModelIndex& ix) const override {
        if (!ix.data(kHead).isValid()) return QStyledItemDelegate::sizeHint(o, ix) + QSize(0, 6);
        QFont f = o.font;
        f.setBold(true);
        const int w = width(ix);
        int h = 6 + std::max(kIconSize, QFontMetrics(f).height());
        if (const QString body = ix.data(kBody).toString(); !body.isEmpty()) h += 2 + int(std::ceil(text(body, o.font, w)->size().height()));
        return QSize(w, h + 6);
    }

    void paint(QPainter* p, const QStyleOptionViewItem& o, const QModelIndex& ix) const override {
        if (!ix.data(kHead).isValid()) return QStyledItemDelegate::paint(p, o, ix);
        const bool chosen = o.state & QStyle::State_Selected, rtl = o.direction == Qt::RightToLeft;
        const QColor ink = o.palette.color(chosen ? QPalette::HighlightedText : QPalette::Text);
        const QRect r = o.rect.adjusted(kPad, 6, -kPad, -6);
        if (chosen) p->fillRect(o.rect, o.palette.color(QPalette::Highlight));
        QFont f = o.font;
        f.setBold(true);
        const int line = std::max(kIconSize, QFontMetrics(f).height());
        const QRect icon = QStyle::alignedRect(o.direction, Qt::AlignLeading | Qt::AlignVCenter, QSize(kIconSize, kIconSize), QRect(r.left(), r.top(), r.width(), line));
        const QIcon pic = ix.data(kIcon).value<QIcon>();
        pic.paint(p, icon, Qt::AlignCenter, chosen ? QIcon::Selected : QIcon::Normal);
        const bool ticks = ix.data(kDone).isValid();
        QRect head(r.left(), r.top(), r.width(), line);
        if (rtl) head.adjust(ticks ? kIconSize + 6 : 0, 0, -kIconSize - 6, 0);
        else head.adjust(kIconSize + 6, 0, ticks ? -kIconSize - 6 : 0, 0);
        p->save();
        p->setFont(f);
        p->setPen(ink);
        p->drawText(head, int(Qt::AlignVCenter | (rtl ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignAbsolute) | int(rtl ? Qt::TextForceRightToLeft : Qt::TextForceLeftToRight),
                    QFontMetrics(f).elidedText(ix.data(kHead).toString(), Qt::ElideRight, head.width()));
        if (ticks) {
            QStyleOptionButton b;
            b.rect = tickRect(o);
            b.state = QStyle::State_Enabled | (ix.data(kDone).toBool() ? QStyle::State_On : QStyle::State_Off);
            b.palette = o.palette;
            o.widget->style()->drawPrimitive(QStyle::PE_IndicatorCheckBox, &b, p, o.widget);
        }
        if (const QString body = ix.data(kBody).toString(); !body.isEmpty()) {
            const auto d = text(body, o.font, width(ix));
            p->translate(rtl ? r.left() : r.right() + 1 - width(ix), r.top() + line + 2);
            QAbstractTextDocumentLayout::PaintContext c;
            c.palette.setColor(QPalette::Text, ink);
            d->documentLayout()->draw(p, c);
        }
        p->restore();
    }

    bool editorEvent(QEvent* e, QAbstractItemModel* m, const QStyleOptionViewItem& o, const QModelIndex& ix) override {
        if (e->type() == QEvent::MouseButtonRelease && ix.data(kDone).isValid() &&
            tickRect(o).adjusted(-6, -6, 6, 6).contains(static_cast<QMouseEvent*>(e)->position().toPoint())) {
            m_tick(ix);
            return true;
        }
        return QStyledItemDelegate::editorEvent(e, m, o, ix);
    }

private:
    static constexpr int kPad = 6, kIconSize = 20;
    QRect tickRect(const QStyleOptionViewItem& o) const {
        QFont f = o.font;
        f.setBold(true);
        const int line = std::max(kIconSize, QFontMetrics(f).height());
        return QStyle::alignedRect(o.direction, Qt::AlignTrailing | Qt::AlignVCenter, QSize(18, 18), QRect(o.rect.left() + kPad, o.rect.top() + 6, o.rect.width() - 2 * kPad, line));
    }
    int width(const QModelIndex& ix) const {
        int depth = 0;
        for (QModelIndex p = ix.parent(); p.isValid(); p = p.parent()) ++depth;
        return std::max(80, m_list->viewport()->width() - m_list->indentation() * (depth + 1) - 2 * kPad - 2);
    }
    std::unique_ptr<QTextDocument> text(const QString& s, const QFont& f, int w) const {
        auto d = std::make_unique<QTextDocument>();
        d->setDocumentMargin(0);
        d->setDefaultFont(f);
        QTextOption opt;
        opt.setTextDirection(Qt::LayoutDirectionAuto);  // each line by its own words
        opt.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        d->setDefaultTextOption(opt);
        d->setPlainText(s);
        d->setTextWidth(w);
        return d;
    }
    QTreeWidget* m_list;
    std::function<void(const QModelIndex&)> m_tick;
};

constexpr double kFilePt = 10.0;  // the size that other programs write for text without a chosen size

// letters in the box are as large as those of the program, whatever small size the file has
double boxScale() { return std::max(1.0, QApplication::font().pointSizeF() * 1.1 / kFilePt); }

}  // namespace

// =============================================================== the formatted text
namespace richcomment {

QString write(const QTextDocument& d) {
    bool any = false;
    QString out;
    const double k = boxScale();
    for (QTextBlock b = d.begin(); b.isValid(); b = b.next()) {
        out += QStringLiteral("<p dir=\"%1\">").arg(b.text().isRightToLeft() ? QStringLiteral("rtl") : QStringLiteral("ltr"));
        for (auto it = b.begin(); !it.atEnd(); ++it) {
            const QTextFragment f = it.fragment();
            if (!f.isValid()) continue;
            const QTextCharFormat c = f.charFormat();
            QStringList st;
            const bool bold = c.fontWeight() >= QFont::DemiBold;
            st << QStringLiteral("font-size:%1pt").arg(c.hasProperty(QTextFormat::FontPointSize) ? std::round(c.fontPointSize() / k * 10) / 10 : kFilePt);
            if (c.hasProperty(QTextFormat::ForegroundBrush)) st << QStringLiteral("color:%1").arg(c.foreground().color().name(QColor::HexRgb).toUpper());
            if (bold) st << QStringLiteral("font-weight:bold");
            if (c.fontItalic()) st << QStringLiteral("font-style:italic");
            QStringList deco;
            if (c.fontUnderline()) deco << QStringLiteral("underline");
            if (c.fontStrikeOut()) deco << QStringLiteral("line-through");
            if (!deco.isEmpty()) st << QStringLiteral("text-decoration:") + deco.join(QLatin1Char(' '));
            const QStringList fam = c.hasProperty(QTextFormat::FontFamilies) ? c.fontFamilies().toStringList() : QStringList();
            if (!fam.isEmpty()) st << QStringLiteral("font-family:'%1'").arg(QString(fam.first()).remove(QLatin1Char('\'')).remove(QLatin1Char('"')));
            any = any || bold || c.fontItalic() || !deco.isEmpty() || !fam.isEmpty() || c.hasProperty(QTextFormat::ForegroundBrush) ||
                  (c.hasProperty(QTextFormat::FontPointSize) && std::abs(c.fontPointSize() / k - kFilePt) > 0.05);
            QString t = f.text().toHtmlEscaped();
            t.replace(QChar(0x2028), QStringLiteral("<br/>"));
            out += QStringLiteral("<span style=\"%1\">%2</span>").arg(st.join(QLatin1Char(';')), t);
        }
        out += QStringLiteral("</p>");
    }
    if (!any) return {};
    return QStringLiteral("<?xml version=\"1.0\"?><body xmlns=\"http://www.w3.org/1999/xhtml\" xmlns:xfa=\"http://www.xfa.org/schema/xfa-data/1.0/\" "
                          "xfa:APIVersion=\"Acrobat:11.0.0\" xfa:spec=\"2.0.2\">") + out + QStringLiteral("</body>");
}

void read(QTextDocument* d, const QString& rich, const QString& plain) {
    d->clear();
    if (!rich.isEmpty()) {
        QString h = rich;
        h.remove(QRegularExpression(QStringLiteral("<\\?xml[^>]*\\?>")));
        d->setDefaultStyleSheet(QStringLiteral("p, span { white-space: pre-wrap; } p { margin: 0px; }"));
        d->setHtml(h);
        const auto bare = [](QString s) { return s.remove(QRegularExpression(QStringLiteral("\\s+"))); };
        if (bare(d->toPlainText()) == bare(plain)) {
            const double k = boxScale();
            struct Part {
                int from, to;
                QTextCharFormat f;
            };
            QVector<Part> parts;
            for (QTextBlock b = d->begin(); b.isValid(); b = b.next())
                for (auto it = b.begin(); !it.atEnd(); ++it) {
                    const QTextFragment f = it.fragment();
                    if (!f.isValid()) continue;
                    const QTextCharFormat c = f.charFormat();
                    QTextCharFormat n;  // only what a person chooses; the rest is the look of the box
                    if (c.fontWeight() >= QFont::DemiBold) n.setFontWeight(QFont::Bold);
                    if (c.fontItalic()) n.setFontItalic(true);
                    if (c.fontUnderline()) n.setFontUnderline(true);
                    if (c.fontStrikeOut()) n.setFontStrikeOut(true);
                    const QColor ink = c.foreground().style() == Qt::NoBrush ? QColor(Qt::black) : c.foreground().color();
                    if (ink != QColor(Qt::black)) n.setForeground(ink);  // black is the usual colour: white in a dark window
                    const double pt = c.hasProperty(QTextFormat::FontPointSize) ? c.fontPointSize()
                                      : c.hasProperty(QTextFormat::FontPixelSize) ? c.intProperty(QTextFormat::FontPixelSize) * 0.75
                                                                                  : kFilePt;
                    if (std::abs(pt - kFilePt) > 0.05) n.setFontPointSize(pt * k);
                    const QStringList fam = c.fontFamilies().toStringList();
                    static const QStringList usual{QStringLiteral("Helvetica"), QStringLiteral("Arial"), QStringLiteral("sans-serif"), QStringLiteral("serif"), QStringLiteral("MS Shell Dlg 2")};
                    if (c.hasProperty(QTextFormat::FontFamilies) && !fam.isEmpty() && !usual.contains(fam.first().trimmed())) n.setFontFamilies({fam.first().trimmed()});
                    parts << Part{f.position(), f.position() + f.length(), n};
                }
            for (const Part& p : std::as_const(parts)) {
                QTextCursor c(d);
                c.setPosition(p.from);
                c.setPosition(p.to, QTextCursor::KeepAnchor);
                c.setCharFormat(p.f);
            }
            QTextCursor all(d);
            all.select(QTextCursor::Document);
            all.setBlockFormat(QTextBlockFormat());
            return;
        }
        d->clear();  // another program changed the plain text only: that is the text
    }
    d->setPlainText(plain);
}

}  // namespace richcomment

// =============================================================== CommentEdit
void CommentEdit::keyPressEvent(QKeyEvent* e) {
    const auto mods = e->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier | Qt::AltModifier);
    if (e->key() == Qt::Key_Escape) return emit cancelled();
    if ((e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) && !(mods & Qt::ShiftModifier)) return emit accepted();
    if (mods == Qt::ControlModifier && (e->key() == Qt::Key_B || e->key() == Qt::Key_I || e->key() == Qt::Key_U)) {
        QTextCharFormat f;
        const QTextCharFormat now = currentCharFormat();
        if (e->key() == Qt::Key_B) f.setFontWeight(now.fontWeight() >= QFont::DemiBold ? QFont::Normal : QFont::Bold);
        if (e->key() == Qt::Key_I) f.setFontItalic(!now.fontItalic());
        if (e->key() == Qt::Key_U) f.setFontUnderline(!now.fontUnderline());
        mergeCurrentCharFormat(f);
        return;
    }
    QTextEdit::keyPressEvent(e);
}

bool CommentEdit::event(QEvent* e) {
    if (e->type() == QEvent::ShortcutOverride) {  // these keys are the box's while it is written in
        auto* k = static_cast<QKeyEvent*>(e);
        const bool ctrl = k->modifiers() == Qt::ControlModifier;
        if (k->key() == Qt::Key_Escape || k->key() == Qt::Key_Delete || k->key() == Qt::Key_Insert ||
            (ctrl && (k->key() == Qt::Key_B || k->key() == Qt::Key_I || k->key() == Qt::Key_U)) || (!(k->modifiers() & ~Qt::ShiftModifier) && !k->text().isEmpty())) {
            e->accept();
            return true;
        }
    }
    return QTextEdit::event(e);
}

// =============================================================== CommentsPanel
static QToolButton* button(QWidget* parent, const QString& icon, const QString& tip, bool checkable = false) {
    auto* b = new QToolButton(parent);
    b->setIcon(Icons::get(icon));
    b->setIconSize(QSize(20, 20));
    b->setAutoRaise(true);
    b->setToolTip(tip);
    b->setAccessibleName(tip);
    b->setCheckable(checkable);
    return b;
}

CommentsPanel::CommentsPanel(QWidget* parent) : QWidget(parent) {
    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(2);

    auto* bar = new QHBoxLayout;
    bar->setContentsMargins(4, 4, 4, 0);
    bar->setSpacing(2);
    m_sort = new QComboBox(this);
    m_sort->addItem(tr("By place on the page"));
    m_sort->addItem(tr("By date"));
    m_sort->addItem(tr("By writer"));
    m_sort->addItem(tr("By kind"));
    m_sort->setAccessibleName(tr("Order of the comments"));
    m_sort->setToolTip(tr("Order of the comments"));
    m_sort->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_sort->setMinimumContentsLength(8);
    m_sort->setCurrentIndex(std::clamp(Settings::instance().raw().value(QStringLiteral("comments/sort"), 0).toInt(), 0, 3));
    bar->addWidget(m_sort, 1);
    m_filter = button(this, QStringLiteral("filter"), tr("Which comments to show"));
    m_filter->setPopupMode(QToolButton::InstantPopup);
    m_filter->setMenu(new QMenu(m_filter));
    m_prev = button(this, QStringLiteral("chevron-up"), tr("Previous comment"));
    m_next = button(this, QStringLiteral("chevron-down"), tr("Next comment"));
    for (QToolButton* b : {m_filter, m_prev, m_next}) bar->addWidget(b);
    lay->addLayout(bar);

    m_empty = new QLabel(this);
    m_empty->setWordWrap(true);
    m_empty->setAlignment(Qt::AlignTop | Qt::AlignLeading);
    m_empty->setMargin(10);
    m_empty->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
    lay->addWidget(m_empty);

    m_list = new QTreeWidget(this);
    m_list->setHeaderHidden(true);
    m_list->setFrameShape(QFrame::NoFrame);
    m_list->setIndentation(12);
    m_list->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_list->setContextMenuPolicy(Qt::CustomContextMenu);
    m_list->setAccessibleName(tr("Comments"));
    m_list->setItemDelegate(new CommentDelegate(m_list, [this](const QModelIndex& ix) {
        const QPoint k = ix.data(kKey).toPoint();
        setDone({k.x(), k.y()}, !ix.data(kDone).toBool());
    }));
    m_list->viewport()->installEventFilter(this);
    m_list->installEventFilter(this);
    lay->addWidget(m_list, 1);

    // ---- the box for writing
    m_box = new QFrame(this);
    m_box->setFrameShape(QFrame::StyledPanel);
    m_box->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
    auto* box = new QVBoxLayout(m_box);
    box->setContentsMargins(6, 6, 6, 6);
    box->setSpacing(4);
    m_title = new QLabel(m_box);
    m_title->setWordWrap(true);
    m_title->setTextFormat(Qt::PlainText);
    QFont bold = m_title->font();
    bold.setBold(true);
    m_title->setFont(bold);
    box->addWidget(m_title);
    m_format = new QWidget(m_box);
    m_format->hide();
    box->addWidget(m_format);
    m_edit = new CommentEdit(m_box);
    m_edit->setAcceptRichText(true);
    m_edit->setTabChangesFocus(true);
    m_edit->setMinimumHeight(70);
    m_edit->setMaximumHeight(170);
    QFont f = QApplication::font();
    f.setPointSizeF(f.pointSizeF() * 1.1);
    m_edit->setFont(f);
    m_edit->setAccessibleName(tr("Text of the comment"));
    box->addWidget(m_edit);
    m_hint = new QLabel(m_box);
    m_hint->setWordWrap(true);
    box->addWidget(m_hint);
    auto* row = new QHBoxLayout;
    row->setSpacing(4);
    m_save = new QToolButton(m_box);
    m_save->setText(tr("Keep"));
    m_save->setIcon(Icons::get(QStringLiteral("check")));
    m_save->setToolTip(tr("Keep (Enter). Shift+Enter starts a new line."));
    m_cancel = new QToolButton(m_box);
    m_cancel->setText(tr("Cancel"));
    m_cancel->setIcon(Icons::get(QStringLiteral("x")));
    m_cancel->setToolTip(tr("Cancel (Esc)"));
    for (QToolButton* b : {m_save, m_cancel}) {
        b->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        row->addWidget(b);
    }
    row->addStretch(1);
    m_spaces = button(m_box, QStringLiteral("pilcrow"), tr("Show the spaces as dots"), true);
    m_spaces->setChecked(Settings::instance().raw().value(QStringLiteral("comments/spaces"), false).toBool());
    m_formatBtn = button(m_box, QStringLiteral("typography"), tr("Bold, colour, font and size"), true);
    row->addWidget(m_spaces);
    row->addWidget(m_formatBtn);
    box->addLayout(row);
    lay->addWidget(m_box);
    m_box->hide();

    // ---- wiring
    m_reader.setSingleShot(true);
    connect(&m_reader, &QTimer::timeout, this, &CommentsPanel::readSome);
    connect(m_sort, &QComboBox::currentIndexChanged, this, [this](int i) {
        Settings::instance().raw().setValue(QStringLiteral("comments/sort"), i);
        rebuild();
    });
    connect(m_prev, &QToolButton::clicked, this, [this] { step(-1); });
    connect(m_next, &QToolButton::clicked, this, [this] { step(1); });
    connect(m_filter->menu(), &QMenu::aboutToShow, this, [this] {
        QMenu* m = m_filter->menu();
        m->clear();
        auto add = [&](const QString& name, bool on, const std::function<void()>& fn) {
            QAction* a = m->addAction(name, this, [this, fn] {
                fn();
                rebuild();
            });
            a->setCheckable(true);
            a->setChecked(on);
        };
        add(tr("All comments"), m_show == All, [this] { m_show = All; });
        add(tr("Not done yet"), m_show == Open, [this] { m_show = Open; });
        add(tr("Done"), m_show == Done, [this] { m_show = Done; });
        m->addSeparator();
        QStringList who;
        for (const auto& page : std::as_const(m_comments))
            for (const auto& c : page)
                if (!c.author.isEmpty() && !who.contains(c.author)) who << c.author;
        std::sort(who.begin(), who.end());
        add(tr("Of all the writers"), m_author.isEmpty(), [this] { m_author.clear(); });
        for (const QString& w : std::as_const(who)) add(tr("Only of %1").arg(w), m_author == w, [this, w] { m_author = w; });
    });
    connect(m_list, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* it) {
        const Key k = keyOf(it);
        if (k.first < 0) return;
        if (const proof::Comment* c = find(k)) emit placeRequested(c->page, c->start.isValid() ? c->start : c->rect, c->index);
    });
    connect(m_list, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem* it) {
        if (const Key k = keyOf(it); k.first >= 0) edit(k.first, k.second);
    });
    connect(m_list, &QTreeWidget::customContextMenuRequested, this, &CommentsPanel::menuFor);
    connect(m_edit, &CommentEdit::accepted, this, [this] {
        commit();
        emit finished();
    });
    connect(m_edit, &CommentEdit::cancelled, this, &CommentsPanel::cancel);
    connect(m_edit, &QTextEdit::textChanged, this, &CommentsPanel::textChanged);
    connect(m_save, &QToolButton::clicked, m_edit, &CommentEdit::accepted);
    connect(m_cancel, &QToolButton::clicked, this, &CommentsPanel::cancel);
    auto spaces = [this] {
        QTextOption o = m_edit->document()->defaultTextOption();
        QTextOption::Flags fl = o.flags();
        fl.setFlag(QTextOption::ShowTabsAndSpaces, m_spaces->isChecked());
        o.setFlags(fl);
        m_edit->document()->setDefaultTextOption(o);
        Settings::instance().raw().setValue(QStringLiteral("comments/spaces"), m_spaces->isChecked());
    };
    connect(m_spaces, &QToolButton::toggled, this, spaces);
    spaces();
    connect(m_formatBtn, &QToolButton::toggled, this, [this](bool on) {
        if (on && !m_font) buildFormatting();
        m_format->setVisible(on);
        m_edit->setFocus();
    });
    updateBar();
}

CommentsPanel::~CommentsPanel() = default;

void CommentsPanel::changeEvent(QEvent* e) {
    QWidget::changeEvent(e);
    if (e->type() == QEvent::FontChange || e->type() == QEvent::PaletteChange) m_list->doItemsLayout();
}

bool CommentsPanel::eventFilter(QObject* o, QEvent* e) {
    if (o == m_list->viewport() && e->type() == QEvent::Resize) QTimer::singleShot(0, m_list, [l = m_list] { l->doItemsLayout(); });  // the lines wrap anew
    if (o == m_list && e->type() == QEvent::KeyPress) {
        const Key k = keyOf(m_list->currentItem());
        const int key = static_cast<QKeyEvent*>(e)->key();
        if (k.first >= 0 && (key == Qt::Key_Return || key == Qt::Key_Enter)) {
            edit(k.first, k.second);
            return true;
        }
        if (k.first >= 0 && key == Qt::Key_Delete) {
            if (m_doc && (!m_mayChange || m_mayChange())) m_doc->removeAnnotation(k.first, k.second);
            return true;
        }
        if (k.first >= 0 && key == Qt::Key_Space) {
            if (const proof::Comment* c = find(k)) setDone(k, !c->done);
            return true;
        }
    }
    return QWidget::eventFilter(o, e);
}

// ------------------------------------------------------------------ reading
void CommentsPanel::setDocument(PdfDocument* doc) {
    if (m_doc) disconnect(m_doc, nullptr, this, nullptr);
    m_doc = doc;
    closeEditor();
    if (m_doc) {
        connect(m_doc, &PdfDocument::structureChanged, this, &CommentsPanel::readAll);
        connect(m_doc, &PdfDocument::pageChanged, this, &CommentsPanel::pageDirty);
    }
    readAll();
}

void CommentsPanel::readAll() {
    m_comments.clear();
    m_todo.clear();
    if (m_editing.first >= 0) closeEditor();  // the comment may be gone
    if (m_doc)
        for (int i = 0; i < m_doc->pageCount(); ++i) m_todo << i;
    m_sinceShown.start();
    m_reader.start(150);
    rebuild();
}

void CommentsPanel::pageDirty(int page) {
    if (!m_todo.contains(page)) m_todo.prepend(page);
    m_reader.start(60);
}

// A long book is read little by little, and the window stays quick
void CommentsPanel::readSome() {
    if (!m_doc) return;
    QElapsedTimer t;
    t.start();
    bool found = false;
    while (!m_todo.isEmpty() && t.elapsed() < 25) {
        const int page = m_todo.takeFirst();
        if (page < 0 || page >= m_doc->pageCount()) continue;
        const auto list = proof::comments(*m_doc, page);
        found = found || !list.isEmpty() || m_comments.contains(page);
        if (list.isEmpty()) m_comments.remove(page);
        else m_comments.insert(page, list);
        if (m_doc->core()->pages.size() > 64) m_doc->core()->closePage(page);
    }
    if (!m_todo.isEmpty()) m_reader.start(5);
    if (m_todo.isEmpty() || (found && m_sinceShown.elapsed() > 700)) {
        rebuild();
        m_sinceShown.start();
    }
}

const proof::Comment* CommentsPanel::find(Key k) const {
    const auto it = m_comments.constFind(k.first);
    if (it == m_comments.constEnd()) return nullptr;
    for (const proof::Comment& c : *it)
        if (c.index == k.second || c.parts.contains(k.second)) return &c;
    return nullptr;
}

CommentsPanel::Key CommentsPanel::keyOf(const QTreeWidgetItem* it) const {
    if (!it || !it->data(0, kKey).isValid()) return {-1, -1};
    const QPoint p = it->data(0, kKey).toPoint();
    return {p.x(), p.y()};
}

// ------------------------------------------------------------------ the list
void CommentsPanel::rebuild() {
    const Key was = m_wanted.first >= 0 ? m_wanted : keyOf(m_list->currentItem());
    const int scroll = m_list->verticalScrollBar()->value();
    m_building = true;
    m_list->clear();
    QVector<const proof::Comment*> all;
    int total = 0;
    for (const auto& page : std::as_const(m_comments))
        for (const auto& c : page) {
            ++total;
            if ((m_show == Open && c.done) || (m_show == Done && !c.done) || (!m_author.isEmpty() && c.author != m_author)) continue;
            all << &c;
        }
    const Sort sort = Sort(m_sort->currentIndex());
    if (sort == ByDate) std::stable_sort(all.begin(), all.end(), [](auto* a, auto* b) { return a->when > b->when; });
    if (sort == ByAuthor) std::stable_sort(all.begin(), all.end(), [](auto* a, auto* b) { return a->author.localeAwareCompare(b->author) < 0; });
    if (sort == ByKind) std::stable_sort(all.begin(), all.end(), [](auto* a, auto* b) { return a->kind != b->kind ? a->kind < b->kind : a->subtype < b->subtype; });
    QTreeWidgetItem *group = nullptr, *pick = nullptr;
    QString groupName;
    for (const proof::Comment* c : std::as_const(all)) {
        const QString name = sort == ByPlace    ? tr("Page %1").arg(c->page + 1)
                             : sort == ByDate   ? (c->when.isValid() ? QLocale().toString(c->when.date(), QLocale::ShortFormat) : tr("Without a date"))
                             : sort == ByAuthor ? (c->author.isEmpty() ? tr("Without a name") : c->author)
                                                : kindName(*c);
        if (!group || name != groupName) {
            group = new QTreeWidgetItem(m_list);
            group->setText(0, name);
            groupName = name;
        }
        auto* it = new QTreeWidgetItem(group);
        QStringList head{kindName(*c)};
        if (sort != ByPlace) head << tr("Page %1").arg(c->page + 1);
        if (!c->author.isEmpty() && sort != ByAuthor) head << QChar(0x2068) + c->author + QChar(0x2069);
        const QString first = head.join(QStringLiteral(" · ")), body = bodyOf(*c);
        it->setData(0, kKey, QPoint(c->page, c->index));
        it->setData(0, kHead, first);
        it->setData(0, kBody, body);
        it->setData(0, kDone, c->done);
        QColor ink = c->color.isValid() ? c->color : QColor();
        if (ink.isValid()) {
            ink.setAlpha(255);
            if (palette().color(QPalette::Base).lightness() > 128 && ink.lightness() > 110) ink = ink.darker(100 + (ink.lightness() - 90) / 2);
        }
        it->setData(0, kIcon, ink.isValid() ? Icons::colored(kindIcon(*c), ink) : Icons::get(kindIcon(*c)));
        it->setData(0, Qt::AccessibleTextRole, first + QLatin1Char('\n') + body + (c->done ? QLatin1Char('\n') + tr("Done") : QString()));
        it->setToolTip(0, QStringList{c->author, whenText(c->when)}.filter(QRegularExpression(QStringLiteral("."))).join(QStringLiteral(" · ")));
        for (const auto& r : c->replies) {
            auto* a = new QTreeWidgetItem(it);
            a->setData(0, kKey, QPoint(c->page, r.index));
            a->setData(0, kHead, r.author.isEmpty() ? tr("Reply") : tr("Reply of %1").arg(QChar(0x2068) + r.author + QChar(0x2069)));
            a->setData(0, kBody, r.text);
            a->setData(0, kIcon, Icons::get(QStringLiteral("message")));
            a->setData(0, Qt::AccessibleTextRole, r.author + QLatin1Char('\n') + r.text);
            a->setToolTip(0, whenText(r.when));
        }
        if (was == Key(c->page, c->index) || (was.first == c->page && c->parts.contains(was.second))) pick = it;
    }
    m_list->expandAll();
    m_shown = int(all.size());
    m_list->verticalScrollBar()->setValue(scroll);
    if (pick) {
        m_list->setCurrentItem(pick);
        if (m_wanted.first >= 0) m_list->scrollToItem(pick);
        m_wanted = {-1, -1};
    }
    m_building = false;
    m_empty->setText(!m_todo.isEmpty() ? tr("Looking for comments...")
                     : total == 0      ? tr("There are no comments in this document.\n\nTo write one: select words and choose what to do with them (Comment menu, or the proof-reading bar).")
                                       : tr("No comment fits what was chosen to be shown."));
    updateBar();
}

void CommentsPanel::updateBar() {
    m_empty->setVisible(m_shown == 0);
    m_list->setVisible(m_shown > 0);
    for (QToolButton* b : {m_prev, m_next}) b->setEnabled(m_shown > 0);
    m_filter->setIcon(m_show != All || !m_author.isEmpty() ? Icons::colored(QStringLiteral("filter"), palette().color(QPalette::Highlight)) : Icons::get(QStringLiteral("filter")));
}

void CommentsPanel::select(int page, int index) {
    m_wanted = {page, index};
    for (QTreeWidgetItemIterator i(m_list); *i; ++i) {
        const Key k = keyOf(*i);
        const proof::Comment* c = k.first == page ? find(k) : nullptr;
        if (!c || (c->index != index && !c->parts.contains(index)) || k.second != c->index) continue;
        m_list->setCurrentItem(*i);
        m_list->scrollToItem(*i);
        m_wanted = {-1, -1};
        return;
    }
}

void CommentsPanel::step(int direction) {
    QVector<QTreeWidgetItem*> items;
    for (QTreeWidgetItemIterator i(m_list); *i; ++i)
        if ((*i)->data(0, kDone).isValid()) items << *i;
    if (items.isEmpty()) return;
    QTreeWidgetItem* now = m_list->currentItem();
    while (now && !now->data(0, kDone).isValid()) now = now->parent();
    int at = int(items.indexOf(now));
    at = at < 0 ? (direction > 0 ? 0 : int(items.size()) - 1) : at + direction;
    if (at < 0 || at >= items.size()) {
        emit message(direction > 0 ? tr("This was the last comment.") : tr("This was the first comment."));
        return;
    }
    m_list->setCurrentItem(items[at]);
    m_list->scrollToItem(items[at]);
    if (const proof::Comment* c = find(keyOf(items[at]))) emit placeRequested(c->page, c->start.isValid() ? c->start : c->rect, c->index);
}

void CommentsPanel::setDone(Key k, bool done) {
    if (!m_doc || (m_mayChange && !m_mayChange())) return;
    commit();
    proof::setDone(*m_doc, k.first, k.second, done);
}

void CommentsPanel::menuFor(const QPoint& at) {
    QTreeWidgetItem* it = m_list->itemAt(at);
    const Key k = keyOf(it);
    if (k.first < 0 || !m_doc) return;
    const bool isReply = !it->data(0, kDone).isValid();
    QMenu m(this);
    m.addAction(Icons::get(QStringLiteral("pencil")), tr("Edit text..."), this, [=, this] { edit(k.first, k.second); });
    if (!isReply) {
        m.addAction(Icons::get(QStringLiteral("message")), tr("Reply..."), this, [=, this] {
            if (m_mayChange && !m_mayChange()) return;
            commit();
            m_editing = k;
            m_replying = true;
            openEditor(tr("Reply"), {}, {});
        });
        const bool done = it->data(0, kDone).toBool();
        m.addAction(Icons::get(QStringLiteral("check")), done ? tr("Not done") : tr("Done"), this, [=, this] { setDone(k, !done); });
    }
    m.addSeparator();
    m.addAction(Icons::get(QStringLiteral("trash")), tr("Delete"), this, [=, this] {
        if (!m_mayChange || m_mayChange()) m_doc->removeAnnotation(k.first, k.second);
    });
    m.exec(m_list->viewport()->mapToGlobal(at));
}

// ------------------------------------------------------------------ writing
void CommentsPanel::begin(const proof::Mark& mark, const QString& marked) {
    commit();
    m_new = std::make_unique<proof::Mark>(mark);
    emit pendingChanged(m_new.get());
    QString about = marked.simplified();
    if (about.size() > 60) about = about.left(60) + QStringLiteral("…");
    using K = proof::Kind;
    const QString title = mark.kind == K::Replace  ? (about.isEmpty() ? tr("The new text:") : tr("Instead of %1 write:").arg(quoted(about)))
                          : mark.kind == K::Insert ? tr("The text to insert here:")
                          : about.isEmpty()        ? tr("Comment:")
                                                   : tr("Comment on %1:").arg(quoted(about));
    openEditor(title, mark.text, {});
}

void CommentsPanel::edit(int page, int index) {
    commit();
    QString text, rich, title = tr("Comment:");
    const proof::Comment* c = find({page, index});
    if (!c && m_doc) {  // not read yet
        const auto list = proof::comments(*m_doc, page);
        if (!list.isEmpty()) m_comments.insert(page, list);
        rebuild();
        c = find({page, index});
    }
    if (c && !c->layer.isEmpty()) {
        emit layerActivated(page, index);
        return;
    }
    if (c) {
        index = c->index;
        text = c->text;
        rich = c->rich;
        if (c->kind == proof::Kind::Replace) title = c->marked.isEmpty() ? tr("The new text:") : tr("Instead of %1 write:").arg(quoted(c->marked.left(60)));
        else if (c->kind == proof::Kind::Insert) title = tr("The text to insert here:");
        else if (!c->author.isEmpty()) title = tr("Comment of %1:").arg(quoted(c->author));
    } else {  // a reply
        bool found = false;
        for (const auto& o : m_comments.value(page))
            for (const auto& r : o.replies)
                if (r.index == index) text = r.text, found = true;
        if (!found) return;
        title = tr("Reply");
    }
    if (m_mayChange && !m_mayChange()) return;
    if (c) select(page, index);
    m_editing = {page, index};
    openEditor(title, text, rich);
}

void CommentsPanel::openEditor(const QString& title, const QString& text, const QString& rich) {
    m_title->setText(title);
    richcomment::read(m_edit->document(), rich, text);
    m_edit->setCurrentCharFormat(rich.isEmpty() ? QTextCharFormat() : m_edit->currentCharFormat());
    m_wasText = m_edit->toPlainText();
    m_wasRich = richcomment::write(*m_edit->document());
    m_edit->moveCursor(QTextCursor::End);
    if (!m_wasRich.isEmpty()) m_formatBtn->setChecked(true);
    m_box->show();
    m_edit->setFocus();
    textChanged();
}

void CommentsPanel::closeEditor() {
    const bool pending = m_new != nullptr;
    m_new.reset();
    m_editing = {-1, -1};
    m_replying = false;
    m_box->hide();
    if (pending) emit pendingChanged(nullptr);
}

void CommentsPanel::cancel() {
    closeEditor();
    emit finished();
}

void CommentsPanel::commit() {
    if (!m_box->isVisibleTo(this) || !m_doc) return;
    const QString text = m_edit->toPlainText(), rich = richcomment::write(*m_edit->document());
    if (m_new) {
        proof::Mark m = *m_new;
        m.text = text;
        m.rich = rich;
        closeEditor();
        // a correction without words says nothing; a comment on words is at least a highlight
        if (text.isEmpty() && m.kind != proof::Kind::CommentOn) return;
        const int index = proof::add(*m_doc, m);
        if (index >= 0) select(m.page, index);
        else emit message(tr("The comment could not be added."));
        return;
    }
    const Key k = m_editing;
    const bool replying = m_replying;
    closeEditor();
    if (k.first < 0) return;
    if (replying) {
        if (!text.isEmpty()) proof::reply(*m_doc, k.first, k.second, text);
        return;
    }
    if (text == m_wasText && rich == m_wasRich) return;
    if (!proof::setText(*m_doc, k.first, k.second, text, rich)) emit message(tr("The comment could not be changed."));
}

// A space too many at the ends of a correction goes into the book with it
void CommentsPanel::textChanged() {
    const QString s = m_edit->toPlainText();
    const bool correction = m_new ? m_new->kind == proof::Kind::Replace || m_new->kind == proof::Kind::Insert : false;
    const proof::Comment* c = m_editing.first >= 0 && !m_replying ? find(m_editing) : nullptr;
    const bool exact = correction || (c && (c->kind == proof::Kind::Replace || c->kind == proof::Kind::Insert));
    QString hint;
    if (exact && !s.isEmpty()) {
        const bool a = s.front().isSpace(), b = s.back().isSpace();
        const bool insert = m_new ? m_new->kind == proof::Kind::Insert : c && c->kind == proof::Kind::Insert;
        if (a && b) hint = tr("There is a space at the beginning and at the end.");
        else if (a) hint = tr("There is a space at the beginning.");
        else if (b) hint = tr("There is a space at the end.");
        else if (s.contains(QStringLiteral("  "))) hint = tr("There are two spaces in a row.");
        if (insert && (a || b)) hint.clear();  // (words that are inserted need one)
    } else if (exact) {
        hint = tr("Write only the correction itself, exactly as it should be printed.");
    }
    m_hint->setText(hint);
    m_hint->setVisible(!hint.isEmpty());
}

void CommentsPanel::format(const std::function<void(QTextCharFormat&)>& set) {
    QTextCharFormat f;
    set(f);
    QTextCursor c = m_edit->textCursor();
    if (!c.hasSelection() && !m_edit->document()->isEmpty()) {  // nothing is selected: all of it
        QTextCursor all(m_edit->document());
        all.select(QTextCursor::Document);
        all.mergeCharFormat(f);
    }
    m_edit->mergeCurrentCharFormat(f);
    m_edit->setFocus();
}

void CommentsPanel::buildFormatting() {
    auto* lay = new QVBoxLayout(m_format);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(2);
    auto* row = new QHBoxLayout;
    row->setSpacing(2);
    struct Style {
        const char* icon;
        QString tip;
        std::function<void(QTextCharFormat&)> set;
    };
    auto now = [this] { return m_edit->textCursor().hasSelection() || m_edit->document()->isEmpty() ? m_edit->currentCharFormat() : [this] {
        QTextCursor c(m_edit->document());
        c.setPosition(1);
        return c.charFormat();
    }(); };
    const QVector<Style> styles{
        {"bold", tr("Bold (Ctrl+B)"), [now](QTextCharFormat& f) { f.setFontWeight(now().fontWeight() >= QFont::DemiBold ? QFont::Normal : QFont::Bold); }},
        {"italic", tr("Italic (Ctrl+I)"), [now](QTextCharFormat& f) { f.setFontItalic(!now().fontItalic()); }},
        {"underline", tr("Underline (Ctrl+U)"), [now](QTextCharFormat& f) { f.setFontUnderline(!now().fontUnderline()); }}};
    for (const Style& s : styles) {
        auto* b = button(m_format, QLatin1String(s.icon), s.tip);
        connect(b, &QToolButton::clicked, this, [this, set = s.set] { format(set); });
        row->addWidget(b);
    }
    auto* colour = button(m_format, QStringLiteral("palette"), tr("Text colour"));
    colour->setPopupMode(QToolButton::InstantPopup);
    auto* menu = new QMenu(colour);
    for (const auto& [c, name] : {std::pair<QColor, QString>{QColor(), tr("Usual colour")}, {QColor(200, 0, 0), tr("Red")}, {QColor(0, 90, 220), tr("Blue")}, {QColor(0, 128, 0), tr("Green")},
                                  {QColor(230, 110, 0), tr("Orange")}, {QColor(130, 40, 160), tr("Purple")}}) {
        const QColor col = c;
        menu->addAction(col.isValid() ? Icons::colorSwatch(col) : QIcon(), name, this, [this, col] {
            if (col.isValid()) return format([col](QTextCharFormat& f) { f.setForeground(col); });
            QTextCursor cur = m_edit->textCursor();
            const int from = cur.hasSelection() ? cur.selectionStart() : 0, to = cur.hasSelection() ? cur.selectionEnd() : m_edit->document()->characterCount() - 1;
            for (int i = from; i < to; ++i) {
                QTextCursor one(m_edit->document());
                one.setPosition(i);
                one.setPosition(i + 1, QTextCursor::KeepAnchor);
                QTextCharFormat f = one.charFormat();
                f.clearForeground();
                one.setCharFormat(f);
            }
            QTextCharFormat f = m_edit->currentCharFormat();
            f.clearForeground();
            m_edit->setCurrentCharFormat(f);
        });
    }
    colour->setMenu(menu);
    row->addWidget(colour);
    row->addStretch(1);
    lay->addLayout(row);
    auto* row2 = new QHBoxLayout;
    row2->setSpacing(2);
    m_font = new QFontComboBox(m_format);
    m_font->setAccessibleName(tr("Font"));
    m_font->setToolTip(tr("Font"));
    m_font->setMinimumContentsLength(6);
    m_font->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_size = new QComboBox(m_format);
    m_size->setAccessibleName(tr("Text size"));
    m_size->setToolTip(tr("Text size"));
    for (int s : {8, 9, 10, 11, 12, 14, 16, 18, 20, 24}) m_size->addItem(QString::number(s), s);
    m_size->setCurrentText(QString::number(int(kFilePt)));
    row2->addWidget(m_font, 1);
    row2->addWidget(m_size);
    lay->addLayout(row2);
    connect(m_font, &QComboBox::activated, this, [this] { format([this](QTextCharFormat& f) { f.setFontFamilies({m_font->currentFont().family()}); }); });
    connect(m_size, &QComboBox::activated, this, [this] { format([this](QTextCharFormat& f) { f.setFontPointSize(m_size->currentData().toDouble() * boxScale()); }); });
    auto show = [this](const QTextCharFormat& f) {
        const QStringList fam = f.fontFamilies().toStringList();
        m_font->setCurrentFont(QFont(f.hasProperty(QTextFormat::FontFamilies) && !fam.isEmpty() ? fam.first() : m_edit->font().family()));
        m_size->setCurrentText(QString::number(int(std::round(f.hasProperty(QTextFormat::FontPointSize) ? f.fontPointSize() / boxScale() : kFilePt))));
    };
    connect(m_edit, &QTextEdit::currentCharFormatChanged, this, show);
    show(m_edit->currentCharFormat());
}

}  // namespace yeria
