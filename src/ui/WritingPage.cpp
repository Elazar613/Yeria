#include "ui/WritingPage.h"

#include "app/Icons.h"
#include "app/SpellCheck.h"
#include "core/Drawing.h"

#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QClipboard>
#include <QColorDialog>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QFontDatabase>
#include <QImageReader>
#include <QMenu>
#include <QMimeData>
#include <QPainter>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSyntaxHighlighter>
#include <QTextList>
#include <QTextDocumentFragment>
#include <QTextTable>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

namespace yeria {

namespace cp = compose::page;
using compose::tree::Opts;
using compose::tree::parseOpts;

static constexpr QChar kThing = QChar::ObjectReplacementCharacter;
static constexpr QChar kNewLine(0x2028);
static constexpr char kMime[] = "application/x-yeria-words";

// ===================================================================== what is not letters
class Things : public QObject, public QTextObjectInterface {
    Q_OBJECT
    Q_INTERFACES(QTextObjectInterface)
public:
    explicit Things(WritingPage* p) : QObject(p), m_p(p) {}

    QHash<int, QRectF> seen;  // where each one is, in the document

    QSizeF intrinsicSize(QTextDocument* doc, int position, const QTextFormat& format) override {
        const QString code = format.stringProperty(cp::kCode);
        const double k = m_p->k();
        const cp::Face f = cp::faceOf(format.toCharFormat(), m_p->m_sheet);
        const double em = f.size * k, room = m_p->roomAt(position) - 1;
        if (code.startsWith(QLatin1String("^["))) return {QFontMetricsF(font(f, 0.62)).horizontalAdvance(noteAt(position)) + em * 0.06, em * 0.8};
        if (code.startsWith(QLatin1String("$$"))) {
            double w = 0, h = em * 0.4;
            for (const auto& m : rows(code, f)) w = std::max(w, m->width * z()), h += (m->ascent + m->descent) * z() + em * 0.35;
            return {std::min(w, room), h};
        }
        if (code.startsWith('$')) {
            const auto m = formula(code.mid(1).chopped(1), font(f));
            return {m->width * z() + 1, m->ascent * z()};
        }
        if (code.startsWith(QLatin1String("[["))) return {QFontMetricsF(font(f)).horizontalAdvance(clauseOf(code)) + 1, em * 0.8};
        if (code.startsWith(QLatin1String("![")) || code.startsWith(QLatin1String("```"))) return pictureSize(code, room);
        if (code == QLatin1String("---page---")) return {room, em * 2.2};
        if (code == QLatin1String("---")) return {room, em * 0.9};
        if (code == QLatin1String("[toc]")) return {room, (m_p->m_numbers.headings.isEmpty() ? 2 : std::count_if(m_p->m_numbers.headings.begin(), m_p->m_numbers.headings.end(), [](const auto& h) { return h.level < 3; })) * em * 1.5 + em * 0.5};
        if (code.startsWith(QLatin1String("[space"))) return {room, std::max(em * 0.5, compose::tree::points(code.mid(6).chopped(1), 14) * k)};
        if (code.startsWith(QLatin1String("[columns"))) return {room, em * 1.8};
        // something to fill in
        const QString kind = code.mid(1).section(QRegularExpression(QStringLiteral("[ }]")), 0, 0);
        const Opts o = parseOpts(code.mid(1).chopped(1).section(' ', 1));
        if (kind == QLatin1String("check")) return {em * 1.05, em * 0.85};
        if (kind == QLatin1String("digits")) return {std::min(room, em * 1.15 * std::clamp(o.value(QStringLiteral("n"), QStringLiteral("9")).toInt(), 1, 40)), em * 0.95};
        if (kind == QLatin1String("cell")) return {std::min(room, em * 5), em * 0.95};
        const QString w = o.value(QStringLiteral("w"));
        if ((w.isEmpty() || w == QLatin1String("*")) && doc->frameAt(position)->parentFrame()) return {room * 0.5, em * 0.95};  // (with its name beside it, in a cell)
        return {std::min(room, (w.isEmpty() || w == QLatin1String("*") ? 142 : compose::tree::points(w, 85)) * k), em * 0.95};
    }

    void drawObject(QPainter* pt, const QRectF& r, QTextDocument*, int position, const QTextFormat& format) override {
        seen.insert(position, r);
        const QString code = format.stringProperty(cp::kCode);
        const cp::Face f = cp::faceOf(format.toCharFormat(), m_p->m_sheet);
        const double k = m_p->k(), em = f.size * k;
        const QColor accent = m_p->m_sheet.accent, soft("#7b8794");
        pt->save();
        pt->setRenderHint(QPainter::Antialiasing);
        pt->setLayoutDirection(Qt::LeftToRight);  // (in a Hebrew paragraph the brackets of a formula would turn round)
        auto note = [&](const QString& words) {  // said on the page, and not printed
            QFont ui = m_p->font();
            ui.setPointSizeF(std::max(8.0, 9.0 * m_p->m_zoom));
            pt->setFont(ui);
            const double y = r.center().y(), w = QFontMetricsF(ui).horizontalAdvance(words) + 16;
            pt->setPen(QPen(soft, 1, Qt::DashLine));
            pt->drawLine(QPointF(r.left(), y), QPointF(r.center().x() - w / 2, y));
            pt->drawLine(QPointF(r.center().x() + w / 2, y), QPointF(r.right(), y));
            pt->setPen(soft);
            pt->drawText(r, Qt::AlignCenter | Qt::TextDontClip, words);
        };
        if (code.startsWith(QLatin1String("^["))) {
            pt->setFont(font(f, 0.62));
            pt->setPen(accent);
            pt->drawText(QPointF(r.left(), r.top() + em * 0.42), noteAt(position));
        } else if (code.startsWith(QLatin1String("$$"))) {
            double y = r.top() + em * 0.2;
            for (const auto& m : rows(code, f)) {
                const double s = std::min(1.0, r.width() / std::max(1.0, m->width * z())) * z();
                pt->save();
                pt->setPen(f.color);
                pt->translate(r.left() + (r.width() - m->width * s) / 2, y + m->ascent * z());
                pt->scale(s, s);
                m->draw(*pt, 0, 0);
                pt->restore();
                y += (m->ascent + m->descent) * z() + em * 0.35;
            }
        } else if (code.startsWith('$')) {
            const auto m = formula(code.mid(1).chopped(1), font(f));
            pt->setPen(f.color);
            pt->translate(r.left(), r.bottom());
            pt->scale(z(), z());
            m->draw(*pt, 0, 0);
        } else if (code.startsWith(QLatin1String("[["))) {
            pt->setFont(font(f));
            pt->setPen(f.color);
            pt->drawText(QPointF(r.left(), r.bottom()), clauseOf(code));
        } else if (code.startsWith(QLatin1String("!["))) {
            const QImage& img = picture(cp::pictureName(code));
            if (img.isNull()) {
                pt->fillRect(r, QColor("#f3f4f6"));
                pt->setPen(soft);
                pt->drawRect(r);
                pt->drawText(r, Qt::AlignCenter | Qt::TextWordWrap, QCoreApplication::translate("WritingPage", "This picture is missing"));
            } else {
                pt->setRenderHint(QPainter::SmoothPixmapTransform);
                pt->drawImage(r, img);
            }
        } else if (code.startsWith(QLatin1String("```"))) {
            const QString words = code.section('\n', 1);
            const double s = r.width() / std::max(1.0, drawing::size(words).width());
            pt->translate(r.topLeft());
            pt->scale(s, s);
            drawing::paint(*pt, words, QFont(m_p->m_sheet.headFamily));
        } else if (code == QLatin1String("---page---")) note(QCoreApplication::translate("WritingPage", "A new page begins here"));
        else if (code == QLatin1String("---")) pt->fillRect(QRectF(r.left(), r.center().y(), r.width(), std::max(1.0, 0.8 * k)), accent);
        else if (code.startsWith(QLatin1String("[columns"))) {
            const int n = code.mid(8).chopped(1).trimmed().toInt();
            note(n < 2 ? QCoreApplication::translate("WritingPage", "One column from here") : QCoreApplication::translate("WritingPage", "%n columns from here", nullptr, n));
        } else if (code.startsWith(QLatin1String("[space"))) {
            pt->setPen(QPen(QColor("#d5dae0"), 1, Qt::DotLine));
            pt->drawRect(r.adjusted(0.5, 0.5, -0.5, -0.5));
        } else if (code == QLatin1String("[toc]")) contents(pt, r, em);
        else field(pt, code, r, em);
        pt->restore();
    }

    QSizeF pictureSize(const QString& code, double room) {
        const double k = m_p->k(), most = (m_p->m_sheet.height - m_p->m_sheet.top - m_p->m_sheet.bottom) * 0.92 * k;
        const QString want = cp::pictureOpts(code).value(QStringLiteral("width"));
        QSizeF s(160, 90);
        double w = 0;
        if (code.startsWith(QLatin1String("!["))) {
            const QImage& img = picture(cp::pictureName(code));
            if (!img.isNull()) s = img.size();
            else return {std::min(room, 200 * k), 40 * k};
            const double dpi = img.dotsPerMeterX() > 1000 ? img.dotsPerMeterX() * 0.0254 : 150;
            w = s.width() / dpi * 72;
        } else {
            s = drawing::size(code.section('\n', 1));
            w = s.width() * 0.75;
        }
        if (!want.isEmpty()) w = compose::tree::points(want, w);
        w = std::clamp(w * k, 8.0, std::max(8.0, room));
        double h = w * s.height() / std::max(1.0, s.width());
        if (h > most) w *= most / h, h = most;
        return {w, h};
    }
    const QImage& picture(const QString& name) {
        auto it = m_images.find(name);
        if (it == m_images.end()) {
            QImage img;
            if (!name.contains('/') && !name.contains('\\') && !name.contains(':')) {
                QImageReader r(QDir(m_p->m_pictures).filePath(name));
                r.setAutoTransform(true);
                img = r.read();
            }
            it = m_images.insert(name, img);
        }
        return *it;
    }
    void forgetPictures() { m_images.clear(); }

private:
    WritingPage* m_p;
    QHash<QString, QImage> m_images;
    QHash<QString, std::shared_ptr<drawing::Formula>> m_formulas;

    double z() const { return m_p->k() / (m_p->viewport()->logicalDpiY() / 72.0); }  // (formulas are measured for the screen)
    QFont font(const cp::Face& f, double part = 1) const {
        QFont out(f.family);
        out.setPointSizeF(std::max(1.0, f.size * part * m_p->k() * 72 / m_p->viewport()->logicalDpiY()));
        out.setBold(f.bold);
        out.setItalic(f.italic);
        return out;
    }
    std::shared_ptr<drawing::Formula> formula(const QString& code, QFont f) {
        f.setPointSizeF(f.pointSizeF() / z());
        const QString key = f.key() + '|' + code;
        auto& m = m_formulas[key];
        if (!m) {
            if (m_formulas.size() > 400) {
                m_formulas.clear();
                return m_formulas[key] = drawing::Formula::parse(code, f, m_p->viewport());
            }
            m = drawing::Formula::parse(code, f, m_p->viewport());
        }
        return m;
    }
    QVector<std::shared_ptr<drawing::Formula>> rows(const QString& code, cp::Face f) {
        QVector<std::shared_ptr<drawing::Formula>> out;
        for (const QString& l : code.mid(2).chopped(2).split('\n', Qt::SkipEmptyParts)) out << formula(l, font(f, 1.12));
        return out;
    }
    QString noteAt(int position) const { return m_p->m_numbers.notes.value(position, QStringLiteral("1")); }
    QString clauseOf(const QString& code) const { return m_p->m_numbers.clauses.value(code.mid(2).chopped(2), QStringLiteral("?")); }

    void contents(QPainter* pt, const QRectF& r, double em) {
        const cp::Sheet& s = m_p->m_sheet;
        QFont f(s.family);
        f.setPointSizeF(s.size * m_p->k() * 72 / m_p->viewport()->logicalDpiY());
        double y = r.top();
        if (m_p->m_numbers.headings.isEmpty()) {
            pt->setPen(QColor("#7b8794"));
            pt->setFont(f);
            pt->drawText(r, Qt::AlignCenter | Qt::TextWordWrap, QCoreApplication::translate("WritingPage", "The table of contents: the headings of the document will be here"));
        }
        for (const auto& h : m_p->m_numbers.headings) {
            if (h.level > 2) continue;
            f.setBold(h.level == 1);
            pt->setFont(f);
            pt->setPen(QColor("#4a5563"));
            const double in = h.level == 1 ? 0 : em * 1.4;
            const QRectF at(s.rtl ? r.left() : r.left() + in, y, r.width() - in, em * 1.5);
            const QString words = (h.number.isEmpty() ? QString() : h.number + QStringLiteral(". ")) + h.text;
            pt->drawText(at, (s.rtl ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter | Qt::AlignAbsolute, QFontMetricsF(f).elidedText(words, Qt::ElideRight, at.width() - em * 3));
            const double wide = std::min(QFontMetricsF(f).horizontalAdvance(words), at.width() - em * 3), line = at.center().y() + em * 0.3;
            pt->setPen(QPen(QColor("#9aa4ae"), 1, Qt::DotLine));
            s.rtl ? pt->drawLine(QPointF(r.left() + em * 1.5, line), QPointF(at.right() - wide - em * 0.5, line)) : pt->drawLine(QPointF(at.left() + wide + em * 0.5, line), QPointF(r.right() - em * 1.5, line));
            y += em * 1.5;
        }
    }

    void field(QPainter* pt, const QString& code, const QRectF& r, double em) {
        const QString kind = code.mid(1).section(QRegularExpression(QStringLiteral("[ }]")), 0, 0);
        const Opts o = parseOpts(code.mid(1).chopped(1).section(' ', 1));
        const bool named = o.contains(QStringLiteral("name"));
        const QColor ink("#333333"), ground("#e8f1fd");
        pt->setPen(QPen(ink, std::max(1.0, 0.7 * m_p->k())));
        if (kind == QLatin1String("check")) {
            const double s = em * 0.8;
            pt->setBrush(ground);
            pt->drawRect(QRectF(r.center().x() - s / 2, r.bottom() - s * 0.88, s, s));
            return;
        }
        const QRectF b = r.adjusted(1, 0, -1, em * 0.12);
        if (named) pt->fillRect(b, ground);
        if (kind == QLatin1String("digits")) {
            const int n = std::clamp(o.value(QStringLiteral("n"), QStringLiteral("9")).toInt(), 1, 40);
            pt->drawRect(b);
            for (int i = 1; i < n; ++i) pt->drawLine(QPointF(b.left() + b.width() * i / n, b.top()), QPointF(b.left() + b.width() * i / n, b.bottom()));
            return;
        }
        if (kind != QLatin1String("cell")) pt->drawLine(b.bottomLeft(), b.bottomRight());
        if (named) {
            QFont f = m_p->font();
            f.setPointSizeF(std::max(6.0, em * 0.62 * 72 / m_p->viewport()->logicalDpiY()));
            pt->setFont(f);
            pt->setPen(QColor("#4b6a94"));
            pt->drawText(b, Qt::AlignCenter, QFontMetricsF(f).elidedText(o.value(QStringLiteral("name")), Qt::ElideRight, b.width()));
        }
    }
};

// ===================================================================== a red line under words that are not in the dictionary
class PageSpelling : public QSyntaxHighlighter {
public:
    using QSyntaxHighlighter::QSyntaxHighlighter;

protected:
    void highlightBlock(const QString& text) override {
        if (!SpellCheck::instance().available()) return;
        static const QRegularExpression word(QStringLiteral("[\\p{L}][\\p{L}\\p{M}\\x{05F3}\\x{05F4}'\"]*[\\p{L}\\p{M}]")), points(QStringLiteral("[\\x{0591}-\\x{05C7}]"));
        QTextCharFormat bad;
        bad.setUnderlineStyle(QTextCharFormat::SpellCheckUnderline);
        bad.setUnderlineColor(QColor(220, 0, 0));
        for (auto it = word.globalMatch(text); it.hasNext();) {
            const auto m = it.next();
            if (m.captured().contains(points) || SpellCheck::instance().isCorrect(m.captured())) continue;  // (words with vowels are not in the dictionaries)
            setFormat(int(m.capturedStart()), int(m.capturedLength()), bad);
        }
    }
};

// ===================================================================== the paper
WritingPage::WritingPage(QWidget* parent) : QTextEdit(parent) {
    setObjectName(QStringLiteral("writingPage"));
    setFrameShape(QFrame::NoFrame);
    setLayoutDirection(Qt::LeftToRight);
    dressDesk();
    viewport()->setAutoFillBackground(false);
    setLineWrapMode(QTextEdit::FixedPixelWidth);
    setCursorWidth(2);
    setAcceptRichText(true);
    setMouseTracking(true);
    viewport()->setMouseTracking(true);
    m_things = new Things(this);
    document()->documentLayout()->registerHandler(cp::kObject, m_things);
    new PageSpelling(document());
    setZoom(1);
    connect(document(), &QTextDocument::contentsChange, this, [this](int, int removed, int added) {
        if (removed == added && document()->revision() == m_counted) return;
        m_things->seen.clear();
        QTimer::singleShot(0, this, &WritingPage::recount);
    });
    connect(this, &QTextEdit::cursorPositionChanged, this, [this] {
        cleanTyping();
        emit looked();
    });
    connect(this, &QTextEdit::selectionChanged, this, [this] {
        viewport()->update();
        emit looked();
    });
    connect(this, &QTextEdit::currentCharFormatChanged, this, &WritingPage::looked);
}
WritingPage::~WritingPage() = default;

// the look of the program is not the look of the paper: only the desk under it goes with the theme
QString WritingPage::deskColour() {
    const QColor window = QApplication::palette().color(QPalette::Window);
    return window.lightness() < 100 ? window.darker(135).name() : window.darker(114).name();
}
void WritingPage::dressDesk() {
    const QString desk = deskColour();
    if (desk == property("desk").toString()) return;
    setProperty("desk", desk);
    setStyleSheet(QStringLiteral("QTextEdit#writingPage { color: #000000; background: %1; border: none; border-radius: 0px; selection-background-color: #b5d3f7; selection-color: #000000; }").arg(desk));
}

void WritingPage::changeEvent(QEvent* e) {
    QTextEdit::changeEvent(e);
    if (e->type() == QEvent::PaletteChange || e->type() == QEvent::ThemeChange || e->type() == QEvent::ApplicationPaletteChange) QTimer::singleShot(0, this, &WritingPage::dressDesk);
}

double WritingPage::k() const { return m_device.logicalDpiY() / 72.0; }

void WritingPage::load(const compose::Parts& parts, const QString& pictures) {
    m_pictures = pictures;
    m_things->forgetPictures();
    m_busy = true;
    m_sheet = cp::Sheet::of(parts);
    if (m_oneParagraph) m_sheet.top = m_sheet.bottom = m_sheet.left = m_sheet.right = 8, m_sheet.width = 360;
    setUndoRedoEnabled(false);
    cp::write(document(), parts);
    setUndoRedoEnabled(true);
    m_busy = false;
    m_counted = -1;
    recount();
    place();
    moveCursor(QTextCursor::Start);
    QTimer::singleShot(80, this, [this] {
        if (textCursor().position() == 0) verticalScrollBar()->setValue(0);
    });
}

void WritingPage::setZoom(double z) {
    z = std::clamp(z, 0.4, 5.0);
    const int dots = qRound(z * 96 / 0.0254);
    if (!m_device.isNull() && m_device.dotsPerMeterX() == dots) return;
    m_zoom = z;
    // the document is laid out for paper with so many dots to the inch
    QImage next(8, 8, QImage::Format_ARGB32_Premultiplied);
    next.setDotsPerMeterX(dots);
    next.setDotsPerMeterY(dots);
    const QTextCursor c = textCursor();
    const double was = m_device.isNull() || verticalScrollBar()->value() == 0 ? 0 : cursorRect(c).top();
    const bool top = verticalScrollBar()->value() == 0;
    m_device = next;
    document()->documentLayout()->setPaintDevice(&m_device);
    place();
    document()->markContentsDirty(0, document()->characterCount());
    if (was > 0 && was < viewport()->height()) verticalScrollBar()->setValue(verticalScrollBar()->value() + cursorRect(c).top() - int(was));
    if (top) verticalScrollBar()->setValue(0);
    emit zoomChanged(m_zoom);
}

void WritingPage::fitWidth() {
    m_fit = true;
    const double room = width() - verticalScrollBar()->sizeHint().width() - 24;
    setZoom(std::clamp(room / (m_sheet.width * 96 / 72), 0.5, 1.6));
    m_fit = true;
}

void WritingPage::place() {
    if (m_placing || m_device.isNull()) return;
    m_placing = true;
    const int paper = std::max(60, int(std::ceil(m_sheet.width * k())));
    const int room = width() - verticalScrollBar()->sizeHint().width();
    setHorizontalScrollBarPolicy(paper > room && !m_oneParagraph ? Qt::ScrollBarAsNeeded : Qt::ScrollBarAlwaysOff);
    const int side = m_oneParagraph ? 0 : std::max(0, (room - paper) / 2);
    setViewportMargins(side, m_oneParagraph ? 0 : 10, std::max(0, room - paper - side), 0);
    setLineWrapColumnOrWidth(m_oneParagraph ? room : paper);
    m_placing = false;
}

void WritingPage::resizeEvent(QResizeEvent* e) {
    QTextEdit::resizeEvent(e);
    place();
    // (when the window is first laid out it is very small, and the first line was scrolled to the top)
    if (textCursor().position() == 0) verticalScrollBar()->setValue(0);
}

void WritingPage::recount() {
    if (m_counted == document()->revision() || m_busy) return;
    m_counted = document()->revision();
    const int headings = int(m_numbers.headings.size());
    m_numbers = cp::number(document(), m_sheet);
    if (headings != m_numbers.headings.size())  // the table of contents is higher or lower now
        for (QTextBlock b = document()->begin(); b.isValid(); b = b.next())
            if (b.length() == 2 && codeAt(b.position()) == QLatin1String("[toc]")) document()->markContentsDirty(b.position(), 1);
    viewport()->update();
}

double WritingPage::roomAt(int position) const {
    double w = m_sheet.inner();
    if (m_oneParagraph) return std::max(50.0, lineWrapColumnOrWidth() - 16 * k());
    for (QTextFrame* f = document()->frameAt(position); f && f->parentFrame(); f = f->parentFrame()) {
        if (auto* t = qobject_cast<QTextTable*>(f)) {
            const QTextTableCell c = t->cellAt(position);
            const auto s = shares(t);
            double part = 0, all = 0;
            for (double v : s) all += v;
            for (int i = 0; i < c.columnSpan() && c.column() + i < s.size(); ++i) part += s[m_sheet.turned() ? t->columns() - 1 - c.column() - i : c.column() + i];
            w = w * part / std::max(0.01, all) - m_sheet.size * 0.8;
        } else w -= m_sheet.size * 1.4;
    }
    const QTextBlockFormat bf = document()->findBlock(position).blockFormat();
    return std::max(10.0, w - bf.indent() / 10.0) * k();
}

QPointF WritingPage::offset() const { return {double(horizontalScrollBar()->value()), double(verticalScrollBar()->value())}; }

QRectF WritingPage::lineEdges(const QTextBlock& b, int line) const {
    const QTextLayout* l = b.layout();
    if (!l || line >= l->lineCount()) return {};
    const QPointF origin = document()->documentLayout()->blockBoundingRect(b).topLeft();
    const QTextLine t = l->lineAt(line);
    return QRectF(origin + t.position(), QSizeF(t.width(), t.height()));
}

void WritingPage::setPageStarts(const QVector<QPair<int, int>>& at) {
    m_starts = at;
    viewport()->update();
}

void WritingPage::paintEvent(QPaintEvent* e) {
    const QPointF off = offset();
    if (deskColour() != property("desk").toString()) QTimer::singleShot(0, this, &WritingPage::dressDesk);  // (another theme was chosen; no event says so to a widget with a style of its own)
    {
        QPainter p(viewport());
        p.fillRect(e->rect(), Qt::white);
    }
    QTextEdit::paintEvent(e);
    QPainter p(viewport());
    p.setRenderHint(QPainter::Antialiasing);
    p.translate(-off);
    const QRectF shown = QRectF(e->rect()).translated(off);
    const auto* layout = document()->documentLayout();
    const double k = this->k(), dpi = viewport()->logicalDpiY();
    const bool rtl = m_sheet.rtl;
    auto font = [&](const cp::Face& f) {
        QFont out(f.family);
        out.setPointSizeF(std::max(1.0, f.size * k * 72 / dpi));
        out.setBold(true);
        return out;
    };
    // the signs of the items stand in their margin; "3." of a clause and "טבלה 2:" before the first word
    QTextBlock b = document()->findBlock(std::max(0, document()->documentLayout()->hitTest(QPointF(shown.center().x(), shown.top()), Qt::FuzzyHit)));
    for (int back = 0; back < 3 && b.previous().isValid(); ++back) b = b.previous();
    for (; b.isValid(); b = b.next()) {
        const QRectF box = layout->blockBoundingRect(b);
        if (box.top() > shown.bottom() + 40 && !QTextCursor(b).currentTable()) break;
        const auto it = m_numbers.markers.constFind(b.position());
        if (it == m_numbers.markers.constEnd() || box.bottom() < shown.top() - 40) continue;
        const QRectF line = lineEdges(b, 0);
        if (!line.isValid()) continue;
        const QString kind = b.blockFormat().stringProperty(cp::kKind);
        cp::Face face = b.length() > 1 && b.begin().fragment().isValid() ? cp::faceOf(b.begin().fragment().charFormat(), m_sheet) : cp::expected(b, m_sheet);
        face.italic = false;
        const double em = face.size * k, base = line.top() + b.layout()->lineAt(0).ascent();
        QString mark = *it;
        const QFont f = font(face);
        p.setFont(f);
        if (kind == QLatin1String("item")) {
            const bool bullet = mark == QLatin1String("-");
            if (bullet) mark = QString::fromUtf8(b.blockFormat().intProperty(cp::kLevel) % 2 ? "◦" : "•");
            p.setPen(m_sheet.accent);
            const double wide = QFontMetricsF(f).horizontalAdvance(mark);
            static const double widths[] = {2.3, 2.9, 3.5, 4.1};
            const int dots = int(mark.count('.'));
            double gap = em * (bullet ? 1.1 : m_sheet.clauses && mark[0].isDigit() ? widths[std::clamp(dots - 1, 0, 3)] : mark.size() > 2 ? 1.9 : 1.6);
            gap = std::max(gap, wide + em * 0.25);
            p.drawText(QPointF(b.blockFormat().layoutDirection() == Qt::RightToLeft ? line.right() + gap - wide : line.left() - gap, base), mark);
        } else {
            if (kind == QLatin1String("heading")) p.setPen(face.color);
            else p.setPen(QColor("#5b6875"));
            const double wide = QFontMetricsF(f).horizontalAdvance(mark);
            const QTextLine l0 = b.layout()->lineAt(0);
            const QRectF natural = l0.naturalTextRect().translated(line.topLeft() - l0.position());
            const bool right = b.blockFormat().layoutDirection() == Qt::RightToLeft;
            p.drawText(QPointF(right ? natural.right() + em * 0.35 : natural.left() - em * 0.35 - wide, base), mark);
        }
    }
    // the coloured side of a box
    std::function<void(QTextFrame*)> boxes = [&](QTextFrame* parent) {
        for (QTextFrame* f : parent->childFrames()) {
            const QString kind = f->frameFormat().stringProperty(cp::kBox);
            if (!kind.isEmpty() && kind != QLatin1String("frame")) {
                const QRectF r = layout->frameBoundingRect(f).marginsRemoved(QMarginsF(0, f->frameFormat().topMargin() / cp::unit() * k, 0, f->frameFormat().bottomMargin() / cp::unit() * k));
                p.fillRect(QRectF(rtl ? r.right() - 3 * k : r.left(), r.top(), 3 * k, r.height()), QColor(cp::boxColour(kind)));
            }
            if (!qobject_cast<QTextTable*>(f)) boxes(f);
        }
    };
    boxes(document()->rootFrame());
    // where the pages end, as they were made a moment ago
    QFont small = this->font();
    small.setPointSizeF(8.5);
    const double paper = m_sheet.width * k;
    for (const auto& [at, page] : std::as_const(m_starts)) {
        const QTextBlock start = document()->findBlock(at);
        if (!start.isValid() || codeAt(start.position()) == QLatin1String("---page---") || codeAt(start.previous().position()) == QLatin1String("---page---")) continue;
        const double y = layout->blockBoundingRect(start).top() - start.blockFormat().topMargin() / cp::unit() * k * 0.5 - 1;
        if (y < shown.top() - 20 || y > shown.bottom() + 20) continue;
        p.setPen(QPen(QColor("#9fb2c8"), 1, Qt::DashLine));
        const QString words = QCoreApplication::translate("WritingPage", "Page %1").arg(page);
        const double wide = QFontMetricsF(small).horizontalAdvance(words) + 14;
        p.drawLine(QPointF(rtl ? 0 : wide, y), QPointF(rtl ? paper - wide : paper, y));
        p.setFont(small);
        p.setPen(QColor("#6c7f95"));
        p.drawText(QRectF(rtl ? paper - wide : 0, y - 9, wide, 18), Qt::AlignCenter, words);
    }
    // an empty document says what to do
    if (document()->isEmpty() && !m_oneParagraph) {
        const QRectF line = lineEdges(document()->begin(), 0);
        QFont f(m_sheet.family);
        f.setPointSizeF(m_sheet.size * k * 72 / dpi);
        p.setFont(f);
        p.setPen(QColor("#98a2ae"));
        p.drawText(line, (rtl ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignAbsolute | Qt::AlignVCenter, QCoreApplication::translate("WritingPage", "Write here"));
    }
    // a picture that is selected has corners to pull
    const QTextCursor c = textCursor();
    if (c.selectionEnd() - c.selectionStart() == 1 && m_things->seen.contains(c.selectionStart())) {
        const QString code = codeAt(c.selectionStart());
        QRectF r = m_things->seen[c.selectionStart()];
        if (m_resizing >= 0) r = QRectF(m_resizeFrom.center().x() - m_resizeWidth / 2, m_resizeFrom.top(), m_resizeWidth, m_resizeFrom.height() * m_resizeWidth / m_resizeFrom.width());
        p.setPen(QPen(QColor("#2f6db5"), 2));
        p.setBrush(Qt::NoBrush);
        p.drawRect(r);
        if (code.startsWith(QLatin1String("![")) || code.startsWith(QLatin1String("```"))) {
            p.setBrush(Qt::white);
            for (const QPointF& q : {r.topLeft(), r.topRight(), r.bottomLeft(), r.bottomRight()}) p.drawRect(QRectF(q.x() - 5, q.y() - 5, 10, 10));
        }
    }
    if (m_draggingEdge) {
        p.setPen(QPen(QColor("#2f6db5"), 2, Qt::DashLine));
        p.drawLine(QPointF(m_edge.x, m_edge.rect.top()), QPointF(m_edge.x, m_edge.rect.bottom()));
    }
}

// ===================================================================== what is at the cursor
WritingPage::State WritingPage::state() const {
    State s;
    const QTextCursor c = textCursor();
    const QTextBlockFormat bf = c.blockFormat();
    const cp::Face f = cp::faceOf(currentCharFormat(), m_sheet);
    if (bf.stringProperty(cp::kKind) == QLatin1String("heading")) s.heading = bf.intProperty(cp::kLevel);
    if (bf.stringProperty(cp::kKind) == QLatin1String("item")) s.list = bf.stringProperty(cp::kMarker);
    s.family = f.family;
    s.size = f.size;
    s.bold = f.bold;
    s.italic = f.italic;
    s.underline = f.underline;
    s.align = cp::sideOf(bf, m_sheet.rtl);
    if (QTextTable* t = c.currentTable()) s.table = true, s.headRow = t->format().headerRowCount() > 0;
    return s;
}

QTextTable* WritingPage::table() const { return textCursor().currentTable(); }

QVector<QTextBlock> WritingPage::chosen() const {
    QVector<QTextBlock> out;
    const QTextCursor c = textCursor();
    if (QTextTable* t = c.currentTable(); t && c.hasComplexSelection()) {
        int r, nr, col, nc;
        c.selectedTableCells(&r, &nr, &col, &nc);
        for (int i = r; i < r + nr; ++i)
            for (int j = col; j < col + nc; ++j) {
                const QTextTableCell cell = t->cellAt(i, j);
                if (cell.row() != i || cell.column() != j) continue;
                for (auto it = cell.begin(); !it.atEnd(); ++it)
                    if (it.currentBlock().isValid()) out << it.currentBlock();
            }
        return out;
    }
    const int end = std::max(c.selectionStart(), c.selectionEnd() - 1);
    for (QTextBlock b = document()->findBlock(c.selectionStart()); b.isValid() && b.position() <= end; b = b.next()) out << b;
    return out;
}

QString WritingPage::codeAt(int position) const {
    if (position < 0 || position >= document()->characterCount() || document()->characterAt(position) != kThing) return {};
    QTextCursor c(document());
    c.setPosition(position + 1);
    const QTextCharFormat f = c.charFormat();
    return f.objectType() == cp::kObject ? f.stringProperty(cp::kCode) : QString();
}

int WritingPage::thingAt(const QPoint& p) const {
    const QPointF at = QPointF(p) + offset();
    for (auto it = m_things->seen.constBegin(); it != m_things->seen.constEnd(); ++it)
        if (it.value().adjusted(-1, -1, 1, 3).contains(at) && !codeAt(it.key()).isEmpty()) return it.key();
    return -1;
}

void WritingPage::cleanTyping() {
    const QTextCharFormat f = currentCharFormat();
    const bool strange = f.objectType() != 0 || f.hasProperty(cp::kCode) || f.hasProperty(cp::kCell) || f.hasProperty(QTextFormat::BackgroundBrush) || f.isAnchor();
    if (!strange || textCursor().hasSelection()) return;
    cp::Face face = cp::faceOf(f, m_sheet);
    if (f.isAnchor()) {
        // inside a link its words are written on; at its end they are not
        QTextCursor next = textCursor();
        if (!next.atBlockEnd()) {
            next.movePosition(QTextCursor::NextCharacter);
            if (next.charFormat().anchorHref() == f.anchorHref()) return;
        }
        face.color = cp::expected(textCursor().block(), m_sheet).color;
        face.underline = false;
    }
    setCurrentCharFormat(cp::letters(face, m_sheet));
}

// ===================================================================== words
void WritingPage::mergeLook(const QTextCharFormat& f) {
    setFocus();
    QTextCursor c = textCursor();
    if (!c.hasSelection()) {  // a word that the cursor is in, as in other programs
        QTextCursor w = c;
        w.select(QTextCursor::WordUnderCursor);
        if (w.hasSelection() && c.position() > w.selectionStart() && c.position() < w.selectionEnd() && w.selectedText()[0].isLetterOrNumber()) {
            w.beginEditBlock();
            w.mergeCharFormat(f);
            lineHeights(w);
            w.endEditBlock();
        }
        QTextCharFormat now = currentCharFormat();
        now.merge(f);
        setCurrentCharFormat(now);
        if (c.block().length() == 1) setLetters(c, c.block(), cp::letters(cp::faceOf(now, m_sheet), m_sheet)), setCurrentCharFormat(now);
        emit looked();
        return;
    }
    c.beginEditBlock();
    c.mergeCharFormat(f);
    for (const QTextBlock& b : chosen())
        if (b.length() == 1) {
            QTextCharFormat own = cp::letters(cp::faceOf(b.charFormat(), m_sheet), m_sheet);
            own.merge(f);
            setLetters(c, b, own);
        }
    lineHeights(c);
    c.endEditBlock();
    emit looked();
}

// a line is as high as its letters need, and small letters stand closer
void WritingPage::lineHeights(QTextCursor& c) {
    const int from = c.selectionStart(), to = std::max(from, c.selectionEnd() - 1);
    for (QTextBlock b = document()->findBlock(from); b.isValid() && b.position() <= to; b = b.next()) {
        double size = 0;
        for (auto it = b.begin(); !it.atEnd(); ++it) size = std::max(size, cp::faceOf(it.fragment().charFormat(), m_sheet).size);
        QTextBlockFormat f = b.blockFormat();
        if (size <= 0 || f.lineHeightType() != QTextBlockFormat::MinimumHeight) continue;
        const bool head = f.stringProperty(cp::kKind) == QLatin1String("heading"), cell = QTextCursor(b).currentTable();
        const QString own = parseOpts(f.stringProperty(cp::kOpts)).value(QStringLiteral("leading"));
        const double leading = own.toDouble() > 0 ? own.toDouble() : head ? 1.25 : cell ? 1.28 : m_sheet.leading, high = size * leading * cp::unit();
        if (std::abs(high - f.lineHeight()) < 0.1) continue;
        f.setLineHeight(high, QTextBlockFormat::MinimumHeight);
        QTextCursor(b).setBlockFormat(f);
    }
}

void WritingPage::setBold(bool on) {
    QTextCharFormat f;
    f.setFontWeight(on ? QFont::Bold : QFont::Normal);
    mergeLook(f);
}
void WritingPage::setItalic(bool on) {
    QTextCharFormat f;
    f.setFontItalic(on);
    mergeLook(f);
}
void WritingPage::setUnderlined(bool on) {
    QTextCharFormat f;
    f.setFontUnderline(on);
    mergeLook(f);
}
void WritingPage::setFamily(const QString& name) {
    QTextCharFormat f;
    f.setFontFamilies({name});
    mergeLook(f);
}
void WritingPage::setSize(double points) {
    QTextCharFormat f;
    f.setFontPointSize(std::clamp(points, 4.0, 200.0));
    mergeLook(f);
}
void WritingPage::setInk(const QColor& c) {
    QTextCharFormat f;
    f.setForeground(c);
    mergeLook(f);
}

void WritingPage::clearLook() {
    QTextCursor c = textCursor();
    c.beginEditBlock();
    const int from = c.selectionStart(), to = c.selectionEnd();
    for (const QTextBlock& b : chosen()) {
        const QTextCharFormat plainOnes = cp::letters(cp::expected(b, m_sheet), m_sheet);
        struct Part {
            int at, n;
            QTextCharFormat f;
        };
        QVector<Part> parts;
        for (auto it = b.begin(); !it.atEnd(); ++it) {
            const QTextFragment x = it.fragment();
            const int a = std::max(x.position(), from), e = from == to ? x.position() + x.length() : std::min(x.position() + x.length(), to);
            if (a < e) parts << Part{a, e - a, x.charFormat().objectType() == cp::kObject ? cp::object(x.charFormat().stringProperty(cp::kCode), plainOnes) : plainOnes};
        }
        for (const Part& x : std::as_const(parts)) {
            QTextCursor q(document());
            q.setPosition(x.at);
            q.setPosition(x.at + x.n, QTextCursor::KeepAnchor);
            q.setCharFormat(x.f);
        }
        if (b.length() == 1) setLetters(c, b, plainOnes);
    }
    lineHeights(c);
    c.endEditBlock();
    if (from == to) setCurrentCharFormat(cp::letters(cp::expected(c.block(), m_sheet), m_sheet));
    emit looked();
}

// ===================================================================== paragraphs
QTextBlockFormat WritingPage::plain(const QTextBlock& b) const {
    if (QTextCursor(b).currentTable()) return cp::cellParagraph(m_sheet, cp::expected(b, m_sheet).size, 's');
    return cp::paragraph(m_sheet);
}

bool WritingPage::headedAt(int position) const {
    if (!m_sheet.clauses) return false;
    for (QTextBlock b = document()->findBlock(position); b.isValid(); b = b.previous())
        if (b.blockFormat().stringProperty(cp::kKind) == QLatin1String("heading") && b.blockFormat().intProperty(cp::kLevel) == 1) return true;
    return false;
}

void WritingPage::setLetters(QTextCursor& c, const QTextBlock& b, const QTextCharFormat& f) {
    Q_UNUSED(c);
    QTextCursor q(b);
    if (QTextTable* t = q.currentTable()) {
        QTextTableCell cell = t->cellAt(b.position());
        if (cell.firstPosition() == b.position()) {  // (the format of the cell is the format of its first letter)
            QTextCharFormat cf = cell.format();
            for (int p : {int(QTextFormat::FontFamilies), int(QTextFormat::FontPointSize), int(QTextFormat::FontWeight), int(QTextFormat::FontItalic), int(QTextFormat::TextUnderlineStyle), int(QTextFormat::FontUnderline), int(QTextFormat::ForegroundBrush)}) cf.clearProperty(p);
            cf.merge(f);
            if (cf != cell.format()) cell.setFormat(cf);
            return;
        }
    }
    q.setBlockCharFormat(f);
}

// words that were as all the words of a paragraph of one kind are now as those of another; what was changed in them stays
void WritingPage::restyle(QTextCursor& c, QTextBlock b, const cp::Face& was, const cp::Face& now) {
    auto turned = [&](cp::Face f) {
        if (f.family == was.family) f.family = now.family;
        if (std::abs(f.size - was.size) < 0.02) f.size = now.size;
        if (f.color == was.color) f.color = now.color;
        if (f.bold == was.bold) f.bold = now.bold;
        if (f.italic == was.italic) f.italic = now.italic;
        return f;
    };
    struct Part {
        int at, n;
        QTextCharFormat f;
    };
    QVector<Part> parts;
    for (auto it = b.begin(); !it.atEnd(); ++it) {
        const QTextFragment x = it.fragment();
        const QTextCharFormat cf = x.charFormat();
        QTextCharFormat next = cp::letters(turned(cp::faceOf(cf, m_sheet)), m_sheet);
        if (cf.objectType() == cp::kObject) next = cp::object(cf.stringProperty(cp::kCode), next);
        if (cf.isAnchor()) next.setAnchor(true), next.setAnchorHref(cf.anchorHref()), next.setForeground(m_sheet.accent);
        if (next != cf) parts << Part{x.position(), x.length(), next};
    }
    const QTextCharFormat first = cp::letters(turned(cp::faceOf(b.charFormat(), m_sheet)), m_sheet);
    for (const Part& x : std::as_const(parts)) {
        QTextCursor q(document());
        q.setPosition(x.at);
        q.setPosition(x.at + x.n, QTextCursor::KeepAnchor);
        q.setCharFormat(x.f);
    }
    setLetters(c, b, first);
}

void WritingPage::shape(QTextCursor& c, QTextBlock b, QTextBlockFormat f) {
    const int at = b.position();
    const cp::Face was = cp::expected(b, m_sheet);
    const QTextBlockFormat old = b.blockFormat();
    const char side = cp::sideOf(old, m_sheet.rtl);
    const bool wasHead = old.stringProperty(cp::kKind) == QLatin1String("heading"), isHead = f.stringProperty(cp::kKind) == QLatin1String("heading");
    if (side != (wasHead && m_sheet.headCentre ? 'c' : wasHead ? 's' : m_sheet.justify ? 'j' : 's') && !(isHead && side == 'j') && old.stringProperty(cp::kKind) != QLatin1String("caption")) f.setAlignment(cp::side(side, m_sheet.rtl));
    f.setLayoutDirection(old.layoutDirection());
    if (old.hasProperty(cp::kId)) f.setProperty(cp::kId, old.property(cp::kId));
    QTextCursor(b).setBlockFormat(f);
    b = document()->findBlock(at);
    restyle(c, b, was, cp::expected(b, m_sheet));
}

void WritingPage::setHeading(int level) {
    setFocus();
    QTextCursor c = textCursor();
    c.beginEditBlock();
    for (const QTextBlock& b : chosen()) {
        if (QTextCursor(b).currentTable() || (b.length() == 2 && cp::standsAlone(codeAt(b.position())))) continue;
        if (b.length() == 1 && chosen().size() > 1) continue;
        shape(c, b, level > 0 ? cp::heading(m_sheet, level) : cp::paragraph(m_sheet));
    }
    c.endEditBlock();
    setTextCursor(c);
    if (!c.hasSelection() && c.block().length() == 1) setCurrentCharFormat(c.blockCharFormat()), cleanTyping();
    emit looked();
}

// items after one that is an item no more go on with their numbers
void WritingPage::keepCounting(QTextCursor& c, const QTextBlock& after) {
    Q_UNUSED(c);
    const QTextBlock n = after.next();
    if (!n.isValid()) return;
    QTextBlockFormat f = n.blockFormat();
    const QString mark = f.stringProperty(cp::kMarker);
    if (f.stringProperty(cp::kKind) != QLatin1String("item") || mark == QLatin1String("-") || f.intProperty(cp::kStart) != 0) return;
    if (f.intProperty(cp::kLevel) > 0) return;
    f.setProperty(cp::kStart, -1);
    QTextCursor(n).setBlockFormat(f);
}

void WritingPage::toggleList(const QString& marker) {
    setFocus();
    QTextCursor c = textCursor();
    QVector<QTextBlock> blocks = chosen();
    if (blocks.size() > 1) blocks.erase(std::remove_if(blocks.begin(), blocks.end(), [](const QTextBlock& b) { return b.length() == 1; }), blocks.end());
    blocks.erase(std::remove_if(blocks.begin(), blocks.end(), [this](const QTextBlock& b) { return b.length() == 2 && cp::standsAlone(codeAt(b.position())); }), blocks.end());
    if (blocks.isEmpty()) return;
    const bool off = std::all_of(blocks.begin(), blocks.end(), [&](const QTextBlock& b) { return b.blockFormat().stringProperty(cp::kMarker) == marker; });
    c.beginEditBlock();
    for (const QTextBlock& b : std::as_const(blocks)) {
        const int at = b.position(), level = b.blockFormat().stringProperty(cp::kKind) == QLatin1String("item") ? b.blockFormat().intProperty(cp::kLevel) : 0;
        shape(c, b, off ? plain(b) : cp::item(m_sheet, marker, level, headedAt(at)));
    }
    if (off) keepCounting(c, document()->findBlock(blocks.last().position()));
    c.endEditBlock();
    setTextCursor(c);
    cleanTyping();
    emit looked();
}

void WritingPage::moveItem(int inside) {
    QTextCursor c = textCursor();
    c.beginEditBlock();
    for (const QTextBlock& b : chosen()) {
        const QTextBlockFormat f = b.blockFormat();
        if (f.stringProperty(cp::kKind) != QLatin1String("item")) continue;
        const int now = f.intProperty(cp::kLevel);
        const QTextBlock above = b.previous();
        const int most = above.isValid() && above.blockFormat().stringProperty(cp::kKind) == QLatin1String("item") ? above.blockFormat().intProperty(cp::kLevel) + 1 : 0;
        const int next = std::clamp(now + inside, 0, std::min(3, inside > 0 ? most : 3));
        if (next == now) continue;
        // the kind of the items that are there already
        QString marker = f.stringProperty(cp::kMarker);
        for (QTextBlock x = above; x.isValid() && x.blockFormat().stringProperty(cp::kKind) == QLatin1String("item"); x = x.previous()) {
            const int level = x.blockFormat().intProperty(cp::kLevel);
            if (level < next) break;
            if (level == next) {
                marker = x.blockFormat().stringProperty(cp::kMarker);
                break;
            }
        }
        shape(c, b, cp::item(m_sheet, marker, next, headedAt(b.position())));
    }
    c.endEditBlock();
    emit looked();
}

void WritingPage::setSide(char align) {
    setFocus();
    QTextCursor c = textCursor();
    c.beginEditBlock();
    for (const QTextBlock& b : chosen()) {
        QTextBlockFormat f = b.blockFormat();
        f.setAlignment(cp::side(align, m_sheet.rtl));
        QTextCursor(b).setBlockFormat(f);
    }
    c.endEditBlock();
    emit looked();
}

void WritingPage::direct(QTextBlock b, QTextCursor& c) {
    Q_UNUSED(c);
    const Qt::LayoutDirection want = cp::fromRight(b.text(), m_sheet.rtl) ? Qt::RightToLeft : Qt::LeftToRight;
    QTextBlockFormat f = b.blockFormat();
    if (f.layoutDirection() == want) return;
    f.setLayoutDirection(want);
    QTextCursor(b).setBlockFormat(f);
}

void WritingPage::typed() {
    QTextCursor c = textCursor();
    const QTextBlock b = c.block();
    const Qt::LayoutDirection want = cp::fromRight(b.text(), m_sheet.rtl) ? Qt::RightToLeft : Qt::LeftToRight;
    if (b.blockFormat().layoutDirection() == want) return;
    c.joinPreviousEditBlock();
    direct(b, c);
    c.endEditBlock();
}

// ===================================================================== keys
// "1. ", "א. ", "- " at the beginning of a paragraph begin a list
bool WritingPage::autoItem(bool enter) {
    const QTextCursor now = textCursor();
    const QTextBlock b = now.block();
    if (!b.blockFormat().stringProperty(cp::kKind).isEmpty() || now.hasSelection()) return false;
    static const QRegularExpression mark(QStringLiteral("^\\s*(?:(\\d{1,3}|[\\x{05D0}-\\x{05EA}]{1,3}|[aA])([.)])|\\((\\d{1,3})\\)|([-*•]))"));
    const QString text = b.text(), before = enter ? text : text.left(now.positionInBlock());
    const auto m = mark.match(before);
    if (!m.hasMatch()) return false;
    const QString rest = before.mid(m.capturedLength());
    if (enter ? rest.trimmed().isEmpty() || rest[0].isSpace() || rest[0].isDigit() || !m.captured(4).isEmpty() : rest != QLatin1String(" ")) return false;
    QString kind = QStringLiteral("-");
    int n = 1;
    if (m.captured(4).isEmpty()) {
        const QString what = m.captured(1).isEmpty() ? m.captured(3) : m.captured(1);
        if (what[0].isDigit()) n = what.toInt(), kind = QStringLiteral("1");
        else if (what.compare(QLatin1String("a"), Qt::CaseInsensitive) == 0) kind = what;
        else {
            kind = QString(QChar(0x05D0));
            n = 0;
            for (int i = 1; i < 60 && n == 0; ++i)
                if (compose::hebrewNumber(i) == what) n = i;
            if (n == 0) return false;
        }
        kind = m.captured(1).isEmpty() ? '(' + kind + ')' : kind + m.captured(2);
    }
    // "25. " may be a date, and "ב. כהן" a name: only the first of a list, or the next one
    int last = 0;
    bool next = false;
    for (QTextBlock x = b.previous(); x.isValid(); x = x.previous()) {
        const QTextBlockFormat f = x.blockFormat();
        if (f.stringProperty(cp::kKind) == QLatin1String("item") && f.stringProperty(cp::kMarker) == kind && f.intProperty(cp::kLevel) == 0) {
            const QString shown = m_numbers.markers.value(x.position());
            static const QRegularExpression digits(QStringLiteral("\\d+"));
            if (kind.contains('1')) last = digits.match(shown).captured().toInt();
            else
                for (int i = 1; i < 60; ++i)
                    if (shown.contains(compose::hebrewNumber(i))) last = i;
            next = x == b.previous();
            break;
        }
        if (f.stringProperty(cp::kKind) == QLatin1String("heading")) break;
    }
    if (kind != QLatin1String("-") && n != 1 && n != last + 1) return false;
    QTextCursor c = textCursor();
    c.beginEditBlock();
    QTextCursor q(b);
    q.setPosition(b.position() + int(m.capturedLength()) + (enter ? 0 : 1), QTextCursor::KeepAnchor);
    q.removeSelectedText();
    QTextBlockFormat f = cp::item(m_sheet, kind, 0, headedAt(b.position()));
    if (kind != QLatin1String("-") && !(m_sheet.clauses && kind.contains('1'))) {
        const int itself = next ? last + 1 : 1;
        if (n != itself) f.setProperty(cp::kStart, n == last + 1 ? -1 : n);
    }
    shape(c, document()->findBlock(b.position()), f);
    c.endEditBlock();
    recount();
    return true;
}

bool WritingPage::enter() {
    QTextCursor c = textCursor();
    if (autoItem(true)) c = textCursor();
    const QTextBlock b = c.block();
    const QTextBlockFormat bf = b.blockFormat();
    const QString kind = bf.stringProperty(cp::kKind);
    const bool cell = c.currentTable();
    if (kind == QLatin1String("item") && b.length() == 1 && !c.hasSelection()) {  // an empty item: the list is over
        if (bf.intProperty(cp::kLevel) > 0) {
            moveItem(-1);
            return true;
        }
        c.beginEditBlock();
        shape(c, b, plain(b));
        keepCounting(c, document()->findBlock(c.position()));
        c.endEditBlock();
        setTextCursor(c);
        cleanTyping();
        return true;
    }
    c.beginEditBlock();
    if (c.hasSelection()) c.removeSelectedText();
    const bool atStart = c.atBlockStart() && c.block().length() > 1, atEnd = c.atBlockEnd();
    QTextBlockFormat next = c.blockFormat();
    const bool alone = !codeAt(c.block().position()).isEmpty() && cp::standsAlone(codeAt(c.block().position()));
    for (int p : {int(cp::kId), int(cp::kStart), int(cp::kOpts)}) next.clearProperty(p);
    if (kind == QLatin1String("heading") || kind == QLatin1String("caption") || kind == QLatin1String("title") || alone) {
        const bool ordinary = atEnd || (alone && !atStart);
        if (atStart && !cell) {  // an empty line above it
            const QTextBlockFormat own = c.blockFormat();
            const QTextCharFormat letters = c.blockCharFormat();
            c.insertBlock(own, letters);
            QTextCursor up(c.block().previous());
            up.setBlockFormat(cp::paragraph(m_sheet));
            up.setBlockCharFormat(cp::letters(cp::expected(up.block(), m_sheet), m_sheet));
        } else if (ordinary) {
            c.insertBlock(plain(b));
            const QTextCharFormat own = cp::letters(cp::expected(c.block(), m_sheet), m_sheet);
            c.setBlockCharFormat(own);
            c.setCharFormat(own);
        } else c.insertBlock(next);
    } else {
        const QTextCharFormat own = cp::letters(cp::faceOf(currentCharFormat(), m_sheet), m_sheet);
        c.insertBlock(next, own);
    }
    c.endEditBlock();
    setTextCursor(c);
    cleanTyping();
    ensureCursorVisible();
    return true;
}

bool WritingPage::backspace() {
    QTextCursor c = textCursor();
    if (c.hasSelection() || !c.atBlockStart()) return false;
    const QTextBlock b = c.block();
    const QTextBlockFormat bf = b.blockFormat();
    if (bf.stringProperty(cp::kKind) == QLatin1String("item")) {  // the number goes, the words stay
        c.beginEditBlock();
        shape(c, b, plain(b));
        keepCounting(c, document()->findBlock(c.position()));
        c.endEditBlock();
        setTextCursor(c);
        cleanTyping();
        emit looked();
        return true;
    }
    const QTextBlock above = b.previous();
    if (!above.isValid() || QTextCursor(above).currentFrame() != c.currentFrame()) {
        if (QTextTable* t = QTextCursor(above).currentTable(); above.isValid() && t && !c.currentTable()) {  // the table above is selected, not eaten
            QTextCursor q = t->lastCursorPosition();
            setTextCursor(q);
            return true;
        }
        // an empty box goes away
        if (QTextFrame* f = c.currentFrame(); f && !f->frameFormat().stringProperty(cp::kBox).isEmpty() && f->firstPosition() == b.position() && f->lastPosition() == b.position()) {
            QTextCursor q(document());
            q.setPosition(f->firstPosition() - 1);
            q.setPosition(f->lastPosition() + 1, QTextCursor::KeepAnchor);
            q.removeSelectedText();
            setTextCursor(q);
            return true;
        }
        return false;
    }
    if (!codeAt(above.position()).isEmpty() && cp::standsAlone(codeAt(above.position()))) {
        // a picture above: first it is selected, and another press deletes it
        c.beginEditBlock();
        if (b.length() == 1 && b.next().isValid()) c.deletePreviousChar();
        c.endEditBlock();
        QTextCursor q(document());
        q.setPosition(above.position());
        q.setPosition(above.position() + 1, QTextCursor::KeepAnchor);
        setTextCursor(q);
        return true;
    }
    return false;
}

bool WritingPage::forwardDelete() {
    QTextCursor c = textCursor();
    if (c.hasSelection() || !c.atBlockEnd()) return false;
    const QTextBlock n = c.block().next();
    if (!n.isValid() || QTextCursor(n).currentFrame() != c.currentFrame()) return false;
    if (codeAt(n.position()).isEmpty() || !cp::standsAlone(codeAt(n.position()))) return false;
    QTextCursor q(document());
    q.setPosition(n.position());
    q.setPosition(n.position() + 1, QTextCursor::KeepAnchor);
    setTextCursor(q);
    return true;
}

bool WritingPage::tab(bool back) {
    QTextCursor c = textCursor();
    if (QTextTable* t = c.currentTable()) {
        const QTextTableCell now = t->cellAt(c);
        int r = now.row(), col = cp::logicalColumn(t, m_sheet, now.column(), now.columnSpan());
        QTextTableCell next;
        for (;;) {
            col += back ? -1 : 1;
            if (col >= t->columns()) ++r, col = 0;
            if (col < 0) --r, col = t->columns() - 1;
            if (r < 0) return true;
            if (r >= t->rows()) {  // after the last cell: another row
                addRow(true);
                return true;
            }
            next = t->cellAt(r, m_sheet.turned() ? t->columns() - 1 - col : col);
            if (next.row() == r && next.firstPosition() != now.firstPosition()) break;
        }
        QTextCursor q = next.firstCursorPosition();
        q.setPosition(next.lastPosition(), QTextCursor::KeepAnchor);
        setTextCursor(q);
        cleanTyping();
        return true;
    }
    if (c.blockFormat().stringProperty(cp::kKind) == QLatin1String("item")) {
        moveItem(back ? -1 : 1);
        return true;
    }
    if (back) return false;
    if (c.hasSelection()) return true;
    if (c.atBlockStart() && c.block().length() > 1) {  // the first line begins a little inside
        QTextBlockFormat f = c.blockFormat();
        Opts o = parseOpts(f.stringProperty(cp::kOpts));
        const bool on = o.contains(QStringLiteral("indent"));
        if (on) o.remove(QStringLiteral("indent"));
        else o.insert(QStringLiteral("indent"), QStringLiteral("8mm"));
        f.setTextIndent(on ? m_sheet.indent * cp::unit() : compose::tree::points(QStringLiteral("8mm")) * cp::unit());
        o.isEmpty() ? f.clearProperty(cp::kOpts) : f.setProperty(cp::kOpts, cp::optsText(o));
        c.setBlockFormat(f);
        return true;
    }
    c.insertText(QString(6, QChar(0x00A0)));
    return true;
}

void WritingPage::keyPressEvent(QKeyEvent* e) {
    if (m_preview) previewTable(0, 0);
    const Qt::KeyboardModifiers mods = e->modifiers() & ~Qt::KeypadModifier;
    const bool enterKey = e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter;
    if (enterKey && mods == Qt::NoModifier) {
        if (m_oneParagraph) return textCursor().insertText(QString(kNewLine));
        if (enter()) return;
    }
    if (e->key() == Qt::Key_Backspace && mods == Qt::NoModifier && backspace()) return;
    if (e->key() == Qt::Key_Delete && mods == Qt::NoModifier && forwardDelete()) return;
    if ((e->key() == Qt::Key_Tab && mods == Qt::NoModifier) || e->key() == Qt::Key_Backtab) {
        if (tab(e->key() == Qt::Key_Backtab)) return;
    }
    // (typing over a picture that stands by itself, or beside it: a paragraph after it)
    const QString words = e->text();
    const bool letter = !words.isEmpty() && words[0].isPrint() && !(mods & (Qt::ControlModifier | Qt::AltModifier));
    if (letter && !textCursor().hasSelection() && textCursor().block().length() == 2) {
        const int at = textCursor().block().position();
        if (const QString code = codeAt(at); !code.isEmpty() && cp::standsAlone(code)) enter();
    }
    // (Ctrl+Z takes back some words, not everything since the last click: a sign or a space after a while begins a new step)
    static const QString ends = QStringLiteral(".,:;?!");
    if (letter && words.size() == 1 && (ends.contains(words[0]) || (words[0] == ' ' && ++m_words % 3 == 0)) && !textCursor().hasSelection() && !overwriteMode()) {
        const QTextCharFormat now = currentCharFormat();
        QTextCursor c = textCursor();
        c.beginEditBlock();
        c.insertText(words, now);
        c.endEditBlock();
        setTextCursor(c);
        setCurrentCharFormat(now);
        ensureCursorVisible();
    } else QTextEdit::keyPressEvent(e);
    if (letter) {
        typed();
        if (words == QLatin1String(" ") && autoItem(false)) cleanTyping(), emit looked();
    }
}

void WritingPage::inputMethodEvent(QInputMethodEvent* e) {
    QTextEdit::inputMethodEvent(e);
    if (!e->commitString().isEmpty()) typed();
}

// ===================================================================== things in the text
void WritingPage::insertWords(const QString& s) {
    setFocus();
    QTextCursor c = textCursor();
    c.insertText(s, cp::letters(cp::faceOf(currentCharFormat(), m_sheet), m_sheet));
    setTextCursor(c);
    typed();
}

void WritingPage::insertThing(const QString& code) {
    setFocus();
    QTextCursor c = textCursor();
    if (c.hasSelection()) c.setPosition(c.selectionEnd());
    const QTextCharFormat f = cp::letters(cp::faceOf(currentCharFormat(), m_sheet), m_sheet);
    c.insertText(QString(kThing), cp::object(code, f));
    setTextCursor(c);
    setCurrentCharFormat(f);
}

// there is always a paragraph after a picture or a table, to go on writing in
void WritingPage::afterPart(QTextCursor& c) {
    QTextBlock b = c.block();
    if (b.length() == 1 && b.blockFormat().stringProperty(cp::kKind).isEmpty()) return;
    const QTextBlock n = b.next();
    if (n.isValid() && QTextCursor(n).currentFrame() == c.currentFrame()) {
        c.setPosition(n.position());
        return;
    }
    c.movePosition(QTextCursor::EndOfBlock);
    c.insertBlock(cp::paragraph(m_sheet));
    const QTextCharFormat own = cp::letters(cp::expected(c.block(), m_sheet), m_sheet);
    c.setBlockCharFormat(own);
    c.setCharFormat(own);
}

void WritingPage::insertPart(const QString& markup) {
    setFocus();
    QTextCursor c = textCursor();
    c.beginEditBlock();
    if (c.hasSelection()) c.setPosition(c.selectionEnd());
    if (QTextTable* t = c.currentTable()) c.setPosition(t->lastPosition() + 1);  // not in a cell: after the table
    cp::insert(c, markup, m_sheet);
    afterPart(c);
    c.endEditBlock();
    setTextCursor(c);
    recount();
    ensureCursorVisible();
}

void WritingPage::setCode(int position, const QString& code) {
    if (codeAt(position).isEmpty()) return;
    QTextCursor c(document());
    c.setPosition(position);
    c.setPosition(position + 1, QTextCursor::KeepAnchor);
    c.setCharFormat(cp::object(code, cp::letters(cp::faceOf(c.charFormat(), m_sheet), m_sheet)));
    m_things->seen.clear();
    document()->markContentsDirty(position, 1);
    viewport()->update();
}

void WritingPage::nameUnder(int position) {
    QTextBlock b = document()->findBlock(position);
    if (const QTextBlock n = b.next(); n.isValid() && n.blockFormat().stringProperty(cp::kKind) == QLatin1String("caption")) {
        setTextCursor(QTextCursor(n));
        moveCursor(QTextCursor::EndOfBlock);
        return;
    }
    QTextCursor c(b);
    c.beginEditBlock();
    c.movePosition(QTextCursor::EndOfBlock);
    c.insertBlock(cp::caption(m_sheet, false));
    const QTextCharFormat own = cp::letters(cp::expected(c.block(), m_sheet), m_sheet);
    c.setBlockCharFormat(own);
    c.endEditBlock();
    setTextCursor(c);
    setCurrentCharFormat(own);
    recount();
}

void WritingPage::setLink(const QString& address, const QString& words) {
    QTextCursor c = textCursor();
    QTextCharFormat f = cp::letters(cp::faceOf(currentCharFormat(), m_sheet), m_sheet);
    f.setAnchor(true);
    f.setAnchorHref(address);
    f.setForeground(m_sheet.accent);
    if (c.hasSelection()) c.mergeCharFormat(f), c.setPosition(c.selectionEnd());
    else c.insertText(words, f);
    setTextCursor(c);
    cleanTyping();
    setFocus();
}

QString WritingPage::nameOfClause(int position, const QStringList& firstWords) {
    const QTextBlock b = document()->findBlock(position);
    QTextBlockFormat f = b.blockFormat();
    if (const QString id = f.stringProperty(cp::kId); !id.isEmpty()) return id;
    const QString base = firstWords.isEmpty() ? QStringLiteral("clause") : firstWords.join('-');
    QString id = base;
    for (int n = 2; m_numbers.clauses.contains(id); ++n) id = base + '-' + QString::number(n);
    f.setProperty(cp::kId, id);
    QTextCursor(b).setBlockFormat(f);
    recount();
    return id;
}

void WritingPage::removeLines(QTextCursor c) {
    const QTextBlock after = document()->findBlock(c.selectionEnd());
    const bool whole = c.selectionStart() == document()->findBlock(c.selectionStart()).position() && c.selectionEnd() == after.position() && after.isValid();
    const QTextBlockFormat f = after.blockFormat();
    const QTextCharFormat letters = after.charFormat();
    c.removeSelectedText();
    if (whole) c.setBlockFormat(f), setLetters(c, c.block(), cp::letters(cp::faceOf(letters, m_sheet), m_sheet));  // (the paragraph after it stays as it was)
}

// ===================================================================== tables
void WritingPage::freshCell(QTextCursor& c, QTextTable* t, int row, int column, int likeRow, int likeColumn) {
    QTextTableCell cell = t->cellAt(row, column);
    char side = 's';
    if (likeRow >= 0 && likeRow < t->rows() && likeColumn < t->columns()) side = cp::sideOf(t->cellAt(likeRow, likeColumn).firstCursorPosition().blockFormat(), m_sheet.rtl);
    QTextCharFormat cf = cell.format();
    cf.clearProperty(cp::kCell);
    cell.setFormat(cf);
    const cp::Face f = cp::expected(cell.firstCursorPosition().block(), m_sheet);
    QTextCursor q = cell.firstCursorPosition();
    q.setBlockFormat(cp::cellParagraph(m_sheet, f.size, side));
    setLetters(c, q.block(), cp::letters(f, m_sheet));
}

void WritingPage::insertTable(int columns, int rows, bool heads, const QString& caption) {
    Opts look = designOpts(heads ? GreyHead : Plain);
    if (!caption.trimmed().isEmpty()) look.insert(QStringLiteral("caption"), caption.trimmed().replace('{', '(').replace('}', ')'));
    QString s = '{' + cp::optsText(look) + QStringLiteral("}\n");
    for (int r = 0; r < rows; ++r) {
        s += '|' + QStringLiteral("  |").repeated(columns) + '\n';
        if (r == 0 && heads) s += '|' + QStringLiteral("---|").repeated(columns) + '\n';
    }
    QTextCursor c = textCursor();
    c.beginEditBlock();
    if (c.hasSelection()) c.setPosition(c.selectionEnd());
    if (QTextTable* t = c.currentTable()) c.setPosition(t->lastPosition() + 1);
    cp::insert(c, s, m_sheet);
    c.endEditBlock();
    // into its first cell
    QTextCursor in = c;
    in.setPosition(std::max(0, c.position() - 1));
    if (QTextTable* t = in.currentTable()) setTextCursor(t->cellAt(0, m_sheet.turned() ? t->columns() - 1 : 0).firstCursorPosition());
    else setTextCursor(c);
    cleanTyping();
    recount();
    ensureCursorVisible();
}

void WritingPage::tryOut(const std::function<void()>& change) {
    if (m_preview) {
        m_preview = false;
        document()->undo();
        document()->clearUndoRedoStacks(QTextDocument::RedoStack);
        QTextCursor c(document());
        const int end = document()->characterCount() - 1;
        c.setPosition(std::min(m_before.first, end));
        c.setPosition(std::min(m_before.second, end), QTextCursor::KeepAnchor);
        setTextCursor(c);
    }
    if (!change) return;
    m_before = {textCursor().anchor(), textCursor().position()};
    const int steps = document()->availableUndoSteps();
    change();
    m_preview = document()->availableUndoSteps() > steps;  // (what changed nothing has nothing to take back)
}

void WritingPage::previewTable(int columns, int rows) {
    if (columns <= 0 || rows <= 0) return tryOut({});
    tryOut([this, columns, rows] { insertTable(columns, rows, false, {}); });
}

QVector<double> WritingPage::shares(const QTextTable* t) const {
    QVector<double> v;
    static const QRegularExpression gap(QStringLiteral("[ ,]+"));
    for (const QString& s : parseOpts(t->format().stringProperty(cp::kTable)).value(QStringLiteral("widths")).split(gap, Qt::SkipEmptyParts)) v << std::max(0.05, s.toDouble());
    while (v.size() < t->columns()) v << 1;
    v.resize(t->columns());
    return v;
}
static QString sharesText(const QVector<double>& v) {
    QStringList out;
    for (double x : v) out << QString::number(std::round(x * 100) / 100);
    return out.join(' ');
}
void WritingPage::setTableOpts(QTextTable* t, const Opts& o) {
    QTextTableFormat f = t->format();
    f.setProperty(cp::kTable, cp::optsText(o));
    t->setFormat(f);
}

void WritingPage::addRow(bool below) {
    QTextTable* t = table();
    if (!t) return;
    QTextCursor c = textCursor();
    const QTextTableCell now = t->cellAt(c);
    const int at = below ? now.row() + now.rowSpan() : now.row(), like = std::min(now.row(), t->rows() - 1), col = now.column();
    c.beginEditBlock();
    at >= t->rows() ? t->appendRows(1) : t->insertRows(at, 1);
    const int from = below ? like : at + 1;
    for (int i = 0; i < t->columns(); ++i) {
        const QTextTableCell cell = t->cellAt(at, i);
        if (cell.row() == at && cell.column() == i) freshCell(c, t, at, i, from, i);
    }
    cp::dress(t, m_sheet);
    c.endEditBlock();
    // to its first cell, when it was made by going on
    setTextCursor(t->cellAt(at, below && at == t->rows() - 1 ? (m_sheet.turned() ? t->columns() - 1 : 0) : col).firstCursorPosition());
    cleanTyping();
    ensureCursorVisible();
}

void WritingPage::addColumn(bool after) {
    QTextTable* t = table();
    if (!t || t->columns() >= 30) return;
    QTextCursor c = textCursor();
    const QTextTableCell now = t->cellAt(c);
    const int logical = cp::logicalColumn(t, m_sheet, now.column(), now.columnSpan()) + (after ? now.columnSpan() : 0);
    QVector<double> v = shares(t);
    double sum = 0;
    for (double x : v) sum += x;
    v.insert(std::min<int>(logical, int(v.size())), sum / v.size());
    c.beginEditBlock();
    const int at = m_sheet.turned() ? t->columns() - logical : logical;
    at >= t->columns() ? t->appendColumns(1) : t->insertColumns(at, 1);
    Opts o = parseOpts(t->format().stringProperty(cp::kTable));
    if (o.contains(QStringLiteral("widths"))) o.insert(QStringLiteral("widths"), sharesText(v)), setTableOpts(t, o);
    for (int r = 0; r < t->rows(); ++r) {
        const QTextTableCell cell = t->cellAt(r, at);
        if (cell.row() == r && cell.column() == at) freshCell(c, t, r, at, -1, 0);
    }
    cp::dress(t, m_sheet);
    c.endEditBlock();
    setTextCursor(t->cellAt(now.row(), at).firstCursorPosition());
    cleanTyping();
}

void WritingPage::removeRow() {
    QTextTable* t = table();
    if (!t) return;
    QTextCursor c = textCursor();
    int r = t->cellAt(c).row(), n = 1, a, b;
    if (c.hasComplexSelection()) c.selectedTableCells(&r, &n, &a, &b);
    if (n >= t->rows()) return removeTable();
    c.beginEditBlock();
    QTextTableFormat f = t->format();
    if (r < f.headerRowCount()) f.setHeaderRowCount(std::max(0, f.headerRowCount() - n)), t->setFormat(f);
    t->removeRows(r, n);
    cp::dress(t, m_sheet);
    c.endEditBlock();
}
void WritingPage::removeColumn() {
    QTextTable* t = table();
    if (!t) return;
    QTextCursor c = textCursor();
    int col = t->cellAt(c).column(), n = 1, a, b;
    if (c.hasComplexSelection()) c.selectedTableCells(&a, &b, &col, &n);
    if (n >= t->columns()) return removeTable();
    QVector<double> v = shares(t);
    v.remove(m_sheet.turned() ? t->columns() - col - n : col, n);
    c.beginEditBlock();
    t->removeColumns(col, n);
    Opts o = parseOpts(t->format().stringProperty(cp::kTable));
    if (o.contains(QStringLiteral("widths"))) o.insert(QStringLiteral("widths"), sharesText(v)), setTableOpts(t, o);
    cp::dress(t, m_sheet);
    c.endEditBlock();
}
void WritingPage::removeTable() {
    QTextTable* t = table();
    if (!t) return;
    QTextCursor c = textCursor();
    c.beginEditBlock();
    QTextBlock above = document()->findBlock(t->firstPosition() - 1);
    if (above.isValid() && above.length() == 1 && above.previous().isValid()) above = above.previous();
    const int name = above.isValid() && above.blockFormat().stringProperty(cp::kKind) == QLatin1String("caption") ? above.position() : -1;
    t->removeRows(0, t->rows());
    if (name >= 0) {
        QTextCursor q(document()->findBlock(name));
        q.select(QTextCursor::BlockUnderCursor);
        q.removeSelectedText();
    }
    c.endEditBlock();
}
void WritingPage::joinCells() {
    QTextTable* t = table();
    QTextCursor c = textCursor();
    if (!t || !c.hasComplexSelection()) return;
    c.beginEditBlock();
    t->mergeCells(c);
    const QTextTableCell cell = t->cellAt(c);
    // the empty paragraphs of the empty cells do not stay
    for (QTextBlock b = cell.lastCursorPosition().block(); b.isValid() && b.position() > cell.firstPosition(); b = b.previous())
        if (b.length() == 1) QTextCursor(b).deletePreviousChar();
    if (QTextCursor q = cell.firstCursorPosition(); q.block().length() == 1 && cell.lastPosition() > cell.firstPosition()) q.deleteChar();
    cp::dress(t, m_sheet);
    c.endEditBlock();
    setTextCursor(cell.firstCursorPosition());
}
void WritingPage::divideCell() {
    QTextTable* t = table();
    if (!t) return;
    QTextCursor c = textCursor();
    const QTextTableCell cell = t->cellAt(c);
    const int r = cell.row(), col = cell.column(), nr = cell.rowSpan(), nc = cell.columnSpan();
    if (nr * nc < 2) return;
    c.beginEditBlock();
    t->splitCell(r, col, 1, 1);
    for (int i = 0; i < nr; ++i)
        for (int j = 0; j < nc; ++j)
            if (i + j > 0) freshCell(c, t, r + i, col + j, r, col);
    cp::dress(t, m_sheet);
    c.endEditBlock();
}
// the first row becomes a heading or is one no more; its words look so, and what was changed in them stays
void WritingPage::headRow(QTextCursor& c, QTextTable* t, bool on, const std::function<void()>& also) {
    QVector<QPair<int, cp::Face>> was;
    for (int i = 0; i < t->columns(); ++i)
        for (auto it = t->cellAt(0, i).begin(); !it.atEnd(); ++it)
            if (t->cellAt(0, i).column() == i) was << qMakePair(it.currentBlock().position(), cp::expected(it.currentBlock(), m_sheet));
    QTextTableFormat f = t->format();
    f.setHeaderRowCount(on ? std::max(1, f.headerRowCount()) : 0);
    t->setFormat(f);
    if (also) also();
    for (const auto& [at, face] : std::as_const(was)) {
        const QTextBlock b = document()->findBlock(at);
        restyle(c, b, face, cp::expected(b, m_sheet));
    }
    cp::dress(t, m_sheet);
}

void WritingPage::setHeadRow(bool on) {
    QTextTable* t = table();
    if (!t || (t->format().headerRowCount() > 0) == on) return;
    QTextCursor c = textCursor();
    c.beginEditBlock();
    headRow(c, t, on, {});
    c.endEditBlock();
    emit looked();
}

Opts WritingPage::designOpts(int design) {
    // (what a heading row would look like is said in the plain ones too, for when it is turned on later)
    Opts o{{QStringLiteral("line"), QStringLiteral("#000000")}, {QStringLiteral("thick"), QStringLiteral("0.5")}, {QStringLiteral("zebra"), QStringLiteral("no")},
           {QStringLiteral("head-fill"), QStringLiteral("#ececec")}, {QStringLiteral("head-color"), QStringLiteral("#000000")}};
    if (design == Coloured) return {};
    if (design == BoldHead) o.insert(QStringLiteral("head-fill"), QStringLiteral("#ffffff"));
    if (design == RowLines) o.insert(QStringLiteral("border"), QStringLiteral("rows")), o.insert(QStringLiteral("head-fill"), QStringLiteral("#ffffff"));
    if (design == NoLines) o.insert(QStringLiteral("border"), QStringLiteral("none")), o.insert(QStringLiteral("head-fill"), QStringLiteral("#ffffff"));
    return o;
}

void WritingPage::setDesign(int design) {
    QTextTable* t = table();
    if (!t) return;
    QTextCursor c = textCursor();
    c.beginEditBlock();
    headRow(c, t, design == BoldHead || design == GreyHead || design == Coloured || design == RowLines, [&] {
        Opts o = parseOpts(t->format().stringProperty(cp::kTable));
        for (const char* k : {"line", "thick", "zebra", "head-fill", "head-color", "border"}) o.remove(QLatin1String(k));
        const Opts look = designOpts(design);
        for (auto it = look.begin(); it != look.end(); ++it) o.insert(it.key(), it.value());
        setTableOpts(t, o);
    });
    c.endEditBlock();
    emit looked();
}

void WritingPage::setBorders(const QString& kind) {
    QTextTable* t = table();
    if (!t) return;
    QTextCursor c = textCursor();
    c.beginEditBlock();
    Opts o = parseOpts(t->format().stringProperty(cp::kTable));
    if (kind == QLatin1String("all")) o.remove(QStringLiteral("border"));
    else o.insert(QStringLiteral("border"), kind);
    setTableOpts(t, o);
    cp::dress(t, m_sheet);
    c.endEditBlock();
}
void WritingPage::setCellColour(const QColor& colour) {
    QTextTable* t = table();
    if (!t) return;
    QTextCursor c = textCursor();
    int r = t->cellAt(c).row(), nr = 1, col = t->cellAt(c).column(), nc = 1;
    if (c.hasComplexSelection()) c.selectedTableCells(&r, &nr, &col, &nc);
    c.beginEditBlock();
    for (int i = r; i < r + nr; ++i)
        for (int j = col; j < col + nc; ++j) {
            QTextTableCell cell = t->cellAt(i, j);
            QTextCharFormat cf = cell.format();
            Opts o = parseOpts(cf.stringProperty(cp::kCell));
            if (colour.isValid()) o.insert(QStringLiteral("fill"), colour.name());
            else o.remove(QStringLiteral("fill"));
            o.isEmpty() ? cf.clearProperty(cp::kCell) : cf.setProperty(cp::kCell, cp::optsText(o));
            cell.setFormat(cf);
        }
    cp::dress(t, m_sheet);
    c.endEditBlock();
}

WritingPage::Edge WritingPage::edgeAt(const QPoint& p) const {
    Edge e;
    const QPointF at = QPointF(p) + offset();
    const int pos = document()->documentLayout()->hitTest(at, Qt::FuzzyHit);
    QTextCursor c(document());
    c.setPosition(std::clamp(pos, 0, document()->characterCount() - 1));
    QTextTable* t = c.currentTable();
    if (!t) return e;
    // (from its cells: the rectangle that Qt says for a table is not quite where it is drawn)
    const double k = this->k() / cp::unit();
    const QTextTableCell first = t->cellAt(0, 0), last = t->cellAt(t->rows() - 1, t->columns() - 1);
    const QTextTableCellFormat ff = first.format().toTableCellFormat(), lf = last.format().toTableCellFormat();
    const QTextBlock end = last.lastCursorPosition().block();
    const QRectF a = lineEdges(first.firstCursorPosition().block(), 0), z = lineEdges(end, std::max(0, end.layout()->lineCount() - 1));
    const double part = t->format().width().rawValue() / 100, wide = roomAt(t->firstPosition() - 1) * (part > 0 ? part : 1);
    const QRectF r(a.left() - ff.leftPadding() * k, a.top() - ff.topPadding() * k, wide, z.bottom() + lf.bottomPadding() * k - a.top() + ff.topPadding() * k);
    if (at.y() < r.top() || at.y() > r.bottom()) return e;
    const auto v = shares(t);
    double sum = 0, x = r.left();
    for (double s : v) sum += s;
    for (int i = 0; i + 1 < v.size(); ++i) {
        x += r.width() * v[m_sheet.turned() ? v.size() - 1 - i : i] / sum;
        if (std::abs(at.x() - x) <= 4) {
            e.table = t;
            e.column = i;
            e.rect = r;
            e.x = x;
            return e;
        }
    }
    return e;
}

// ===================================================================== the mouse
void WritingPage::mousePressEvent(QMouseEvent* e) {
    if (e->button() == Qt::LeftButton) {
        const QTextCursor c = textCursor();
        // a corner of the picture that is selected
        if (c.selectionEnd() - c.selectionStart() == 1 && m_things->seen.contains(c.selectionStart())) {
            const QString code = codeAt(c.selectionStart());
            const QRectF r = m_things->seen[c.selectionStart()].translated(-offset());
            if (code.startsWith(QLatin1String("![")) || code.startsWith(QLatin1String("```")))
                for (const QPointF& q : {r.topLeft(), r.topRight(), r.bottomLeft(), r.bottomRight()})
                    if ((e->position() - q).manhattanLength() < 14) {
                        m_resizing = c.selectionStart();
                        m_resizeFrom = m_things->seen[m_resizing];
                        m_resizeWidth = m_resizeFrom.width();
                        return;
                    }
        }
        if (const Edge edge = edgeAt(e->position().toPoint()); edge.column >= 0) {
            m_edge = edge;
            m_draggingEdge = true;
            return;
        }
        if (const int at = thingAt(e->position().toPoint()); at >= 0 && !(e->modifiers() & Qt::ShiftModifier)) {
            const QString code = codeAt(at);
            if (cp::standsAlone(code) || code.startsWith('$') || code.startsWith('{')) {
                QTextCursor q(document());
                q.setPosition(at);
                q.setPosition(at + 1, QTextCursor::KeepAnchor);
                setTextCursor(q);
                setFocus();
                return;
            }
        }
    }
    QTextEdit::mousePressEvent(e);
}

void WritingPage::mouseMoveEvent(QMouseEvent* e) {
    if (m_resizing >= 0) {
        const QPointF at = e->position() + offset(), middle = m_resizeFrom.center();
        m_resizeWidth = std::clamp(std::abs(at.x() - middle.x()) * 2, 12.0, roomAt(m_resizing));
        viewport()->update();
        return;
    }
    if (m_draggingEdge) {
        m_edge.x = e->position().x() + offset().x();
        viewport()->update();
        return;
    }
    if (!(e->buttons() & Qt::LeftButton)) {
        const int at = thingAt(e->position().toPoint());
        const QTextCursor c = textCursor();
        bool corner = false;
        if (c.selectionEnd() - c.selectionStart() == 1 && at < 0 ? false : at == c.selectionStart() && c.hasSelection()) {
            const QRectF r = m_things->seen.value(at).translated(-offset());
            for (const QPointF& q : {r.topLeft(), r.topRight(), r.bottomLeft(), r.bottomRight()}) corner = corner || (e->position() - q).manhattanLength() < 14;
        }
        viewport()->setCursor(corner ? Qt::SizeFDiagCursor : edgeAt(e->position().toPoint()).column >= 0 ? Qt::SplitHCursor : at >= 0 && cp::standsAlone(codeAt(at)) ? Qt::ArrowCursor : Qt::IBeamCursor);
        return;
    }
    QTextEdit::mouseMoveEvent(e);
}

void WritingPage::mouseReleaseEvent(QMouseEvent* e) {
    if (m_resizing >= 0) {
        const int at = std::exchange(m_resizing, -1);
        const QString code = codeAt(at);
        if (std::abs(m_resizeWidth - m_resizeFrom.width()) > 2) {
            Opts o = cp::pictureOpts(code);
            o.insert(QStringLiteral("width"), QString::number(std::round(m_resizeWidth / k() / 72 * 25.4)) + QStringLiteral("mm"));
            setCode(at, cp::withOpts(code, o));
        }
        viewport()->update();
        return;
    }
    if (m_draggingEdge) {
        m_draggingEdge = false;
        if (QTextTable* t = m_edge.table) {
            QVector<double> v = shares(t);
            double sum = 0;
            for (double x : v) sum += x;
            auto index = [&](int c) { return m_sheet.turned() ? int(v.size()) - 1 - c : c; };
            double left = m_edge.rect.left();
            for (int i = 0; i < m_edge.column; ++i) left += m_edge.rect.width() * v[index(i)] / sum;
            const double both = v[index(m_edge.column)] + v[index(m_edge.column + 1)];
            const double part = std::clamp((m_edge.x - left) / m_edge.rect.width() * sum, both * 0.08, both * 0.92);
            v[index(m_edge.column)] = part;
            v[index(m_edge.column + 1)] = both - part;
            QTextCursor c(t->firstCursorPosition());
            c.beginEditBlock();
            Opts o = parseOpts(t->format().stringProperty(cp::kTable));
            o.insert(QStringLiteral("widths"), sharesText(v));
            setTableOpts(t, o);
            cp::dress(t, m_sheet);
            c.endEditBlock();
        }
        viewport()->update();
        return;
    }
    QTextEdit::mouseReleaseEvent(e);
}

void WritingPage::mouseDoubleClickEvent(QMouseEvent* e) {
    if (const int at = thingAt(e->position().toPoint()); at >= 0) {
        emit thingActivated(at);
        return;
    }
    QTextEdit::mouseDoubleClickEvent(e);
}

void WritingPage::wheelEvent(QWheelEvent* e) {
    if (!(e->modifiers() & Qt::ControlModifier)) return QTextEdit::wheelEvent(e);
    m_fit = false;
    setZoom(m_zoom * (e->angleDelta().y() > 0 ? 1.1 : 1 / 1.1));
    e->accept();
}

void WritingPage::contextMenuEvent(QContextMenuEvent* e) {
    QMenu m;
    m.setLayoutDirection(QApplication::layoutDirection());
    const QPoint at = e->reason() == QContextMenuEvent::Keyboard ? cursorRect().center() : e->pos();
    const int thing = thingAt(at);
    if (thing >= 0) {
        QTextCursor q(document());
        q.setPosition(thing);
        q.setPosition(thing + 1, QTextCursor::KeepAnchor);
        setTextCursor(q);
        if (onThingMenu) onThingMenu(&m, thing);
    } else {
        if (!textCursor().hasSelection()) setTextCursor(cursorForPosition(at));
        addSpellingSuggestions(this, at, &m);
    }
    auto add = [&](QMenu* to, const char* icon, const QString& text, std::function<void()> run) {
        QAction* a = to->addAction(*icon ? Icons::get(QString::fromLatin1(icon)) : QIcon(), text);
        connect(a, &QAction::triggered, this, [run = std::move(run)] { run(); });
        return a;
    };
    if (thing < 0)
        if (QTextTable* t = table()) {
            if (!m.isEmpty()) m.addSeparator();
            const QTextTableCell cell = t->cellAt(textCursor());
            add(&m, "plus", tr("Add a row below"), [this] { addRow(true); });
            add(&m, "plus", tr("Add a row above"), [this] { addRow(false); });
            add(&m, "plus", tr("Add a column after this one"), [this] { addColumn(true); });
            add(&m, "plus", tr("Add a column before this one"), [this] { addColumn(false); });
            m.addSeparator();
            add(&m, "trash", tr("Delete this row"), [this] { removeRow(); });
            add(&m, "trash", tr("Delete this column"), [this] { removeColumn(); });
            add(&m, "trash", tr("Delete the table"), [this] { removeTable(); });
            m.addSeparator();
            add(&m, "layers-intersect", tr("Join the selected cells"), [this] { joinCells(); })->setEnabled(textCursor().hasComplexSelection());
            if (cell.columnSpan() * cell.rowSpan() > 1) add(&m, "columns", tr("Divide the cell again"), [this] { divideCell(); });
            QAction* head = add(&m, "", tr("The first row is a heading"), [this, on = t->format().headerRowCount() == 0] { setHeadRow(on); });
            head->setCheckable(true);
            head->setChecked(t->format().headerRowCount() > 0);
            QMenu* colours = m.addMenu(Icons::get("palette"), tr("Colour of the cell"));
            for (const auto& [c, name] : {std::pair<QColor, QString>{QColor("#fff3bf"), tr("Yellow")}, {QColor("#dcebff"), tr("Blue")}, {QColor("#dff3e3"), tr("Green")}, {QColor("#fde0dc"), tr("Red")}, {QColor("#e9ecef"), tr("Grey")}})
                connect(colours->addAction(Icons::colorSwatch(c), name), &QAction::triggered, this, [this, c = c] { setCellColour(c); });
            add(colours, "", tr("No colour"), [this] { setCellColour({}); });
            add(colours, "", tr("Other colour..."), [this] {
                if (const QColor c = QColorDialog::getColor(Qt::white, this, tr("Colour of the cell")); c.isValid()) setCellColour(c);
            });
            QMenu* lines = m.addMenu(Icons::get("square"), tr("Lines of the table"));
            add(lines, "", tr("All the lines"), [this] { setBorders(QStringLiteral("all")); });
            add(lines, "", tr("Only between the rows"), [this] { setBorders(QStringLiteral("rows")); });
            add(lines, "", tr("Only around it"), [this] { setBorders(QStringLiteral("outer")); });
            add(lines, "", tr("None (only to put things in their places)"), [this] { setBorders(QStringLiteral("none")); });
        } else if (const QTextBlock b = textCursor().block(); b.blockFormat().stringProperty(cp::kKind) == QLatin1String("item") && b.blockFormat().stringProperty(cp::kMarker) != QLatin1String("-") && !m_sheet.clauses) {
            if (!m.isEmpty()) m.addSeparator();
            auto start = [this](int n) {
                QTextCursor c(textCursor().block());
                QTextBlockFormat f = c.blockFormat();
                n == 0 ? f.clearProperty(cp::kStart) : f.setProperty(cp::kStart, n);
                c.setBlockFormat(f);
            };
            add(&m, "list-numbers", tr("Begin the numbers again from here"), [start] { start(1); });
            add(&m, "list-numbers", tr("Go on from the numbers of the list above"), [start] { start(-1); });
        }
    if (!m.isEmpty()) m.addSeparator();
    const bool some = textCursor().hasSelection();
    add(&m, "scissors", tr("Cut"), [this] { cut(); })->setEnabled(some);
    add(&m, "copy", tr("Copy"), [this] { copy(); })->setEnabled(some);
    add(&m, "clipboard-text", tr("Paste"), [this] { paste(); })->setEnabled(canPaste());
    add(&m, "clipboard-text", tr("Paste only the words"), [this] {
        textCursor().insertText(QApplication::clipboard()->text().replace(QLatin1String("\r\n"), QLatin1String("\n")), cp::letters(cp::faceOf(currentCharFormat(), m_sheet), m_sheet));
    })->setEnabled(!QApplication::clipboard()->text().isEmpty());
    if (thing < 0 && onWordsMenu) onWordsMenu(&m);
    m.exec(e->globalPos());
}

// ===================================================================== copying and pasting
QString WritingPage::markupOf(const QTextCursor& c) const {
    QTextDocument d;
    cp::prepare(&d, m_sheet);
    QTextCursor q(&d);
    q.setBlockFormat(c.document()->findBlock(c.selectionStart()).blockFormat());
    q.insertFragment(c.selection());
    // (part of a paragraph is words, not a heading or an item)
    if (d.blockCount() == 1 && c.selectionEnd() - c.selectionStart() < document()->findBlock(c.selectionStart()).length() - 1) {
        QTextCursor(d.begin()).setBlockFormat(cp::paragraph(m_sheet));
    }
    return cp::read(&d, m_sheet).body.trimmed();
}

QMimeData* WritingPage::createMimeDataFromSelection() const {
    QMimeData* m = QTextEdit::createMimeDataFromSelection();
    if (!m) return m;
    const QTextCursor c = textCursor();
    m->setData(QLatin1String(kMime), markupOf(c).toUtf8());
    QString words = c.selectedText().replace(QChar(0x2029), '\n').replace(kNewLine, '\n').replace(QChar(0xFDD0), '\n').replace(QChar(0xFDD1), '\n');
    m->setText(words.remove(kThing));
    if (m->hasHtml()) m->setHtml(m->html().remove(kThing));
    // one picture by itself is a picture for other programs too
    if (c.selectionEnd() - c.selectionStart() == 1)
        if (const QString code = codeAt(c.selectionStart()); code.startsWith(QLatin1String("!["))) m->setImageData(m_things->picture(cp::pictureName(code)));
    return m;
}

bool WritingPage::canInsertFromMimeData(const QMimeData* m) const { return m->hasFormat(QLatin1String(kMime)) || m->hasImage() || m->hasUrls() || QTextEdit::canInsertFromMimeData(m); }

void WritingPage::putMarkup(const QString& body) {
    if (body.trimmed().isEmpty()) return;
    QTextCursor c = textCursor();
    const int parts = document()->blockCount();
    c.beginEditBlock();
    cp::insert(c, m_oneParagraph ? QString(body).replace(QRegularExpression(QStringLiteral("\\n+")), QStringLiteral(" ")) : body, m_sheet);
    if (document()->blockCount() > parts && !m_oneParagraph && c.block().length() == 2 && cp::standsAlone(codeAt(c.block().position()))) afterPart(c);
    c.endEditBlock();
    setTextCursor(c);
    recount();
    cleanTyping();
    ensureCursorVisible();
}

void WritingPage::insertFromMimeData(const QMimeData* m) {
    if (m->hasFormat(QLatin1String(kMime))) return putMarkup(QString::fromUtf8(m->data(QLatin1String(kMime))));
    auto picture = [this](const QString& name) {
        if (!name.isEmpty()) insertPart(QStringLiteral("![](%1){width=%2mm}").arg(name).arg(widthOf ? widthOf(name) : 100));
    };
    if (m->hasUrls() && !m_oneParagraph) {
        bool any = false;
        for (const QUrl& u : m->urls())
            if (u.isLocalFile() && !QImageReader::imageFormat(u.toLocalFile()).isEmpty()) picture(onImageFile(u.toLocalFile())), any = true;
        if (any) return;
    }
    if (m->hasHtml() && !m_oneParagraph)
        if (const QString body = fromElsewhere(m->html()); !body.isEmpty()) return putMarkup(body);
    if (m->hasImage() && !m->hasText() && !m_oneParagraph) return picture(onImage(qvariant_cast<QImage>(m->imageData())));
    QString t = m->text();
    if (t.isEmpty()) return;
    t.replace(QLatin1String("\r\n"), QLatin1String("\n"));
    while (t.endsWith('\n')) t.chop(1);
    if (m_oneParagraph) t.replace('\n', ' ');
    QTextCursor c = textCursor();
    const int from = c.selectionStart();
    c.beginEditBlock();
    c.insertText(t, cp::letters(cp::faceOf(currentCharFormat(), m_sheet), m_sheet));
    const int to = c.position();
    for (QTextBlock b = document()->findBlock(from); b.isValid() && b.position() <= to; b = b.next()) direct(b, c);
    c.endEditBlock();
    setTextCursor(c);
    ensureCursorVisible();
}

// From a word processor or a web page: its paragraphs, headings, lists, tables, bold words and pictures; not its fonts and sizes
QString WritingPage::fromElsewhere(const QString& html) const {
    QTextDocument d;
    d.setHtml(html);
    if (d.isEmpty()) return {};
    cp::Sheet s = m_sheet;
    s.mirrored = false;  // (its tables go as they are read)
    static const QRegularExpression marker(QStringLiteral("^\\s*([·•§o▪-]|\\d{1,3}[.)]|[\\x{05D0}-\\x{05EA}]{1,2}[.)]|[a-zA-Z][.)])[\\s\\x{00A0}]{2,}"));
    for (QTextBlock b = d.begin(); b.isValid(); b = b.next()) {
        const int at = b.position();
        QTextCursor q(b);
        const bool cell = q.currentTable();
        const QTextBlockFormat old = b.blockFormat();
        QTextBlockFormat f = cp::paragraph(s);
        QString mark;
        if (const int level = old.headingLevel(); level > 0 && !cell) f = cp::heading(s, std::min(level, 4));
        else if (QTextList* l = b.textList(); l) {
            const int style = l->format().style();
            const bool bullet = style == QTextListFormat::ListDisc || style == QTextListFormat::ListCircle || style == QTextListFormat::ListSquare;
            f = cp::item(s, bullet ? QStringLiteral("-") : style == QTextListFormat::ListLowerAlpha ? QStringLiteral("a.") : QStringLiteral("1."), std::clamp(l->format().indent() - 1, 0, 3));
            l->remove(b);
        } else if (const auto m = marker.match(b.text()); m.hasMatch() && !cell) {
            mark = m.captured(1);
            const QString kind = mark[0].isDigit() ? QStringLiteral("1.") : mark[0].unicode() >= 0x05D0 && mark[0].unicode() <= 0x05EA ? QString(QChar(0x05D0)) + '.' : mark.size() == 2 ? QStringLiteral("a.") : QStringLiteral("-");
            f = cp::item(s, kind, 0);
            q.setPosition(at + int(m.capturedLength()), QTextCursor::KeepAnchor);
            q.removeSelectedText();
        }
        if (cell) f = cp::cellParagraph(s, s.size, 's');
        if (old.alignment() & Qt::AlignHCenter) f.setAlignment(Qt::AlignHCenter);
        f.setLayoutDirection(cp::fromRight(b.text(), s.rtl) ? Qt::RightToLeft : Qt::LeftToRight);
        QTextCursor(b).setBlockFormat(f);
        b = d.findBlock(at);
        struct Part {
            int at, n;
            QTextCharFormat f;
        };
        QVector<Part> parts;
        for (auto it = b.begin(); !it.atEnd(); ++it) {
            const QTextFragment x = it.fragment();
            const QTextCharFormat cf = x.charFormat();
            cp::Face face = cp::expected(b, s);
            if (cf.isImageFormat()) {
                const QUrl u(cf.toImageFormat().name());
                const QString file = u.isLocalFile() ? u.toLocalFile() : QString(), name = !file.isEmpty() && QFileInfo::exists(file) && onImageFile && !cell ? onImageFile(file) : QString();
                parts << Part{x.position(), x.length(), name.isEmpty() ? QTextCharFormat() : cp::object(QStringLiteral("![](%1){width=%2mm}").arg(name).arg(widthOf ? widthOf(name) : 100))};
                continue;
            }
            face.bold = face.bold || cf.fontWeight() >= QFont::DemiBold;
            face.italic = cf.fontItalic();
            face.underline = cf.fontUnderline() && !cf.isAnchor();
            const QColor ink = cf.hasProperty(QTextFormat::ForegroundBrush) ? cf.foreground().color() : QColor(Qt::black);
            if (!cf.isAnchor() && ink.isValid() && ink.saturation() > 90 && ink.lightness() < 190 && ink.lightness() > 40) face.color = ink;
            QTextCharFormat next = cp::letters(face, s);
            if (cf.isAnchor() && (cf.anchorHref().startsWith(QLatin1String("http")) || cf.anchorHref().startsWith(QLatin1String("mailto:")))) next.setAnchor(true), next.setAnchorHref(cf.anchorHref());
            parts << Part{x.position(), x.length(), next};
        }
        for (const Part& x : std::as_const(parts)) {
            q.setPosition(x.at);
            q.setPosition(x.at + x.n, QTextCursor::KeepAnchor);
            q.setCharFormat(x.f);
        }
    }
    std::function<void(QTextFrame*)> plainTables = [&](QTextFrame* f) {
        for (QTextFrame* x : f->childFrames()) {
            if (auto* t = qobject_cast<QTextTable*>(x)) {
                QTextTableFormat tf = t->format();
                tf.setHeaderRowCount(0);
                tf.setProperty(cp::kTable, cp::optsText(designOpts(Plain)));
                t->setFormat(tf);
            }
            plainTables(x);
        }
    };
    plainTables(d.rootFrame());
    QString body = cp::read(&d, s).body.trimmed();
    static const QRegularExpression many(QStringLiteral("\\[lines \\d+\\]\\n*"));
    return body.remove(many);
}

}  // namespace yeria

#include "WritingPage.moc"
