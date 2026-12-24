#include "ui/WriterWindow.h"

#include "app/Icons.h"
#include "app/Settings.h"
#include "app/ShownPath.h"
#include "app/SpellCheck.h"
#include "core/ComposeMarks.h"
#include "core/Drawing.h"
#include "core/PdfDocument.h"
#include "ui/Busy.h"
#include "ui/FontChoice.h"
#include "ui/PdfView.h"

#include <QtConcurrent/QtConcurrentRun>

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QColorDialog>
#include <QComboBox>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFontComboBox>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QImageReader>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLockFile>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScrollBar>
#include <QSpinBox>
#include <QSplitter>
#include <QStatusBar>
#include <QSyntaxHighlighter>
#include <QTabBar>
#include <QTabWidget>
#include <QTextBlock>
#include <QTextBrowser>
#include <QToolBar>
#include <QToolButton>
#include <QUuid>
#include <QVBoxLayout>

#include <functional>

namespace yeria {

namespace {

const QRegularExpression& markerRe() {  // of an item in a list
    static const QRegularExpression re(QStringLiteral("^(\\s*)([-•]|\\d{1,3}[.)]|[\\x{05D0}-\\x{05EA}]{1,3}[.)])\\s+"));
    return re;
}
const QRegularExpression& headingRe() {
    static const QRegularExpression re(QStringLiteral("^#{1,4}\\s+"));
    return re;
}
bool isOptions(const QString& line) {  // {align=center} on a line of its own
    static const QRegularExpression re(QStringLiteral("^\\s*\\{(?!field|check|digits|line\\b|cell|gap|/)[A-Za-z][^{}]*\\}\\s*$"));
    return re.match(line).hasMatch();
}
// lines whose end is an end: a new line after them is one line, not a new paragraph
bool isSignLine(const QString& line) {
    const QString t = line.trimmed();
    return t.isEmpty() || t.startsWith('|') || t.startsWith(QLatin1String(":::")) || t.startsWith(QLatin1String("```")) || t.startsWith(QLatin1String("---")) || isOptions(t);
}
bool isRule(const QString& line) {  // |---|---|
    static const QRegularExpression re(QStringLiteral("^\\s*\\|(\\s*:?-+:?\\s*\\|)+\\s*$"));
    return re.match(line).hasMatch();
}
bool inDrawing(const QTextBlock& b) { return b.previous().isValid() && b.previous().userState() == 1; }

QString nextMarker(const QString& m) {
    static const QRegularExpression digits(QStringLiteral("^(\\d+)(.)$"));
    if (const auto d = digits.match(m); d.hasMatch()) return QString::number(d.captured(1).toInt() + 1) + d.captured(2);
    if (m == QLatin1String("-") || m == QString::fromUtf8("•")) return m;
    for (int n = 1; n < 400; ++n)
        if (compose::hebrewNumber(n) + m.back() == m) return compose::hebrewNumber(n + 1) + m.back();
    return m;
}

// After an item was added, taken out or moved inside: the numbers of the list that it is in, from the beginning
void renumber(QTextDocument* d, QTextBlock b) {
    auto isItem = [](const QTextBlock& x) { return x.isValid() && markerRe().match(x.text()).hasMatch(); };
    if (!isItem(b)) return;
    while (isItem(b.previous())) b = b.previous();
    QHash<int, QString> last;  // the marker of each level
    for (; isItem(b); b = b.next()) {
        const auto m = markerRe().match(b.text());
        const int level = int(m.capturedLength(1));
        const QString mark = m.captured(2);
        for (auto it = last.begin(); it != last.end();) it = it.key() > level ? last.erase(it) : ++it;
        QString want = mark;
        const bool counts = mark[0].isLetterOrNumber();
        if (counts && last.contains(level) && last[level][0].isDigit() == mark[0].isDigit() && last[level][0].isLetterOrNumber()) want = nextMarker(last[level]);
        else if (counts && level > 0 && !last.contains(level)) want = mark[0].isDigit() ? QStringLiteral("1") + mark.back() : QString(QChar(0x05D0)) + mark.back();
        last.insert(level, want);
        if (want == mark) continue;
        QTextCursor c(d);
        c.setPosition(b.position() + int(m.capturedStart(2)));
        c.setPosition(b.position() + int(m.capturedEnd(2)), QTextCursor::KeepAnchor);
        c.insertText(want);
    }
}

}  // namespace

// ===================================================================== the colours of the signs
class WriterColours : public QSyntaxHighlighter {
public:
    explicit WriterColours(QTextDocument* d) : QSyntaxHighlighter(d) {}
    QSet<int> wrong;  // lines (blocks, from 0) with something that was not understood

protected:
    void highlightBlock(const QString& text) override {
        const QPalette pal = QApplication::palette();
        const bool dark = pal.color(QPalette::Base).lightness() < 128;
        QColor ink = pal.color(QPalette::Text), dim = ink;
        dim.setAlphaF(0.5f);
        const QColor accent = dark ? QColor("#8ab4ff") : QColor("#1f4e9e"), code = dark ? QColor("#9fd8b0") : QColor("#1d7a46");
        const double base = document()->defaultFont().pointSizeF();
        QTextCharFormat sign;
        sign.setForeground(dim);
        const bool inside = previousBlockState() == 1;
        const QString t = text.trimmed();
        setCurrentBlockState(0);
        if (inside || t.startsWith(QLatin1String("```"))) {
            QTextCharFormat f;
            f.setForeground(t.startsWith(QLatin1String("```")) ? dim : code);
            f.setFontPointSize(base * 0.85);
            setFormat(0, int(text.size()), f);
            if (inside ? !t.startsWith(QLatin1String("```")) : true) setCurrentBlockState(1);
            markWrong(text);
            return;
        }
        if (isOptions(text) || t == QLatin1String("---") || t == QLatin1String("---page---") || t.startsWith(QLatin1String(":::")) || t.startsWith(QLatin1String("[space")) || t.startsWith(QLatin1String("[columns")) || t == QLatin1String("[toc]")) {
            sign.setFontPointSize(base * 0.85);
            setFormat(0, int(text.size()), sign);
            markWrong(text);
            return;
        }
        spelling(text);
        if (const auto m = headingRe().match(text); m.hasMatch()) {
            const int level = int(text.indexOf(' '));
            QTextCharFormat f;
            f.setFontPointSize(base * (level == 1 ? 1.5 : level == 2 ? 1.25 : 1.1));
            f.setFontWeight(QFont::Bold);
            f.setForeground(accent);
            setFormat(0, int(text.size()), f);
            f.setForeground(dim);
            setFormat(0, int(m.capturedLength()), f);
        } else if (const auto k = markerRe().match(text); k.hasMatch()) {
            QTextCharFormat f;
            f.setForeground(accent);
            f.setFontWeight(QFont::Bold);
            setFormat(0, int(k.capturedLength()), f);
        }
        auto each = [&](const QRegularExpression& re, const std::function<void(const QRegularExpressionMatch&)>& fn) {
            for (auto it = re.globalMatch(text); it.hasNext();) fn(it.next());
        };
        auto over = [&](qsizetype a, qsizetype n, const std::function<void(QTextCharFormat&)>& set) {
            for (qsizetype i = a; i < a + n && i < text.size(); ++i) {
                QTextCharFormat f = format(int(i));
                set(f);
                setFormat(int(i), 1, f);
            }
        };
        static const QRegularExpression bold(QStringLiteral("\\*\\*(.+?)\\*\\*")), italic(QStringLiteral("(?<![*\\w])\\*(?![*\\s])(.+?)(?<![*\\s])\\*(?!\\*)")), under(QStringLiteral("(?<!_)__(?!_)(.+?)__(?!_)")),
            options(QStringLiteral("\\{:?[A-Za-z/][^{}]*\\}")), math(QStringLiteral("\\$(?=\\S)([^$]*[^$\\s])\\$(?!\\d)")), note(QStringLiteral("\\^\\[[^\\]]*\\]")), link(QStringLiteral("!?\\[[^\\]]*\\]\\([^)]*\\)"));
        each(bold, [&](const auto& m) {
            over(m.capturedStart(1), m.capturedLength(1), [](QTextCharFormat& f) { f.setFontWeight(QFont::Bold); });
            over(m.capturedStart(), 2, [&](QTextCharFormat& f) { f.setForeground(dim); });
            over(m.capturedEnd() - 2, 2, [&](QTextCharFormat& f) { f.setForeground(dim); });
        });
        each(italic, [&](const auto& m) { over(m.capturedStart(1), m.capturedLength(1), [](QTextCharFormat& f) { f.setFontItalic(true); }); });
        each(under, [&](const auto& m) {
            over(m.capturedStart(1), m.capturedLength(1), [](QTextCharFormat& f) { f.setFontUnderline(true); });
            over(m.capturedStart(), 2, [&](QTextCharFormat& f) { f.setForeground(dim); });
            over(m.capturedEnd() - 2, 2, [&](QTextCharFormat& f) { f.setForeground(dim); });
        });
        each(options, [&](const auto& m) { over(m.capturedStart(), m.capturedLength(), [&](QTextCharFormat& f) { f = sign; }); });
        each(math, [&](const auto& m) { over(m.capturedStart(), m.capturedLength(), [&](QTextCharFormat& f) { f = QTextCharFormat(); f.setForeground(code); }); });
        each(link, [&](const auto& m) { over(m.capturedStart(), m.capturedLength(), [&](QTextCharFormat& f) { f.setForeground(accent); }); });
        each(note, [&](const auto& m) {
            over(m.capturedStart(), m.capturedLength(), [&](QTextCharFormat& f) {
                f.setForeground(accent);
                f.setFontPointSize(base * 0.85);
            });
        });
        if (t.startsWith('|'))
            for (int i = 0; i < text.size(); ++i)
                if (text[i] == '|') setFormat(i, 1, sign);
        markWrong(text);
    }

private:
    void markWrong(const QString& text) {
        if (!wrong.contains(currentBlock().blockNumber())) return;
        for (int i = 0; i < text.size(); ++i) {
            QTextCharFormat f = format(i);
            f.setBackground(QColor(255, 120, 60, 60));
            setFormat(i, 1, f);
        }
    }
    void spelling(const QString& text) {
        if (!SpellCheck::instance().available()) return;
        static const QRegularExpression word(QStringLiteral("[\\p{L}][\\p{L}\\p{M}\\x{05F3}\\x{05F4}'\"]*[\\p{L}\\p{M}]")), skip(QStringLiteral("\\{[^{}]*\\}|\\$[^$]*\\$|\\]\\([^)]*\\)"));
        QVector<QPair<qsizetype, qsizetype>> no;
        for (auto it = skip.globalMatch(text); it.hasNext();) {
            const auto m = it.next();
            no << qMakePair(m.capturedStart(), m.capturedEnd());
        }
        QTextCharFormat bad;
        bad.setUnderlineStyle(QTextCharFormat::SpellCheckUnderline);
        bad.setUnderlineColor(QColor(220, 0, 0));
        static const QRegularExpression points(QStringLiteral("[\\x{0591}-\\x{05C7}]"));
        for (auto it = word.globalMatch(text); it.hasNext();) {
            const auto m = it.next();
            if (std::any_of(no.begin(), no.end(), [&](const auto& n) { return m.capturedStart() >= n.first && m.capturedStart() < n.second; })) continue;
            const QString w = m.captured();
            if (w.contains(points) || SpellCheck::instance().isCorrect(w)) continue;  // (words with vowels are not in the dictionaries)
            setFormat(int(m.capturedStart()), int(m.capturedLength()), bad);
        }
    }
};

// ===================================================================== the text
class WriterEdit : public QPlainTextEdit {
public:
    using QPlainTextEdit::QPlainTextEdit;
    std::function<QString(const QImage&)> onImage;       // keeps a picture, returns its name
    std::function<QString(const QString&)> onImageFile;

    std::function<int(const QString&)> widthOf;  // of a picture on the page, mm

    void insertPicture(const QString& name) {
        if (!name.isEmpty()) textCursor().insertText(QStringLiteral("\n\n![](%1){width=%2mm}\n\n").arg(name).arg(widthOf(name)));
    }

protected:
    void keyPressEvent(QKeyEvent* e) override {
        const bool enter = e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter;
        QTextCursor c = textCursor();
        const QString line = c.block().text();
        if (enter && !(e->modifiers() & (Qt::ControlModifier | Qt::AltModifier)) && !isReadOnly()) {
            if (inDrawing(c.block()) || c.block().userState() == 1) return QPlainTextEdit::keyPressEvent(e);
            c.beginEditBlock();
            if (e->modifiers() & Qt::ShiftModifier) {  // a new line of the same paragraph
                c.insertText(QStringLiteral("\\\n"));
            } else if (line.trimmed().startsWith('|') && c.positionInBlock() > line.indexOf('|')) {  // the next row of a table
                c.movePosition(QTextCursor::EndOfBlock);
                const int cells = std::max(1, int(line.count('|')) - 1);
                if (QString(line).remove('|').trimmed().isEmpty()) {  // an empty row: the table is over
                    c.movePosition(QTextCursor::StartOfBlock, QTextCursor::KeepAnchor);
                    c.insertText(QStringLiteral("\n"));
                } else {
                    newRow(c, cells);
                }
            } else if (const auto m = markerRe().match(line); m.hasMatch() && c.positionInBlock() >= m.capturedLength()) {
                if (line.size() == m.capturedLength()) {  // an empty item: the list is over
                    c.select(QTextCursor::LineUnderCursor);
                    c.insertText(QStringLiteral("\n"));
                } else {
                    c.insertText('\n' + m.captured(1) + nextMarker(m.captured(2)) + ' ');
                    renumber(document(), c.block());
                }
            } else if (isSignLine(line)) {
                c.insertText(QStringLiteral("\n"));
            } else {
                c.insertText(QStringLiteral("\n\n"));  // a new paragraph: an empty line between the two
            }
            c.endEditBlock();
            setTextCursor(c);
            ensureCursorVisible();
            return;
        }
        // Backspace at the beginning of a paragraph joins it to the one before, with the empty line between them
        if (e->key() == Qt::Key_Backspace && e->modifiers() == Qt::NoModifier && !c.hasSelection() && c.atBlockStart() && c.block().previous().isValid() && c.block().previous().text().isEmpty() &&
            c.block().previous().previous().isValid() && !isSignLine(c.block().previous().previous().text())) {
            c.beginEditBlock();
            c.deletePreviousChar();
            c.deletePreviousChar();
            c.endEditBlock();
            setTextCursor(c);
            return;
        }
        // an item goes inside the one above it, and out again
        if ((e->key() == Qt::Key_Tab || e->key() == Qt::Key_Backtab) && !c.hasSelection() && markerRe().match(line).hasMatch()) {
            const bool out = e->key() == Qt::Key_Backtab || (e->modifiers() & Qt::ShiftModifier);
            const int now = int(markerRe().match(line).capturedLength(1));
            if (out ? now < 2 : now >= 6 || !markerRe().match(c.block().previous().text()).hasMatch()) return;
            c.beginEditBlock();
            QTextCursor q(c.block());
            if (out) q.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor, 2), q.removeSelectedText();
            else q.insertText(QStringLiteral("  "));
            renumber(document(), c.block());
            c.endEditBlock();
            return;
        }
        if ((e->key() == Qt::Key_Tab || e->key() == Qt::Key_Backtab) && line.trimmed().startsWith('|')) {  // to another cell
            const bool back = e->key() == Qt::Key_Backtab || (e->modifiers() & Qt::ShiftModifier);
            QTextDocument* d = document();
            int at = c.position();
            if (const QTextBlock next = c.block().next(); !back && line.indexOf('|', c.positionInBlock()) == line.lastIndexOf('|') && !next.text().trimmed().startsWith('|') && !isRule(line)) {
                c.movePosition(QTextCursor::EndOfBlock);  // after the last cell: another row
                newRow(c, std::max(1, int(line.count('|')) - 1));
                setTextCursor(c);
                return;
            }
            if (back) {
                QTextCursor before = d->find(QStringLiteral("|"), std::max(0, at), QTextDocument::FindBackward);
                if (!before.isNull()) before = d->find(QStringLiteral("|"), before.selectionStart(), QTextDocument::FindBackward);
                if (!before.isNull()) at = before.selectionEnd();
            } else {
                const QTextCursor next = d->find(QStringLiteral("|"), at);
                if (!next.isNull()) at = next.selectionEnd();
                if (d->findBlock(at).position() + d->findBlock(at).length() - 1 == at && d->findBlock(at).next().text().trimmed().startsWith('|')) at = d->findBlock(at).next().position() + 1;
            }
            // (over the line of signs under the headings)
            if (const QTextBlock x = d->findBlock(at); isRule(x.text())) {
                const QTextBlock y = back ? x.previous() : x.next();
                if (y.isValid() && y.text().trimmed().startsWith('|')) at = y.position() + (back ? int(y.text().lastIndexOf('|', -2)) : 0) + 1;
            }
            // the words of the cell are selected: typing takes their place
            const QTextBlock b = d->findBlock(at);
            const QString t = b.text();
            int from = at - b.position(), to = int(t.indexOf('|', from));
            if (to < 0) to = int(t.size());
            while (from < to && t[from] == ' ') ++from;
            while (to > from && t[to - 1] == ' ') --to;
            if (from == to && from > 1 && t[from - 1] == ' ' && t[std::max(0, from - 2)] == ' ') --from, --to;
            c.setPosition(b.position() + from);
            c.setPosition(b.position() + to, QTextCursor::KeepAnchor);
            setTextCursor(c);
            return;
        }
        QPlainTextEdit::keyPressEvent(e);
    }
    static void newRow(QTextCursor& c, int cells) {  // after the row that the cursor is at the end of
        c.insertText(QStringLiteral("\n|") + QStringLiteral("  |").repeated(cells));
        c.movePosition(QTextCursor::StartOfBlock);
        c.setPosition(c.position() + 2);
    }
    bool canInsertFromMimeData(const QMimeData* m) const override { return m->hasImage() || m->hasUrls() || QPlainTextEdit::canInsertFromMimeData(m); }
    void insertFromMimeData(const QMimeData* m) override {
        if (m->hasUrls()) {
            bool any = false;
            for (const QUrl& u : m->urls())
                if (u.isLocalFile() && !QImageReader::imageFormat(u.toLocalFile()).isEmpty()) insertPicture(onImageFile(u.toLocalFile())), any = true;
            if (any) return;
        }
        if (m->hasImage() && !m->hasText()) return insertPicture(onImage(qvariant_cast<QImage>(m->imageData())));
        QString t = m->text();
        if (t.isEmpty()) return;
        t.replace(QLatin1String("\r\n"), QLatin1String("\n"));
        // from a word processor or a web page every line is a paragraph
        static const QRegularExpression signs(QStringLiteral("(^|\\n)(#{1,4} |\\||```|:::|\\s*[-•] |\\d+[.)] )"));
        if (m->hasHtml() && !t.contains(QLatin1String("\n\n")) && !t.contains(signs)) t.replace('\n', QLatin1String("\n\n"));
        textCursor().insertText(t);
        ensureCursorVisible();
    }
    void contextMenuEvent(QContextMenuEvent* e) override {
        QMenu* m = createStandardContextMenu(e->pos());
        addSpellingSuggestions(this, e->pos(), m);
        m->exec(e->globalPos());
        delete m;
    }
    void wheelEvent(QWheelEvent* e) override {
        if (!(e->modifiers() & Qt::ControlModifier)) return QPlainTextEdit::wheelEvent(e);
        QFont f = font();
        f.setPointSizeF(std::clamp(f.pointSizeF() + (e->angleDelta().y() > 0 ? 1 : -1), 8.0, 40.0));
        setFont(f);
        document()->setDefaultFont(f);
        Settings::instance().raw().setValue("write/textSize", f.pointSizeF());
        e->accept();
    }
};

// ===================================================================== choosing what to write
namespace {

QPixmap firstPages(const compose::Template& t, QSize box, qreal dpr) {
    compose::Options o;
    o.draft = true;
    o.byName = true;
    const compose::Result r = compose::write(t.source, o);
    PdfDocument::OpenStatus st;
    const auto doc = r.ok() ? PdfDocument::fromData(r.pdf, {}, &st) : nullptr;
    QPixmap out(box * dpr);
    out.setDevicePixelRatio(dpr);
    out.fill(Qt::transparent);
    if (!doc) return out;
    QPainter p(&out);
    const int n = std::min(2, doc->pageCount());
    const double each = n == 1 ? box.width() * 0.7 : (box.width() - 16) / 2.0;
    const bool rtl = t.source.contains(QLatin1String("lang: he"));
    for (int i = 0; i < n; ++i) {
        const QSizeF s = doc->pageSizeQuick(i);
        const double k = std::min(each / s.width(), (box.height() - 4) / s.height());
        const QSizeF z = s * k;
        const double x = n == 1 ? (box.width() - z.width()) / 2 : 2 + (rtl ? 1 - i : i) * (each + 12) + (each - z.width()) / 2;
        const QRectF at(QPointF(x, 2), z);
        p.drawImage(at, doc->render(i, k * dpr));
        p.setPen(QColor("#9aa4ae"));
        p.drawRect(at);
    }
    return out;
}

}  // namespace

WriterWindow* WriterWindow::start(QWidget* asker) {
    const auto list = compose::templates(Settings::instance().language());
    QDialog d(asker);
    d.setWindowTitle(tr("Write a new document"));
    auto* lay = new QVBoxLayout(&d);
    auto* title = new QLabel(tr("What would you like to write?"), &d);
    QFont tf = title->font();
    tf.setPointSizeF(tf.pointSizeF() * 1.35);
    tf.setBold(true);
    title->setFont(tf);
    lay->addWidget(title);
    auto* row = new QHBoxLayout;
    auto* kinds = new QListWidget(&d);
    kinds->setAccessibleName(tr("Kind of document"));
    QFont lf = kinds->font();
    lf.setPointSizeF(lf.pointSizeF() * 1.2);
    kinds->setFont(lf);
    kinds->setSpacing(3);
    kinds->setMinimumWidth(QFontMetrics(lf).averageCharWidth() * 38);
    for (const auto& t : list) kinds->addItem(t.name);
    kinds->setMinimumWidth(std::max(kinds->minimumWidth(), kinds->sizeHintForColumn(0) + 40));
    row->addWidget(kinds, 1);
    auto* picture = new QLabel(&d);
    const QSize box(420, 300);
    picture->setFixedSize(box);
    picture->setAlignment(Qt::AlignCenter);
    row->addWidget(picture);
    lay->addLayout(row, 1);
    auto* say = new QLabel(tr("Everything can be changed afterwards. The PDF that you save can be opened here again and written on."), &d);
    say->setWordWrap(true);
    lay->addWidget(say);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
    bb->button(QDialogButtonBox::Ok)->setText(tr("Start writing"));
    lay->addWidget(bb);
    connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    connect(kinds, &QListWidget::itemActivated, &d, &QDialog::accept);
    QHash<int, QPixmap> seen;
    connect(kinds, &QListWidget::currentRowChanged, &d, [&](int i) {
        if (i < 0) return;
        if (!seen.contains(i)) seen.insert(i, firstPages(list[i], box, d.devicePixelRatioF()));
        picture->setPixmap(seen[i]);
        picture->setAccessibleName(list[i].name);
    });
    kinds->setCurrentRow(0);
    kinds->setFocus();
    if (d.exec() != QDialog::Accepted || kinds->currentRow() < 0) return nullptr;
    auto* w = new WriterWindow(list[kinds->currentRow()].source, newFolder());
    w->show();
    return w;
}

WriterWindow* WriterWindow::continueDocument(const PdfDocument& doc, const QString& path) {
    if (compose::sourceOf(doc).isEmpty()) return nullptr;
    const QString dir = newFolder();
    auto* w = new WriterWindow(compose::takeOut(doc, dir), dir);
    w->m_warnOverwrite = true;
    w->setPath(path);
    // what was marked on the pages comes along, to be carried out in the text
    for (int p = 0; p < doc.pageCount(); ++p)
        for (const auto& c : proof::comments(const_cast<PdfDocument&>(doc), p))
            if (!c.done && c.layer.isEmpty()) w->m_marks << Marked{c, {}, {}, false, false, false};
    w->showMarks();
    w->show();
    return w;
}

WriterWindow* WriterWindow::fromText(const QString& source, const QString& name) {
    auto* w = new WriterWindow(source, newFolder());
    if (w->m_parts.value(QStringLiteral("title")).isEmpty()) w->m_parts.set(QStringLiteral("title"), name);
    w->changed();
    w->show();
    return w;
}

// ===================================================================== copies, for a computer that stops
static QString writingRoot() { return QFileInfo(Settings::instance().raw().fileName()).absolutePath() + QStringLiteral("/writing"); }
static constexpr char kLock[] = "running.lock", kText[] = "text.txt", kPathFile[] = "path.txt";

QString WriterWindow::newFolder() {
    const QString d = writingRoot() + QLatin1Char('/') + QUuid::createUuid().toString(QUuid::WithoutBraces);
    QDir().mkpath(d);
    return d;
}

QList<WriterWindow*> WriterWindow::bringBack(QWidget* asker) {
    QList<WriterWindow*> out;
    QStringList left, names;
    for (const QFileInfo& f : QDir(writingRoot()).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        QLockFile lock(f.absoluteFilePath() + QLatin1Char('/') + QLatin1String(kLock));
        lock.setStaleLockTime(0);
        if (!lock.tryLock(0)) continue;  // it is being written now
        QFile t(f.absoluteFilePath() + QLatin1Char('/') + QLatin1String(kText));
        if (!t.open(QIODevice::ReadOnly)) {
            lock.unlock();
            QDir(f.absoluteFilePath()).removeRecursively();
            continue;
        }
        const compose::Parts p = compose::split(QString::fromUtf8(t.readAll()));
        QString name = p.value(QStringLiteral("title"));
        if (name.isEmpty()) name = p.body.simplified().left(50);
        left << f.absoluteFilePath();
        names << (name.isEmpty() ? tr("Document without a name") : name) + QStringLiteral("  (") + QLocale().toString(QFileInfo(t).lastModified(), QLocale::ShortFormat) + ')';
    }
    if (left.isEmpty()) return out;
    QMessageBox box(QMessageBox::Question, tr("Documents that were being written"), tr("Yeria closed before these documents were saved:") + QStringLiteral("\n\n") + names.join('\n'), QMessageBox::NoButton, asker);
    QPushButton* open = box.addButton(tr("Go on writing them"), QMessageBox::AcceptRole);
    QPushButton* later = box.addButton(tr("Not now"), QMessageBox::RejectRole);
    QPushButton* drop = box.addButton(tr("Delete them"), QMessageBox::DestructiveRole);
    box.setDefaultButton(open);
    box.setEscapeButton(later);
    box.exec();
    if (box.clickedButton() == drop) {
        if (QMessageBox::question(asker, box.windowTitle(), tr("What was written and not saved will be lost. Delete it?"), QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes)
            for (const QString& d : left) QDir(d).removeRecursively();
        return out;
    }
    if (box.clickedButton() != open) return out;
    for (const QString& d : left) {
        QFile t(d + QLatin1Char('/') + QLatin1String(kText)), p(d + QLatin1Char('/') + QLatin1String(kPathFile));
        if (!t.open(QIODevice::ReadOnly)) continue;
        auto* w = new WriterWindow(QString::fromUtf8(t.readAll()), d);
        if (p.open(QIODevice::ReadOnly)) {
            const QString path = QString::fromUtf8(p.readAll());
            if (!path.isEmpty() && QFileInfo(QFileInfo(path).absolutePath()).isDir()) w->setPath(path), w->m_warnOverwrite = QFileInfo::exists(path);
        }
        w->m_dirty = true;
        w->setWindowModified(true);
        w->show();
        out << w;
    }
    return out;
}

void WriterWindow::keepCopy() {
    if (!m_dirty) return;
    for (const auto& [name, data] : {qMakePair(QLatin1String(kText), source().toUtf8()), qMakePair(QLatin1String(kPathFile), m_path.toUtf8())}) {
        QSaveFile f(m_dir + QLatin1Char('/') + name);
        if (f.open(QIODevice::WriteOnly) && f.write(data) == data.size()) f.commit();
    }
}

// ===================================================================== the window
WriterWindow::WriterWindow(const QString& source, const QString& dir) : QMainWindow(nullptr), m_dir(dir) {
    setAttribute(Qt::WA_DeleteOnClose);
    m_lock = std::make_unique<QLockFile>(m_dir + QLatin1Char('/') + QLatin1String(kLock));
    m_lock->setStaleLockTime(0);
    m_lock->tryLock(0);
    m_parts = compose::split(source);
    // (the empty lines at the beginning are not seen, but the lines are counted with them)
    while (m_parts.body.startsWith('\n')) m_parts.body.remove(0, 1);

    m_split = new QSplitter(Qt::Horizontal, this);
    auto* side = new QWidget(m_split);
    auto* sl = new QVBoxLayout(side);
    sl->setContentsMargins(0, 0, 0, 0);
    m_edit = new WriterEdit(side);
    m_edit->setAccessibleName(tr("The text"));
    m_edit->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    QFont f = font();
    f.setPointSizeF(std::clamp(Settings::instance().raw().value("write/textSize", 13).toDouble(), 8.0, 40.0));
    m_edit->setFont(f);
    m_edit->document()->setDefaultFont(f);
    m_edit->document()->setDocumentMargin(12);
    setDirection();
    m_colours = new WriterColours(m_edit->document());
    m_edit->setPlainText(m_parts.body);
    m_edit->onImage = [this](const QImage& img) {
        const QString name = QStringLiteral("picture-%1.png").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss-zzz")));
        return img.save(m_dir + QLatin1Char('/') + name) ? name : QString();
    };
    // as large as it is at 150 points to the inch, and not more than the page takes well
    m_edit->widthOf = [this](const QString& name) { return std::clamp(int(QImageReader(m_dir + '/' + name).size().width() / 150.0 * 25.4), 10, 120); };
    m_edit->onImageFile = [this](const QString& file) { return takePicture(file); };
    sl->addWidget(m_edit, 1);
    m_problems = new QListWidget(side);
    m_problems->setAccessibleName(tr("What was not understood"));
    m_problems->setMaximumHeight(fontMetrics().height() * 5);
    m_problems->setWordWrap(true);
    m_problems->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_problems->hide();
    sl->addWidget(m_problems);
    m_reviewBox = new QWidget(side);
    auto* rl = new QVBoxLayout(m_reviewBox);
    rl->setContentsMargins(6, 4, 6, 4);
    auto* rh = new QHBoxLayout;
    m_reviewSays = new QLabel(m_reviewBox);
    QFont rf = m_reviewSays->font();
    rf.setBold(true);
    m_reviewSays->setFont(rf);
    rh->addWidget(m_reviewSays, 1);
    auto* again = new QPushButton(tr("Check again"), m_reviewBox);
    auto* shut = new QPushButton(tr("Close"), m_reviewBox);
    connect(again, &QPushButton::clicked, this, &WriterWindow::review);
    connect(shut, &QPushButton::clicked, m_reviewBox, &QWidget::hide);
    rh->addWidget(again);
    rh->addWidget(shut);
    rl->addLayout(rh);
    m_review = new QListWidget(m_reviewBox);
    m_review->setAccessibleName(tr("What the check found"));
    m_review->setWordWrap(true);
    m_review->setMaximumHeight(fontMetrics().height() * 9);
    rl->addWidget(m_review);
    m_reviewBox->hide();
    sl->addWidget(m_reviewBox);
    connect(m_review, &QListWidget::itemClicked, this, [this](QListWidgetItem* i) {
        const int k = m_review->row(i);
        if (k < 0 || k >= m_reviewAt.size()) return;  // (the places move with the text)
        QTextCursor c = m_reviewAt[k];
        c.movePosition(QTextCursor::StartOfBlock);
        c.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
        m_edit->setTextCursor(c);
        m_edit->centerCursor();
        m_edit->setFocus();
    });
    connect(m_review, &QListWidget::itemActivated, m_review, &QListWidget::itemClicked);
    m_marksBox = new QWidget(side);
    auto* ml = new QVBoxLayout(m_marksBox);
    ml->setContentsMargins(6, 4, 6, 4);
    m_marksSay = new QLabel(m_marksBox);
    m_marksSay->setFont(rf);
    m_marksSay->setWordWrap(true);
    ml->addWidget(m_marksSay);
    m_marksList = new QListWidget(m_marksBox);
    m_marksList->setAccessibleName(tr("Corrections from the PDF"));
    m_marksList->setWordWrap(true);
    m_marksList->setMaximumHeight(fontMetrics().height() * 11);
    ml->addWidget(m_marksList);
    auto* mb = new QHBoxLayout;
    m_take = new QPushButton(Icons::get("check"), tr("&Accept"), m_marksBox);
    m_leave = new QPushButton(Icons::get("x"), tr("&Leave as it was"), m_marksBox);
    m_takeAll = new QPushButton(tr("Accept all that are sure"), m_marksBox);
    auto* hideMarks = new QPushButton(tr("Close"), m_marksBox);
    mb->addWidget(m_take);
    mb->addWidget(m_leave);
    mb->addWidget(m_takeAll);
    mb->addStretch(1);
    mb->addWidget(hideMarks);
    ml->addLayout(mb);
    m_marksBox->hide();
    sl->addWidget(m_marksBox);
    connect(m_take, &QPushButton::clicked, this, [this] { takeMark(m_marksList->currentRow()); });
    connect(m_leave, &QPushButton::clicked, this, [this] { leaveMark(m_marksList->currentRow()); });
    connect(m_takeAll, &QPushButton::clicked, this, [this] {
        int n = 0;
        for (int k = 0; k < m_marks.size(); ++k)
            if (!m_marks[k].done && m_marks[k].change && m_marks[k].sure) takeMark(k), ++n;
        statusBar()->showMessage(tr("%n correction(s) were carried out. Ctrl+Z takes them back one by one.", nullptr, n), 8000);
    });
    connect(hideMarks, &QPushButton::clicked, m_marksBox, &QWidget::hide);
    connect(m_marksList, &QListWidget::currentRowChanged, this, [this](int k) {
        const bool on = k >= 0 && k < m_marks.size() && m_marksPlaced && !m_marks[k].done;
        m_take->setEnabled(on);
        m_leave->setEnabled(on);
        if (!on) return;
        m_take->setText(m_marks[k].change ? tr("&Accept") : tr("&Dealt with"));
        m_edit->setTextCursor(m_marks[k].at);
        m_edit->centerCursor();
        showPlaceOfCursor();
    });
    m_view = new PdfView(m_split);
    m_view->setAccessibleName(tr("The pages"));
    m_view->setTool(PdfView::Tool::Hand);
    m_split->addWidget(side);
    m_split->addWidget(m_view);
    m_split->setStretchFactor(0, 1);
    m_split->setStretchFactor(1, 1);
    m_split->setChildrenCollapsible(false);
    setCentralWidget(m_split);
    m_count = new QLabel(this);
    statusBar()->addPermanentWidget(m_count);

    createBar();
    setPath({});
    if (!restoreGeometry(Settings::instance().raw().value("write/geometry").toByteArray())) {
        resize(1300, 820);
        setWindowState(windowState() | Qt::WindowMaximized);
    }
    if (const QByteArray s = Settings::instance().raw().value("write/split").toByteArray(); s.isEmpty() || !m_split->restoreState(s)) m_split->setSizes({600, 700});

    m_later.setSingleShot(true);
    m_later.setInterval(350);
    connect(&m_later, &QTimer::timeout, this, &WriterWindow::typeset);
    connect(&m_work, &QFutureWatcherBase::finished, this, &WriterWindow::typesetDone);
    m_keep.setInterval(15000);
    connect(&m_keep, &QTimer::timeout, this, &WriterWindow::keepCopy);
    m_keep.start();
    m_follow.setSingleShot(true);
    m_follow.setInterval(200);
    connect(&m_follow, &QTimer::timeout, this, &WriterWindow::showPlaceOfCursor);
    // (the colours of the signs are also a change of the document, but not of its words)
    m_last = m_edit->toPlainText();
    connect(m_edit, &QPlainTextEdit::textChanged, this, [this] {
        const QString now = m_edit->toPlainText();
        if (now == m_last) return;
        m_last = now;
        changed();
    });
    connect(m_edit, &QPlainTextEdit::cursorPositionChanged, this, [this] {
        if (m_edit->hasFocus()) m_follow.start();
    });
    connect(m_view, &PdfView::pageClicked, this, &WriterWindow::goTo);
    connect(m_problems, &QListWidget::itemActivated, this, [this](QListWidgetItem* i) {
        const QTextBlock b = m_edit->document()->findBlockByNumber(i->data(Qt::UserRole).toInt());
        if (!b.isValid()) return;
        m_edit->setTextCursor(QTextCursor(b));
        m_edit->setFocus();
    });
    connect(m_problems, &QListWidget::itemClicked, m_problems, &QListWidget::itemActivated);
    m_edit->setFocus();
    typeset();
}

WriterWindow::~WriterWindow() {
    m_work.waitForFinished();
    m_view->setDocument(nullptr);
}

QPlainTextEdit* WriterWindow::editor() const { return m_edit; }

bool WriterWindow::isRtl() const {
    const QString l = m_parts.value(QStringLiteral("lang"), QStringLiteral("he"));
    return l.startsWith(QLatin1String("he")) || l.startsWith(QLatin1String("yi")) || l.startsWith(QLatin1String("ar"));
}

void WriterWindow::setDirection() {
    QTextOption opt = m_edit->document()->defaultTextOption();
    opt.setTextDirection(isRtl() ? Qt::RightToLeft : Qt::LeftToRight);
    opt.setAlignment(isRtl() ? Qt::AlignRight | Qt::AlignAbsolute : Qt::AlignLeft);
    m_edit->document()->setDefaultTextOption(opt);
    m_edit->setLayoutDirection(isRtl() ? Qt::RightToLeft : Qt::LeftToRight);
}

QString WriterWindow::source() const {
    compose::Parts p = m_parts;
    p.body = m_edit->toPlainText();
    return compose::join(p);
}

void WriterWindow::setPath(const QString& path) {
    m_path = path;
    QString name = path.isEmpty() ? m_parts.value(QStringLiteral("title")) : QFileInfo(path).fileName();
    if (name.isEmpty()) name = tr("New document");
    setWindowTitle(name + QStringLiteral("[*] - ") + tr("Writing") + QStringLiteral(" - Yeria"));
    setWindowModified(m_dirty);
}

void WriterWindow::changed() {
    if (!m_dirty) {
        m_dirty = true;
        setWindowModified(true);
    }
    m_later.start();
}

void WriterWindow::typeset() {
    if (m_work.isRunning()) {
        m_again = true;
        return;
    }
    m_again = false;
    compose::Options o;
    o.baseDir = m_dir;
    o.byName = true;
    o.draft = true;
    const QString s = source();
    m_workBodyLine = int(m_parts.settings.size()) + 3;
    m_work.setFuture(QtConcurrent::run([s, o] { return compose::write(s, o); }));
}

void WriterWindow::typesetDone() {
    const compose::Result r = m_work.result();
    m_shownBodyLine = m_workBodyLine;
    PdfDocument::OpenStatus st;
    if (auto doc = r.ok() ? PdfDocument::fromData(r.pdf, {}, &st) : nullptr) {
        if (m_firstShown) m_view->replaceDocument(doc.get());
        else {
            m_view->setDocument(doc.get());
            m_view->setZoomMode(PdfView::ZoomMode::FitWidth);
            m_firstShown = true;
        }
        m_doc = std::move(doc);
        m_places = r.places;
        m_clauses = r.clauses;
        if (!m_marks.isEmpty() && !m_marksPlaced) placeMarks();
    }
    // what was not understood, by the lines of the text that is seen
    m_problems->clear();
    QSet<int> wrong;
    for (const auto& p : r.problems) {
        const int line = p.line - m_shownBodyLine;
        auto* i = new QListWidgetItem(line >= 0 ? tr("Line %1: %2").arg(line + 1).arg(p.text) : p.text, m_problems);
        i->setData(Qt::UserRole, line);
        if (line >= 0) wrong << line;
    }
    m_problems->setVisible(!r.problems.isEmpty());
    if (wrong != m_colours->wrong) {
        const QSet<int> all = wrong | m_colours->wrong;
        m_colours->wrong = wrong;
        for (int l : all)
            if (const QTextBlock b = m_edit->document()->findBlockByNumber(l); b.isValid()) m_colours->rehighlightBlock(b);
    }
    static const QRegularExpression word(QStringLiteral("[\\p{L}\\p{N}][\\p{L}\\p{N}\\p{M}'\"\\x{05F3}\\x{05F4}]*"));
    int words = 0;
    for (auto it = word.globalMatch(m_edit->toPlainText()); it.hasNext(); it.next()) ++words;
    m_count->setText(tr("%n page(s)", nullptr, r.pages) + QStringLiteral("   ") + tr("%n word(s)", nullptr, words));
    if (m_again) typeset();
    else if (m_edit->hasFocus()) showPlaceOfCursor();
}

void WriterWindow::showPlaceOfCursor() {
    if (m_later.isActive() || m_work.isRunning()) return;  // (after it is typeset)
    const int line = m_edit->textCursor().blockNumber() + m_shownBodyLine;
    const compose::Place* best = nullptr;
    for (const auto& p : std::as_const(m_places))
        if (p.line <= line && (!best || p.line > best->line)) best = &p;
    if (best) m_view->showPlace(best->page, QRectF(best->x, std::max(0.0, best->y - 6), std::max(10.0, best->width), 24));
}

void WriterWindow::goTo(int page, QPointF pt) {
    const compose::Place* best = nullptr;
    for (const auto& p : std::as_const(m_places)) {
        if (p.page > page || (p.page == page && (p.y > pt.y() || pt.x() < p.x - 4 || pt.x() > p.x + p.width + 4))) continue;
        if (!best || p.page > best->page || (p.page == best->page && p.y >= best->y)) best = &p;
    }
    if (!best) return;
    const QTextBlock b = m_edit->document()->findBlockByNumber(std::max(0, best->line - m_shownBodyLine));
    if (!b.isValid()) return;
    m_edit->setTextCursor(QTextCursor(b));
    m_edit->centerCursor();
    m_edit->setFocus();
    m_follow.stop();
}

// ===================================================================== saving
bool WriterWindow::save(bool askWhere) {
    QString path = m_path;
    if (!path.isEmpty() && !askWhere && m_warnOverwrite) {
        QMessageBox box(QMessageBox::Question, tr("Save"), tr("The PDF will be written anew from the text."), QMessageBox::NoButton, this);
        box.setInformativeText(tr("What was done on the PDF itself after it was written (comments, words typed in fields, signatures) is not in the text, and will not be in the new file."));
        QPushButton* over = box.addButton(tr("Write it anew"), QMessageBox::AcceptRole);
        QPushButton* other = box.addButton(tr("Save under another name..."), QMessageBox::ActionRole);
        QPushButton* no = box.addButton(QMessageBox::Cancel);
        no->setText(tr("Cancel"));
        box.setDefaultButton(over);
        box.exec();
        if (box.clickedButton() == other) askWhere = true;
        else if (box.clickedButton() != over) return false;
    }
    if (path.isEmpty() || askWhere) {
        QString name = m_parts.value(QStringLiteral("title"));
        static const QRegularExpression bad(QStringLiteral("[\\\\/:*?\"<>|]"));
        name.replace(bad, QStringLiteral(" "));
        if (name.trimmed().isEmpty()) name = tr("New document");
        const QString suggested = path.isEmpty() ? QDir(Settings::instance().lastDirectory()).filePath(name.simplified() + QStringLiteral(".pdf")) : path;
        path = QFileDialog::getSaveFileName(this, tr("Save the PDF"), suggested, tr("PDF files (*.pdf)"));
        if (path.isEmpty()) return false;
        if (QFileInfo(path).suffix().compare(QLatin1String("pdf"), Qt::CaseInsensitive) != 0) path += QStringLiteral(".pdf");
        Settings::instance().setLastDirectory(QFileInfo(path).absolutePath());
    }
    compose::Options o;
    o.baseDir = m_dir;
    o.byName = true;
    const QString s = source();
    const compose::Result r = runBusy(this, tr("Writing the PDF..."), [s, o] { return compose::write(s, o); });
    if (!r.ok()) {
        QMessageBox::warning(this, tr("Save"), tr("The document could not be written.") + QStringLiteral("\n\n") + (r.problems.isEmpty() ? QString() : r.problems.last().text));
        return false;
    }
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(r.pdf) != r.pdf.size() || !f.commit()) {
        QMessageBox::warning(this, tr("Save"), QStringLiteral("%1\n\n%2").arg(shownPath(path), f.errorString()));
        return false;
    }
    m_dirty = false;
    m_warnOverwrite = false;
    QFile::remove(m_dir + QLatin1Char('/') + QLatin1String(kText));
    setPath(path);
    Settings::instance().addRecentFile(path);
    statusBar()->showMessage(tr("Saved: %1").arg(shownPath(path)), 8000);
    return true;
}

void WriterWindow::closeEvent(QCloseEvent* e) {
    if (m_dirty) {
        raise();
        activateWindow();
        QMessageBox box(QMessageBox::Question, tr("Save"), tr("Save what you have written?"), QMessageBox::NoButton, this);
        QPushButton* yes = box.addButton(tr("Save"), QMessageBox::AcceptRole);
        QPushButton* no = box.addButton(tr("Don't save"), QMessageBox::DestructiveRole);
        QPushButton* stay = box.addButton(tr("Cancel"), QMessageBox::RejectRole);
        box.setDefaultButton(yes);
        box.setEscapeButton(stay);
        box.exec();
        if (box.clickedButton() == yes ? !save(false) : box.clickedButton() != no) return e->ignore();
    }
    m_dirty = false;
    m_keep.stop();
    Settings::instance().raw().setValue("write/geometry", saveGeometry());
    Settings::instance().raw().setValue("write/split", m_split->saveState());
    m_work.waitForFinished();
    m_lock.reset();
    if (m_dir.startsWith(writingRoot())) QDir(m_dir).removeRecursively();
    e->accept();
}

// ===================================================================== the buttons
QAction* WriterWindow::add(QToolBar* bar, const QString& icon, const QString& text, const QString& tip, const QKeySequence& key, std::function<void()> run) {
    auto* a = new QAction(icon.isEmpty() ? QIcon() : Icons::get(icon), text, this);
    a->setShortcut(key);
    const QString t = tip.isEmpty() ? text : tip;
    a->setToolTip(key.isEmpty() ? t : t + QStringLiteral(" (") + key.toString(QKeySequence::NativeText) + ')');
    connect(a, &QAction::triggered, this, [run = std::move(run)] { run(); });
    addAction(a);
    if (bar) bar->addAction(a);
    return a;
}

void WriterWindow::createBar() {
    auto* bar = addToolBar(tr("Document"));
    bar->setObjectName(QStringLiteral("writerFile"));
    bar->setMovable(false);
    bar->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    add(bar, "device-floppy", tr("Save PDF"), {}, QKeySequence::Save, [this] { save(false); });
    add(nullptr, "device-floppy", tr("Save under another name..."), {}, QKeySequence::SaveAs, [this] { save(true); });
    add(bar, "eye", tr("Open in Yeria"), tr("Save, and show the PDF in Yeria's window: to print, send, sign or fill in"), {}, [this] {
        if ((!m_dirty && !m_path.isEmpty()) || save(false)) emit showPdf(m_path);
    });
    add(bar, "settings", tr("Page and font..."), tr("Paper, margins, font, columns, page numbers"), {}, [this] { pageSettings(); });
    bar->addSeparator();

    auto button = [this](QToolBar* to, const QString& icon, const QString& text, const QString& tip, QMenu* menu) {
        auto* b = new QToolButton(to);
        b->setIcon(Icons::get(icon));
        b->setText(text);
        b->setToolTip(tip.isEmpty() ? text : tip);
        b->setAccessibleName(text);
        b->setPopupMode(QToolButton::InstantPopup);
        b->setMenu(menu);
        b->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        to->addWidget(b);
        return b;
    };
    auto item = [this](QMenu* m, const QString& icon, const QString& text, std::function<void()> run, const QKeySequence& key = {}) {
        m->addAction(add(nullptr, icon, text, {}, key, std::move(run)));
    };

    auto* insert = new QMenu(this);
    item(insert, "photo", tr("Picture..."), [this] { insertPicture(); });
    item(insert, "table-export", tr("Table..."), [this] { insertTable(); });
    item(insert, "note", tr("Footnote"), [this] { insertInline(QStringLiteral("^[]"), 1); }, QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_F));
    item(insert, "sparkles", tr("Formula, symbol or graph..."), [this] { insertSymbol(); });
    item(insert, "link", tr("Link..."), [this] { insertLink(); });
    item(insert, "list-numbers", tr("Number of a clause..."), [this] { insertClause(); }, QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_R));
    insert->addSeparator();
    item(insert, "page-break", tr("New page"), [this] { insertBlock(QStringLiteral("---page---")); }, QKeySequence(Qt::CTRL | Qt::Key_Return));
    item(insert, "minus", tr("Line across the page"), [this] { insertBlock(QStringLiteral("---")); });
    item(insert, "arrows-move", tr("Empty space"), [this] { insertBlock(QStringLiteral("[space 10mm]")); });
    item(insert, "list-numbers", tr("Table of contents"), [this] { insertBlock(QStringLiteral("[toc]")); });
    item(insert, "columns", tr("Two columns from here"), [this] { insertBlock(QStringLiteral("[columns 2]")); });
    item(insert, "align-justified", tr("One column from here"), [this] { insertBlock(QStringLiteral("[columns 1]")); });
    insert->addSeparator();
    QMenu* boxes = insert->addMenu(Icons::get("square"), tr("Coloured box"));
    for (const auto& [kind, name] : {std::pair<QString, QString>{"tip", tr("Blue: good to know")}, {"warn", tr("Orange: a warning")}, {"calc", tr("Green: an example")}, {"frame", tr("A frame")}})
        item(boxes, {}, name, [this, k = kind] { insertBlock(QStringLiteral("::: ") + k + (k == QLatin1String("frame") ? QString() : QLatin1Char(' ') + tr("Title")) + QStringLiteral("\n\n:::"), 4); });
    QMenu* fields = insert->addMenu(Icons::get("forms"), tr("Field to fill in"));
    item(fields, "cursor-text", tr("Text..."), [this] { insertField(QStringLiteral("field")); });
    item(fields, "square-check", tr("Check box..."), [this] { insertField(QStringLiteral("check")); });
    item(fields, "id-badge", tr("Boxes for digits..."), [this] { insertField(QStringLiteral("digits")); });
    item(fields, "minus", tr("Line to write on by hand"), [this] { insertInline(QStringLiteral("{line w=50mm}")); });
    button(bar, "plus", tr("Insert"), {}, insert);
    bar->addSeparator();
    add(bar, "search", tr("Find"), {}, QKeySequence::Find, [this] { m_found.clear(); find(); });
    add(nullptr, {}, tr("Find next"), {}, QKeySequence::FindNext, [this] { find(); });
    add(bar, "circle-check", tr("Check"), tr("Read it once more before sending: places not filled in, clauses that are not there, words written twice"), QKeySequence(Qt::Key_F7), [this] { review(); });
    add(bar, "help", tr("The signs"), tr("What each sign in the text means"), QKeySequence(Qt::Key_F1), [this] { showSigns(); });

    addToolBarBreak();
    auto* look = addToolBar(tr("Text"));
    look->setObjectName(QStringLiteral("writerText"));
    look->setMovable(false);
    const QSize icon(22, 22);
    look->setIconSize(icon);
    bar->setIconSize(icon);
    QAction* u = add(look, "arrow-back-up", tr("Undo"), {}, QKeySequence(), [this] { m_edit->undo(); });
    QAction* r = add(look, "arrow-forward-up", tr("Redo"), {}, QKeySequence(), [this] { m_edit->redo(); });
    u->setEnabled(false);
    r->setEnabled(false);
    connect(m_edit, &QPlainTextEdit::undoAvailable, u, &QAction::setEnabled);
    connect(m_edit, &QPlainTextEdit::redoAvailable, r, &QAction::setEnabled);
    look->addSeparator();
    auto* heads = new QMenu(this);
    item(heads, {}, tr("Large heading"), [this] { heading(1); }, QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_1));
    item(heads, {}, tr("Medium heading"), [this] { heading(2); }, QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_2));
    item(heads, {}, tr("Small heading"), [this] { heading(3); }, QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_3));
    item(heads, {}, tr("Ordinary text"), [this] { heading(0); }, QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_0));
    button(look, "typography", tr("Heading"), {}, heads);
    add(look, "bold", tr("Bold"), {}, QKeySequence::Bold, [this] { surround(QStringLiteral("**"), QStringLiteral("**")); });
    add(look, "italic", tr("Italic"), {}, QKeySequence::Italic, [this] { surround(QStringLiteral("*"), QStringLiteral("*")); });
    add(look, "underline", tr("Underline"), {}, QKeySequence::Underline, [this] { surround(QStringLiteral("__"), QStringLiteral("__")); });
    auto* fonts = new QMenu(this);
    for (const QString& f : QFontDatabase::families(isRtl() ? QFontDatabase::Hebrew : QFontDatabase::Latin)) {
        if (QFontDatabase::isPrivateFamily(f) || fontRight(QFont(f)) != FontRight::Free) continue;
        QAction* a = fonts->addAction(f);
        QFont own(f);
        own.setPointSizeF(font().pointSizeF() * 1.15);
        a->setFont(own);
        connect(a, &QAction::triggered, this, [this, f] { surround(QStringLiteral("{font=\"%1\"}").arg(f), QStringLiteral("{/}")); });
    }
    button(look, "cursor-text", tr("Font"), tr("Font of the selected words"), fonts);
    auto* sizes = new QMenu(this);
    for (int s : {8, 9, 10, 11, 12, 14, 16, 18, 20, 24, 28, 36, 48}) item(sizes, {}, QString::number(s), [this, s] { surround(QStringLiteral("{size=%1}").arg(s), QStringLiteral("{/}")); });
    button(look, "line-height", tr("Size"), tr("Size of the selected words"), sizes);
    auto* colours = new QMenu(this);
    for (const auto& [c, name] : {std::pair<QColor, QString>{QColor("#b3261e"), tr("Red")}, {QColor("#1f4e9e"), tr("Blue")}, {QColor("#1d7a46"), tr("Green")}, {QColor("#5b6875"), tr("Grey")}}) {
        auto* a = colours->addAction(Icons::colorSwatch(c), name);
        connect(a, &QAction::triggered, this, [this, c = c] { surround(QStringLiteral("{color=%1}").arg(c.name()), QStringLiteral("{/}")); });
    }
    colours->addSeparator();
    connect(colours->addAction(tr("Other colour...")), &QAction::triggered, this, [this] {
        const QColor c = QColorDialog::getColor(Qt::black, this, tr("Text colour"));
        if (c.isValid()) surround(QStringLiteral("{color=%1}").arg(c.name()), QStringLiteral("{/}"));
    });
    button(look, "palette", tr("Colour"), tr("Colour of the selected words"), colours);
    look->addSeparator();
    add(look, "list", tr("List"), {}, QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_L), [this] { list('-'); });
    add(look, "list-numbers", tr("Numbered list"), {}, {}, [this] { list('1'); });
    if (Settings::instance().language() == QLatin1String("he") || m_parts.value(QStringLiteral("lang")).startsWith(QLatin1String("he"))) {
        QAction* a = add(look, {}, QString::fromUtf8("א. ב."), tr("List with letters"), {}, [this] { list(QChar(0x05D0)); });
        a->setIconText(QString::fromUtf8("א. ב."));
    }
    look->addSeparator();
    // the sides of the page, as they are seen
    const bool rtl = isRtl();
    add(look, "align-right", tr("To the right"), {}, QKeySequence(Qt::CTRL | Qt::Key_R), [this] { align(isRtl() ? QStringLiteral("start") : QStringLiteral("end")); });
    add(look, "align-center", tr("Centred"), {}, QKeySequence(Qt::CTRL | Qt::Key_E), [this] { align(QStringLiteral("center")); });
    add(look, "align-left", tr("To the left"), {}, QKeySequence(Qt::CTRL | Qt::Key_L), [this] { align(isRtl() ? QStringLiteral("end") : QStringLiteral("start")); });
    add(look, "align-justified", tr("Justified"), {}, QKeySequence(Qt::CTRL | Qt::Key_J), [this] { align(QStringLiteral("justify")); });
    look->addSeparator();
    add(look, "photo", tr("Picture..."), {}, {}, [this] { insertPicture(); });
    add(look, "table-export", tr("Table..."), {}, {}, [this] { insertTable(); });
    add(look, "note", tr("Footnote"), {}, {}, [this] { insertInline(QStringLiteral("^[]"), 1); });
    add(look, "sparkles", tr("Formula, symbol or graph..."), {}, {}, [this] { insertSymbol(); });
}

void WriterWindow::surround(const QString& open, const QString& close) {
    m_edit->setFocus();
    QTextCursor c = m_edit->textCursor();
    if (!c.hasSelection()) {
        QTextCursor w = c;
        w.select(QTextCursor::WordUnderCursor);
        static const QRegularExpression letters(QStringLiteral("[\\p{L}\\p{N}]"));
        if (w.selectedText().contains(letters) && c.position() > w.selectionStart() && c.position() < w.selectionEnd()) c = w;
        else return insertInline(open + close, int(close.size()));
    }
    // each paragraph by itself, without the signs at its beginning
    const int a = c.selectionStart(), b = c.selectionEnd();
    QTextDocument* d = m_edit->document();
    c.beginEditBlock();
    int end = b;
    QVector<QPair<int, int>> parts;
    for (QTextBlock x = d->findBlock(a); x.isValid() && x.position() < std::max(b, a + 1); x = x.next()) {
        const QString t = x.text();
        int from = std::max(a - x.position(), 0), to = std::min<int>(b - x.position(), int(t.size()));
        if (isSignLine(t) && x.position() < a + 1 && b <= x.position() + t.size() ? false : isSignLine(t)) continue;
        if (const auto m = markerRe().match(t); m.hasMatch()) from = std::max(from, int(m.capturedLength()));
        if (const auto m = headingRe().match(t); m.hasMatch()) from = std::max(from, int(m.capturedLength()));
        while (from < to && t[from].isSpace()) ++from;
        while (to > from && t[to - 1].isSpace()) --to;
        if (from < to) parts << qMakePair(x.position() + from, x.position() + to);
    }
    int first = -1;
    for (int k = int(parts.size()) - 1; k >= 0; --k) {
        const auto [from, to] = parts[k];
        auto at = [&](int p, qsizetype n) {
            QTextCursor q(d);
            if (p < 0 || p + n >= d->characterCount()) return QString();
            q.setPosition(p);
            q.setPosition(p + int(n), QTextCursor::KeepAnchor);
            return q.selectedText();
        };
        QTextCursor q(d);
        const bool pair = open == close;
        if (pair && at(from - int(open.size()), open.size()) == open && at(to, close.size()) == close && !(open == QLatin1String("*") && at(from - 2, 2) == QLatin1String("**") && at(from - 3, 3) != QLatin1String("***"))) {
            // it is so already: the signs are taken away
            q.setPosition(to);
            q.setPosition(to + int(close.size()), QTextCursor::KeepAnchor);
            q.removeSelectedText();
            q.setPosition(from - int(open.size()));
            q.setPosition(from, QTextCursor::KeepAnchor);
            q.removeSelectedText();
            if (k == int(parts.size()) - 1) end = to - int(open.size());
            first = from - int(open.size());
        } else {
            q.setPosition(to);
            q.insertText(close);
            q.setPosition(from);
            q.insertText(open);
            if (k == int(parts.size()) - 1) end = to + int(open.size());
            else end += int(open.size() + close.size());
            first = from + int(open.size());
        }
    }
    c.endEditBlock();
    if (first >= 0) {
        c.setPosition(first);
        c.setPosition(std::max(first, std::min(end, d->characterCount() - 1)), QTextCursor::KeepAnchor);
        m_edit->setTextCursor(c);
    }
}

// what is done to every line that is selected (or to the one with the cursor)
static void onLines(QPlainTextEdit* e, const std::function<void(QTextCursor&, const QString&, int)>& fn) {
    e->setFocus();
    QTextCursor c = e->textCursor();
    QTextDocument* d = e->document();
    const int first = d->findBlock(c.selectionStart()).blockNumber(), last = d->findBlock(std::max(c.selectionStart(), c.selectionEnd() - 1)).blockNumber();
    c.beginEditBlock();
    int k = 0;
    for (int i = first; i <= last; ++i) {
        const QTextBlock b = d->findBlockByNumber(i);
        const QString t = b.text();
        if (first != last && isSignLine(t)) continue;
        QTextCursor q(b);
        fn(q, t, k++);
    }
    c.endEditBlock();
}

void WriterWindow::heading(int level) {
    onLines(m_edit, [&](QTextCursor& q, const QString& t, int) {
        if (const auto m = headingRe().match(t); m.hasMatch()) q.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor, int(m.capturedLength()));
        else if (const auto k = markerRe().match(t); k.hasMatch() && level > 0 && !k.captured(2)[0].isLetterOrNumber()) q.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor, int(k.capturedLength()));
        q.insertText(level > 0 ? QString(level, '#') + ' ' : QString());
    });
}

void WriterWindow::list(QChar kind) {
    onLines(m_edit, [&](QTextCursor& q, const QString& t, int n) {
        const auto m = markerRe().match(t);
        const QString mark = kind == '-' ? QStringLiteral("-") : kind == '1' ? QString::number(n + 1) + '.' : compose::hebrewNumber(n + 1) + '.';
        if (m.hasMatch()) q.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor, int(m.capturedLength()));
        const bool off = m.hasMatch() && m.captured(2) == mark;  // pressed again: ordinary text
        q.insertText(off ? QString() : mark + ' ');
    });
}

// {align=center} on a line before the paragraph; what else is said there stays
void WriterWindow::align(const QString& how) {
    m_edit->setFocus();
    QTextBlock b = m_edit->textCursor().block();
    if (isOptions(b.text()) && b.next().isValid()) b = b.next();
    while (b.previous().isValid() && !b.previous().text().trimmed().isEmpty() && !isOptions(b.previous().text()) && !isSignLine(b.previous().text()) && !markerRe().match(b.text()).hasMatch()) b = b.previous();
    const bool plain = how == QLatin1String("start") && m_parts.value(QStringLiteral("justify"), QStringLiteral("yes")) != QLatin1String("yes");
    QTextCursor c = m_edit->textCursor();
    c.beginEditBlock();
    if (b.previous().isValid() && isOptions(b.previous().text())) {
        QString o = b.previous().text().trimmed();
        static const QRegularExpression old(QStringLiteral("\\s*\\balign=(\"[^\"]*\"|[^\\s}]+)"));
        o.remove(old);
        o = o.mid(1, o.size() - 2).trimmed();
        if (!plain) o = (QStringLiteral("align=") + how + ' ' + o).trimmed();
        QTextCursor q(b.previous());
        q.select(QTextCursor::LineUnderCursor);
        if (o.isEmpty()) {
            q.removeSelectedText();
            q.deleteChar();
        } else q.insertText('{' + o + '}');
    } else if (!plain) {
        QTextCursor q(b);
        q.insertText(QStringLiteral("{align=%1}\n").arg(how));
    }
    c.endEditBlock();
}

void WriterWindow::insertInline(const QString& text, int cursorBack) {
    m_edit->setFocus();
    QTextCursor c = m_edit->textCursor();
    if (c.hasSelection()) c.setPosition(c.selectionEnd());
    c.insertText(text);
    c.movePosition(QTextCursor::PreviousCharacter, QTextCursor::MoveAnchor, cursorBack);
    m_edit->setTextCursor(c);
}

// something that stands by itself, with an empty line before it and after it
void WriterWindow::insertBlock(const QString& text, int cursorBack) {
    m_edit->setFocus();
    QTextCursor c = m_edit->textCursor();
    if (c.hasSelection()) c.setPosition(c.selectionEnd());
    c.beginEditBlock();
    const bool empty = c.block().text().trimmed().isEmpty();
    if (!empty && !c.atBlockStart()) c.movePosition(QTextCursor::EndOfBlock);
    QString s = text;
    if (empty) {
        c.movePosition(QTextCursor::StartOfBlock);
        c.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
        if (c.block().previous().isValid() && !c.block().previous().text().trimmed().isEmpty()) s.prepend('\n');
    } else if (!c.atBlockStart()) s.prepend(QStringLiteral("\n\n"));
    else if (c.block().previous().isValid() && !c.block().previous().text().trimmed().isEmpty()) s.prepend('\n');
    c.insertText(s);
    const int at = c.position() - cursorBack;
    const QTextBlock next = c.block().next();
    if (!c.atBlockEnd()) c.insertText(QStringLiteral("\n\n"));
    else if (!next.isValid()) c.insertText(QStringLiteral("\n\n"));
    else if (!next.text().trimmed().isEmpty()) c.insertText(QStringLiteral("\n"));
    c.endEditBlock();
    if (cursorBack > 0) c.setPosition(at);
    else if (c.atBlockEnd() && c.block().text() == text.section('\n', -1) && c.block().next().isValid()) c.movePosition(QTextCursor::NextBlock);
    m_edit->setTextCursor(c);
    m_edit->ensureCursorVisible();
}

void WriterWindow::insertTable() {
    QDialog d(this);
    d.setWindowTitle(tr("Table"));
    auto* form = new QFormLayout(&d);
    auto* cols = new QSpinBox(&d);
    cols->setRange(1, 12);
    cols->setValue(3);
    auto* rows = new QSpinBox(&d);
    rows->setRange(1, 200);
    rows->setValue(4);
    auto* caption = new QLineEdit(&d);
    auto* head = new QCheckBox(tr("The first row is a heading"), &d);
    head->setChecked(true);
    form->addRow(tr("&Columns:"), cols);
    form->addRow(tr("&Rows:"), rows);
    form->addRow(tr("&Name of the table (not needed):"), caption);
    form->addRow(head);
    auto* tip = new QLabel(tr("In the text, the cells stand between the signs | |. The Tab key goes from cell to cell, and Enter adds a row."), &d);
    tip->setWordWrap(true);
    form->addRow(tip);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
    form->addRow(bb);
    connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    if (d.exec() != QDialog::Accepted) return;
    QString s;
    if (!caption->text().trimmed().isEmpty()) s = QStringLiteral("{caption=\"%1\"}\n").arg(caption->text().trimmed().replace('"', QString::fromUtf8("״")));
    const int n = cols->value();
    int left = rows->value();
    const qsizetype before = s.size();
    if (head->isChecked()) {
        s += '|';
        for (int i = 0; i < n; ++i) s += ' ' + tr("Heading %1").arg(i + 1) + QStringLiteral(" |");
        s += QStringLiteral("\n|") + QStringLiteral("---|").repeated(n) + '\n';
        --left;
    }
    for (int i = 0; i < left; ++i) s += '|' + QStringLiteral("  |").repeated(n) + (i + 1 < left ? "\n" : "");
    while (s.endsWith('\n')) s.chop(1);
    insertBlock(s, int(s.size() - before) - 2);
    // the first cell is selected
    QTextCursor c = m_edit->textCursor();
    const int e = int(c.block().text().indexOf('|', c.positionInBlock()));
    if (e > 0) c.setPosition(c.block().position() + std::max(c.positionInBlock(), e - 1), QTextCursor::KeepAnchor);
    m_edit->setTextCursor(c);
}

QString WriterWindow::takePicture(const QString& file) {
    const QFileInfo fi(file);
    static const QRegularExpression bad(QStringLiteral("[\\[\\](){}\\\\/:*?\"<>|]"));
    const QString base = fi.completeBaseName().replace(bad, QStringLiteral("-")).left(80).trimmed();
    QString name = (base.isEmpty() ? QStringLiteral("picture") : base) + '.' + fi.suffix().toLower();
    for (int k = 2; QFileInfo::exists(m_dir + '/' + name); ++k) name = QStringLiteral("%1-%2.%3").arg(base).arg(k).arg(fi.suffix().toLower());
    if (QImageReader(file).canRead() && QFile::copy(file, m_dir + '/' + name)) return name;
    QMessageBox::warning(this, tr("Picture"), tr("This picture cannot be opened: %1").arg(shownPath(file)));
    return {};
}

void WriterWindow::insertPicture() {
    const QString f = QFileDialog::getOpenFileName(this, tr("Choose a picture"), Settings::instance().lastDirectory(), tr("Images (*.png *.jpg *.jpeg *.bmp *.gif *.tif *.tiff *.webp *.svg)"));
    if (f.isEmpty()) return;
    Settings::instance().setLastDirectory(QFileInfo(f).absolutePath());
    const QString name = takePicture(f);
    if (name.isEmpty()) return;
    bool ok = false;
    const QString what = QInputDialog::getText(this, tr("Picture"), tr("What is seen in the picture? (for people who cannot see it; it is not printed)"), QLineEdit::Normal, {}, &ok);
    insertBlock(QStringLiteral("![](%1){width=%2mm%3}").arg(name, QString::number(m_edit->widthOf(name)), ok && !what.trimmed().isEmpty() ? QStringLiteral(" alt=\"%1\"").arg(what.trimmed().replace('"', QString::fromUtf8("״"))) : QString()));
}

void WriterWindow::insertField(const QString& kind) {
    bool ok = false;
    QString name = QInputDialog::getText(this, tr("Field to fill in"), tr("What is written in this field? (for example: first name)"), QLineEdit::Normal, {}, &ok).trimmed();
    if (!ok) return;
    name.replace('"', QString::fromUtf8("״"));
    if (name.isEmpty()) name = tr("Field");
    if (kind == QLatin1String("digits")) {
        const int n = QInputDialog::getInt(this, tr("Field to fill in"), tr("How many digits?"), 9, 2, 30, 1, &ok);
        if (!ok) return;
        return insertInline(QStringLiteral("{digits name=\"%1\" n=%2}").arg(name).arg(n));
    }
    insertInline(kind == QLatin1String("check") ? QStringLiteral("{check name=\"%1\"} ").arg(name) : QStringLiteral("{field name=\"%1\" w=50mm} ").arg(name));
}

void WriterWindow::insertLink() {
    bool ok = false;
    const QTextCursor c = m_edit->textCursor();
    const QString words = c.selectedText();
    QString to = QInputDialog::getText(this, tr("Link"), tr("The address, or # and the words of a heading in this document:"), QLineEdit::Normal, QStringLiteral("https://"), &ok).trimmed();
    if (!ok || to.isEmpty() || to == QLatin1String("https://")) return;
    if (!to.startsWith('#') && !to.contains(QLatin1String(":"))) to.prepend(to.contains('@') ? QStringLiteral("mailto:") : QStringLiteral("https://"));
    QTextCursor q = c;
    q.insertText(QStringLiteral("[%1](%2)").arg(words.isEmpty() ? to.section(':', -1).remove(QStringLiteral("//")).remove('#') : words, to));
    m_edit->setTextCursor(q);
    m_edit->setFocus();
}

void WriterWindow::insertSymbol() {
    QDialog d(this);
    d.setWindowTitle(tr("Formula, symbol or graph"));
    auto* lay = new QVBoxLayout(&d);
    auto* tabs = new QTabWidget(&d);
    lay->addWidget(tabs, 1);
    const qreal dpr = devicePixelRatioF();
    const QColor paper(Qt::white);
    auto page = [&](const QString& name, QSize icon) {
        auto* l = new QListWidget(tabs);
        l->setAccessibleName(name);
        l->setViewMode(QListView::IconMode);
        l->setResizeMode(QListView::Adjust);
        l->setMovement(QListView::Static);
        l->setIconSize(icon);
        l->setSpacing(6);
        l->setWordWrap(true);
        tabs->addTab(l, name);
        connect(l, &QListWidget::itemDoubleClicked, &d, &QDialog::accept);
        return l;
    };
    auto put = [&](QListWidget* l, const QPixmap& pic, const QString& words, const QString& code) {
        auto* i = new QListWidgetItem(QIcon(pic), words, l);
        i->setData(Qt::UserRole, code);
        i->setData(Qt::AccessibleTextRole, words);
        i->setTextAlignment(Qt::AlignHCenter);
        i->setSizeHint(QSize(l->iconSize().width() + 24, l->iconSize().height() + fontMetrics().height() * 2 + 12));
    };
    auto canvas = [&](QSize s) {
        QPixmap p(s * dpr);
        p.setDevicePixelRatio(dpr);
        p.fill(paper);
        return p;
    };
    auto* formulas = page(tr("Formulas"), QSize(150, 60));
    for (const auto& [name, code] : {std::pair<QString, QString>{tr("Fraction"), "\\frac{a}{b}"}, {tr("Power"), "x^{2}"}, {tr("Index"), "V_{in}"}, {tr("Root"), "\\sqrt{a^2 + b^2}"},
                                     {tr("Ohm's law"), "V = I \\cdot R"}, {tr("Parallel resistors"), "R_T = \\frac{R_1 \\cdot R_2}{R_1 + R_2}"}, {tr("Voltage divider"), "V_{out} = V_{in} \\cdot \\frac{R_2}{R_1 + R_2}"},
                                     {tr("Quadratic equation"), "x = \\frac{-b \\pm \\sqrt{b^2 - 4 a c}}{2 a}"}, {tr("Area of a circle"), "S = \\pi r^2"}, {tr("Average"), "\\text{avg} = \\frac{\\sum x}{n}"},
                                     {tr("Percent"), "p = \\frac{a}{b} \\cdot 100%"}, {tr("Power, electric"), "P = V \\cdot I = \\frac{V^2}{R}"}}) {
        QPixmap p = canvas(formulas->iconSize());
        QPainter pt(&p);
        pt.setRenderHint(QPainter::Antialiasing);
        const auto f = drawing::Formula::parse(code, QFont(QStringLiteral("Cambria"), 14), &p);
        const double k = std::min(1.0, std::min((formulas->iconSize().width() - 8) / std::max(1.0, f->width), (formulas->iconSize().height() - 6) / std::max(1.0, f->ascent + f->descent)));
        pt.setPen(Qt::black);
        pt.translate((formulas->iconSize().width() - f->width * k) / 2, (formulas->iconSize().height() - (f->ascent + f->descent) * k) / 2 + f->ascent * k);
        pt.scale(k, k);
        f->draw(pt, 0, 0);
        put(formulas, p, name, code);
    }
    auto* symbols = page(tr("Electronic symbols and graphs"), QSize(120, 100));
    for (const auto& s : drawing::samples()) {
        QPixmap p = canvas(symbols->iconSize());
        QPainter pt(&p);
        pt.setRenderHint(QPainter::Antialiasing);
        const double k = std::min(symbols->iconSize().width() / s.size.width(), symbols->iconSize().height() / s.size.height());
        pt.translate((symbols->iconSize().width() - s.size.width() * k) / 2, 0);
        pt.scale(k, k);
        drawing::paint(pt, s.code, QFont(QStringLiteral("Segoe UI")));
        put(symbols, p, s.name, QStringLiteral("size %1 %2\n%3").arg(s.size.width()).arg(s.size.height()).arg(s.code));
    }
    auto* signs = page(tr("Signs"), QSize(44, 44));
    for (const QString& c : QString::fromUtf8("₪ € ° ± × ÷ ≈ ≠ ≤ ≥ < > √ ∞ π Ω µ Δ α β θ λ σ ω Σ ½ ¼ ¾ ² ³ ← → ↑ ↓ ↔ ✓ ✗ ★ • § © ® ™ – — … ־ ׳ ״").split(' ')) {
        QPixmap p = canvas(signs->iconSize());
        QPainter pt(&p);
        QFont f(QStringLiteral("Segoe UI Symbol"));
        f.setPixelSize(28);
        pt.setFont(f);
        pt.drawText(QRect(QPoint(), signs->iconSize()), Qt::AlignCenter, c);
        auto* i = new QListWidgetItem(QIcon(p), {}, signs);
        i->setData(Qt::UserRole, c);
        i->setData(Qt::AccessibleTextRole, c);
        i->setToolTip(c);
    }
    auto* say = new QLabel(tr("Choose, and change the letters and the numbers in the text afterwards."), &d);
    lay->addWidget(say);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
    bb->button(QDialogButtonBox::Ok)->setText(tr("Insert"));
    lay->addWidget(bb);
    connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    d.resize(720, 520);
    if (d.exec() != QDialog::Accepted) return;
    auto* l = qobject_cast<QListWidget*>(tabs->currentWidget());
    if (!l || !l->currentItem()) return;
    const QString code = l->currentItem()->data(Qt::UserRole).toString();
    if (l == signs) return insertInline(code);
    if (l == symbols) {
        if (inDrawing(m_edit->textCursor().block())) return insertInline(code.section('\n', 1) + '\n');  // into the drawing that is there
        return insertBlock(QStringLiteral("```draw {width=5cm alt=\"%1\"}\n%2\n```").arg(l->currentItem()->text(), code));
    }
    if (m_edit->textCursor().block().text().trimmed().isEmpty()) insertBlock(QStringLiteral("$$ ") + code + QStringLiteral(" $$"));
    else insertInline('$' + code + '$');
}

// ---- corrections that somebody marked on the PDF
void WriterWindow::showMarks() {
    if (m_marks.isEmpty()) return;
    m_marksList->clear();
    int left = 0;
    for (const Marked& m : std::as_const(m_marks)) {
        const proof::Comment& c = m.comment;
        auto cut = [](const QString& s) { const QString t = s.simplified(); return t.size() > 70 ? t.left(67) + QStringLiteral("...") : t; };
        QString what;
        switch (c.kind) {
        case proof::Kind::Replace: what = tr("Replace \"%1\" with \"%2\"").arg(cut(c.marked), cut(c.text)); break;
        case proof::Kind::Strike: what = tr("Delete \"%1\"").arg(cut(c.marked)) + (c.text.isEmpty() ? QString() : QStringLiteral(" (") + cut(c.text) + ')'); break;
        case proof::Kind::Insert: what = c.before.isEmpty() ? tr("Add \"%1\" before \"%2\"").arg(cut(c.text), cut(c.after)) : tr("Add \"%1\" after \"%2\"").arg(cut(c.text), cut(c.before)); break;
        default: what = c.marked.isEmpty() ? cut(c.text) : tr("About \"%1\": %2").arg(cut(c.marked), c.text.isEmpty() ? tr("(marked, without words)") : cut(c.text)); break;
        }
        if (!c.author.isEmpty()) what.prepend(c.author + QStringLiteral(": "));
        if (m_marksPlaced && !m.done) {
            if (c.kind == proof::Kind::Replace || c.kind == proof::Kind::Strike || c.kind == proof::Kind::Insert) {
                if (!m.change) what += QStringLiteral("  ") + tr("[the place was not found; do it by hand]");
                else if (!m.sure) what += QStringLiteral("  ") + tr("[these words are here more than once; see that this is the place]");
            }
        }
        auto* i = new QListWidgetItem((m.done ? QString::fromUtf8("✓ ") : QString()) + what, m_marksList);
        if (m.done) i->setForeground(palette().color(QPalette::Disabled, QPalette::Text));
        else ++left;
    }
    m_marksSay->setText(left == 0 ? tr("All the corrections from the PDF were dealt with.") : tr("%n correction(s) came with the PDF:", nullptr, left));
    m_takeAll->setEnabled(m_marksPlaced && std::any_of(m_marks.begin(), m_marks.end(), [](const Marked& m) { return !m.done && m.change && m.sure; }));
    m_take->setEnabled(false);
    m_leave->setEnabled(false);
    m_marksBox->show();
}

// (once, while the text is still the one that the PDF was written from; then they move with the text)
void WriterWindow::placeMarks() {
    m_marksPlaced = true;
    QVector<proof::Comment> comments;
    for (const Marked& m : std::as_const(m_marks)) comments << m.comment;
    const auto found = compose::locate(m_edit->toPlainText(), m_shownBodyLine, m_places, m_clauses, comments);
    const int end = m_edit->document()->characterCount() - 1;
    for (int k = 0; k < m_marks.size() && k < found.size(); ++k) {
        QTextCursor c(m_edit->document());
        c.setPosition(std::clamp(found[k].from, 0, end));
        c.setPosition(std::clamp(found[k].to, 0, end), QTextCursor::KeepAnchor);
        m_marks[k].at = c;
        m_marks[k].put = found[k].put;
        m_marks[k].change = found[k].change;
        m_marks[k].sure = found[k].sure;
    }
    showMarks();
    nextMark();
}

void WriterWindow::nextMark() {
    for (int k = 0; k < m_marks.size(); ++k)
        if (!m_marks[k].done) return m_marksList->setCurrentRow(k);
}

void WriterWindow::takeMark(int k) {
    if (k < 0 || k >= m_marks.size() || m_marks[k].done) return;
    Marked& m = m_marks[k];
    if (m.change) {
        m.at.beginEditBlock();
        m.at.insertText(m.put);
        renumber(m_edit->document(), m.at.block());
        m.at.endEditBlock();
    }
    m.done = true;
    showMarks();
    nextMark();
}

void WriterWindow::leaveMark(int k) {
    if (k < 0 || k >= m_marks.size()) return;
    m_marks[k].done = true;
    showMarks();
    nextMark();
}

// ---- the text is read once more
void WriterWindow::review() {
    const auto found = compose::review(source());
    const int body = int(m_parts.settings.size()) + 3;
    m_review->clear();
    m_reviewAt.clear();
    for (const auto& p : found) {
        const QTextBlock b = m_edit->document()->findBlockByNumber(std::max(0, p.line - body));
        if (!b.isValid()) continue;
        m_reviewAt << QTextCursor(b);
        auto* i = new QListWidgetItem(p.text, m_review);
        i->setToolTip(b.text().left(120));
    }
    m_reviewSays->setText(found.isEmpty() ? tr("Nothing was found. It is still worth reading it once yourself.") : tr("%n thing(s) to look at:", nullptr, int(found.size())));
    m_review->setVisible(!found.isEmpty());
    m_reviewBox->show();
    if (!found.isEmpty()) m_review->setFocus();
}

// ---- "as said in clause 7.2": the number of a clause, that stays right when the clauses move
void WriterWindow::insertClause() {
    if (m_clauses.isEmpty()) {
        if (QMessageBox::question(this, tr("Number of a clause"), tr("The clauses of this document are not numbered by Yeria. Number them (1, 1.1, 1.1.1)?"), QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes) != QMessageBox::Yes) return;
        m_parts.set(QStringLiteral("clauses"), QStringLiteral("yes"));
        changed();
        statusBar()->showMessage(tr("The clauses are numbered now. Choose the number again in a moment."), 8000);
        return;
    }
    QDialog d(this);
    d.setWindowTitle(tr("Number of a clause"));
    auto* lay = new QVBoxLayout(&d);
    lay->addWidget(new QLabel(tr("Which clause?"), &d));
    auto* search = new QLineEdit(&d);
    search->setPlaceholderText(tr("Words from the clause"));
    lay->addWidget(search);
    auto* l = new QListWidget(&d);
    l->setAccessibleName(tr("Clauses"));
    for (const auto& c : std::as_const(m_clauses)) l->addItem(QString(c.level * 4, QChar(' ')) + QChar(0x200F) + c.number + QStringLiteral("  ") + c.text.left(90));
    lay->addWidget(l, 1);
    const int here = m_edit->textCursor().blockNumber() + m_shownBodyLine;
    connect(search, &QLineEdit::textChanged, l, [l, here, this](const QString& t) {
        int shown = -1, best = 0;
        for (int i = 0; i < l->count(); ++i) {
            const bool on = l->item(i)->text().contains(t, Qt::CaseInsensitive);
            l->item(i)->setHidden(!on);
            if (!on) continue;
            // the one that is called so, before the ones that mention it; and not the clause that is being written
            const compose::Clause& c = m_clauses[i];
            const int rank = c.line == here ? 1 : c.text.compare(t, Qt::CaseInsensitive) == 0 ? 4 : c.text.startsWith(t, Qt::CaseInsensitive) ? 3 : 2;
            if (rank > best) best = rank, shown = i;
        }
        if (shown >= 0) l->setCurrentRow(shown);
    });
    l->setCurrentRow(0);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
    lay->addWidget(bb);
    connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    connect(l, &QListWidget::itemDoubleClicked, &d, &QDialog::accept);
    d.resize(560, 460);
    if (d.exec() != QDialog::Accepted || l->currentRow() < 0) return;
    const compose::Clause c = m_clauses[l->currentRow()];
    QString id = c.id;
    QTextCursor cur = m_edit->textCursor();
    cur.beginEditBlock();
    if (id.isEmpty()) {  // it gets a name, from its first words
        static const QRegularExpression word(QStringLiteral("[\\p{L}\\p{N}]+"));
        QStringList w;
        for (auto it = word.globalMatch(c.text); it.hasNext() && w.size() < 3;) w << it.next().captured();
        const QString base = w.isEmpty() ? QStringLiteral("clause") : w.join('-');
        id = base;
        auto taken = [&] { return std::any_of(m_clauses.begin(), m_clauses.end(), [&](const auto& x) { return x.id == id; }); };
        for (int k = 2; taken(); ++k) id = base + '-' + QString::number(k);
        QTextBlock b = m_edit->document()->findBlockByNumber(c.line - m_shownBodyLine);
        // (an item may go on in the lines after it)
        while (b.next().isValid() && b.next().text().startsWith(QLatin1String("  ")) && !b.next().text().trimmed().isEmpty() && !markerRe().match(b.next().text()).hasMatch()) b = b.next();
        QTextCursor q(b);
        q.movePosition(QTextCursor::EndOfBlock);
        const bool here = q.position() == cur.position();
        q.insertText(QStringLiteral(" {id=%1}").arg(id));
        if (here) cur.setPosition(q.position() - int(id.size()) - 6);
    }
    cur.insertText(QStringLiteral("[[%1]]").arg(id));
    cur.endEditBlock();
    m_edit->setTextCursor(cur);
    m_edit->setFocus();
}

void WriterWindow::find() {
    m_edit->setFocus();
    if (m_found.isEmpty()) {
        bool ok = false;
        const QString s = QInputDialog::getText(this, tr("Find"), tr("Words to find:"), QLineEdit::Normal, m_edit->textCursor().selectedText(), &ok);
        if (!ok || s.isEmpty()) return;
        m_found = s;
    }
    if (m_edit->find(m_found)) return;
    QTextCursor c = m_edit->textCursor();  // from the beginning again
    const QTextCursor was = c;
    c.movePosition(QTextCursor::Start);
    m_edit->setTextCursor(c);
    if (m_edit->find(m_found)) return;
    m_edit->setTextCursor(was);
    statusBar()->showMessage(tr("Not found: %1").arg(m_found), 5000);
}

void WriterWindow::showSigns() {
    QDialog d(this);
    d.setWindowTitle(tr("The signs"));
    auto* lay = new QVBoxLayout(&d);
    auto* b = new QTextBrowser(&d);
    QTextOption way = b->document()->defaultTextOption();
    way.setTextDirection(QApplication::layoutDirection());
    b->document()->setDefaultTextOption(way);
    const QVector<QPair<QString, QString>> rows{
        {tr("An empty line"), tr("a new paragraph (Enter puts it by itself)")},
        {QStringLiteral("# "), tr("a heading; ## a smaller one")},
        {tr("**words**"), tr("bold")},
        {tr("*words*"), tr("italic")},
        {tr("__words__"), tr("underlined")},
        {tr("- words"), tr("an item of a list; also 1. or a letter and a dot")},
        {tr("^[words]"), tr("a footnote")},
        {tr("| cell | cell |"), tr("a row of a table; |---|---| under the headings")},
        {QStringLiteral("$V_{in}$"), tr("a formula in the line; $$ ... $$ in the middle of the page")},
        {QStringLiteral("{align=center size=20}"), tr("on a line before a paragraph: how the paragraph looks")},
        {tr("{color=#b3261e}words{/}"), tr("only these words")},
        {QStringLiteral("\\"), tr("at the end of a line: a new line in the same paragraph (Shift+Enter)")},
        {QStringLiteral("---page---"), tr("a new page")},
        {QStringLiteral("[toc]"), tr("the table of contents")},
        {QStringLiteral("[[..]]"), tr("the number of a clause: Insert > Number of a clause")},
        {QStringLiteral("[columns 2]"), tr("two columns from here; [columns 1] one again")},
        {QStringLiteral("::: tip ... :::"), tr("a coloured box: tip, warn, calc or frame")},
        {QStringLiteral("{field name=\"..\"}"), tr("a field to fill in; {check ..} a box to tick; {digits ..} boxes for digits")},
        {QStringLiteral("\\*  \\$  \\{"), tr("the sign itself, as it is")},
    };
    QString html = QStringLiteral("<table cellpadding=6 width=100%>");
    for (const auto& [sign, words] : rows) {
        // (a table of rich text always goes from the left)
        const QString a = QStringLiteral("<td><b><span style='font-family:Consolas,\"Courier New\"'>&#x%1;%2&#x2069;</span></b></td>")
                              .arg(sign.startsWith('{') || sign.startsWith('\\') ? QStringLiteral("2066") : QStringLiteral("2068"), sign.toHtmlEscaped()),
                      b = QStringLiteral("<td>") + words.toHtmlEscaped() + QStringLiteral("</td>");
        html += QStringLiteral("<tr>") + (QApplication::isRightToLeft() ? b + a : a + b) + QStringLiteral("</tr>");
    }
    b->setHtml(QStringLiteral("<div dir='%1'>").arg(QApplication::isRightToLeft() ? "rtl" : "ltr") + html + QStringLiteral("</table></div>"));
    QFont f = b->font();
    f.setPointSizeF(f.pointSizeF() * 1.15);
    b->setFont(f);
    lay->addWidget(b);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Close, &d);
    bb->button(QDialogButtonBox::Close)->setText(tr("Close"));
    connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    lay->addWidget(bb);
    d.resize(760, 640);
    d.exec();
}

// ===================================================================== the page
void WriterWindow::pageSettings() {
    using compose::Parts;
    Parts& p = m_parts;
    QDialog d(this);
    d.setWindowTitle(tr("Page and font"));
    auto* lay = new QVBoxLayout(&d);
    auto* tabs = new QTabWidget(&d);
    lay->addWidget(tabs);
    auto page = [&](const QString& name) {
        auto* w = new QWidget(tabs);
        tabs->addTab(w, name);
        return new QFormLayout(w);
    };
    const bool rtl = isRtl();
    auto num = [&](QFormLayout* f, const QString& label, double from, double to, double step, double value, const QString& suffix = {}) {
        auto* s = new QDoubleSpinBox(&d);
        s->setRange(from, to);
        s->setSingleStep(step);
        s->setDecimals(step < 1 ? 2 : 1);
        s->setValue(value);
        s->setSuffix(suffix);
        f->addRow(label, s);
        return s;
    };
    auto choose = [&](QFormLayout* f, const QString& label, const QList<QPair<QString, QString>>& items, const QString& value) {
        auto* c = new QComboBox(&d);
        for (const auto& [v, words] : items) c->addItem(words, v);
        int at = c->findData(value, Qt::UserRole, Qt::MatchFixedString);
        if (at < 0) {
            c->addItem(value, value);
            at = c->count() - 1;
        }
        c->setCurrentIndex(at);
        f->addRow(label, c);
        return c;
    };
    auto text = [&](QFormLayout* f, const QString& label, const QString& key) {
        auto* e = new QLineEdit(p.value(key), &d);
        f->addRow(label, e);
        return e;
    };
    auto isYes = [&](const char* key, bool other) {
        const QString v = p.value(QLatin1String(key));
        return v.isEmpty() ? other : v == QLatin1String("yes") || v == QLatin1String("true") || v == QLatin1String("1") || v == QString::fromUtf8("כן");
    };
    auto check = [&](QFormLayout* f, const QString& label, bool on) {
        auto* c = new QCheckBox(label, &d);
        c->setChecked(on);
        f->addRow(c);
        return c;
    };

    auto* f1 = page(tr("Paper"));
    auto* paper = choose(f1, tr("&Paper:"), {{"A4", tr("A4 (ordinary paper)")}, {"A5", tr("A5 (half a page)")}, {"A3", "A3"}, {"B5", "B5"}, {"LETTER", tr("Letter (American)")}, {"170x240", tr("Book, 17 x 24 cm")}, {"140x210", tr("Book, 14 x 21 cm")}},
                         p.value(QStringLiteral("page"), QStringLiteral("A4")));
    QStringList m = p.value(QStringLiteral("margins"), QStringLiteral("22 20 22 20")).split(QRegularExpression(QStringLiteral("[ ,]+")), Qt::SkipEmptyParts);
    if (m.size() == 1) m = {m[0], m[0], m[0], m[0]};
    while (m.size() < 4) m << QStringLiteral("20");
    const QString mm = tr(" mm");
    auto* top = num(f1, tr("&Top margin:"), 0, 150, 1, m[0].toDouble(), mm);
    auto* bottom = num(f1, tr("&Bottom margin:"), 0, 150, 1, m[2].toDouble(), mm);
    auto* right = num(f1, tr("&Right margin:"), 0, 150, 1, m[1].toDouble(), mm);
    auto* left = num(f1, tr("&Left margin:"), 0, 150, 1, m[3].toDouble(), mm);
    auto* columns = choose(f1, tr("&Columns:"), {{"1", tr("One")}, {"2", tr("Two")}, {"3", tr("Three")}}, p.value(QStringLiteral("columns"), QStringLiteral("1")));
    auto* frame = choose(f1, tr("&Frame around the page:"), {{"", tr("None")}, {"line", tr("A line")}, {"double", tr("A double line")}}, p.value(QStringLiteral("frame")));

    auto* f2 = page(tr("Text"));
    auto font = [&](QFormLayout* f, const QString& label, const QString& key, const QString& other) {
        auto* c = new QFontComboBox(&d);
        onlyEmbeddable(c);
        c->setCurrentFont(QFont(p.value(key, other)));
        f->addRow(label, c);
        return c;
    };
    auto* family = font(f2, tr("&Font:"), QStringLiteral("font"), rtl ? QStringLiteral("David") : QStringLiteral("Cambria"));
    auto* size = num(f2, tr("&Size:"), 5, 72, 0.5, p.value(QStringLiteral("size"), QStringLiteral("12")).toDouble());
    auto* leading = num(f2, tr("&Line spacing:"), 0.9, 4, 0.05, p.value(QStringLiteral("leading"), QStringLiteral("1.45")).toDouble());
    auto* space = num(f2, tr("Space between &paragraphs:"), 0, 60, 1, p.value(QStringLiteral("space"), QStringLiteral("6")).toDouble(), tr(" pt"));
    auto* indent = num(f2, tr("&Indent of the first line:"), 0, 50, 1, p.value(QStringLiteral("indent"), QStringLiteral("0")).remove(QStringLiteral("mm")).toDouble(), mm);
    auto* noteFamily = font(f2, tr("Font of the foo&tnotes:"), QStringLiteral("note-font"), family->currentFont().family());
    auto* noteSize = num(f2, tr("Si&ze of the footnotes:"), 5, 40, 0.5, p.value(QStringLiteral("note-size"), QString::number(size->value() * 0.82)).toDouble());
    auto* justify = check(f2, tr("Both edges of the text are straight (&justified)"), isYes("justify", true));

    auto* f3 = page(tr("Headings"));
    auto* headFamily = font(f3, tr("&Font:"), QStringLiteral("heading-font"), family->currentFont().family());
    auto* headSize = num(f3, tr("&Size of a large heading:"), 8, 72, 1, p.value(QStringLiteral("heading1-size"), QString::number(size->value() * 1.75)).toDouble());
    QColor accent(p.value(QStringLiteral("accent"), QStringLiteral("#1f4e9e")));
    auto* colour = new QPushButton(Icons::colorSwatch(accent), tr("Choose..."), &d);
    colour->setAccessibleName(tr("Colour of the headings"));
    connect(colour, &QPushButton::clicked, &d, [&] {
        const QColor c = QColorDialog::getColor(accent, &d, tr("Colour of the headings"));
        if (!c.isValid()) return;
        accent = c;
        colour->setIcon(Icons::colorSwatch(c));
    });
    f3->addRow(tr("&Colour:"), colour);
    auto* centred = check(f3, tr("In the &middle of the line"), p.value(QStringLiteral("heading-align")) == QLatin1String("center"));
    auto* rule = check(f3, tr("A line &under a large heading"), isYes("heading-rule", false));
    auto* clauses = check(f3, tr("Number the &clauses by themselves, as in a contract (1, 1.1, 1.1.1)"), isYes("clauses", false));
    auto* own = check(f3, tr("Every large heading begins a new &page"), isYes("chapter-break", false));

    auto* f4 = page(tr("Page numbers and header"));
    const QString hebrew = QString::fromUtf8("א");
    const QString foot[3] = {QStringLiteral("footer-right"), QStringLiteral("footer-center"), QStringLiteral("footer-left")};
    QString where = QStringLiteral("none");
    for (const QString& k : foot)
        if (p.value(k).contains(QLatin1String("{page}"))) where = k;
    if (std::none_of(p.settings.begin(), p.settings.end(), [](const auto& x) { return x.first.startsWith(QLatin1String("footer-")) || x.first == QLatin1String("header-right") || x.first == QLatin1String("header-center") || x.first == QLatin1String("header-left"); }))
        where = foot[1];  // (what is not said: a number in the middle)
    auto* numbers = choose(f4, tr("Page &number:"), {{"none", tr("None")}, {"footer-center", tr("At the bottom, in the middle")}, {"footer-right", tr("At the bottom, on the right")}, {"footer-left", tr("At the bottom, on the left")}}, where);
    auto* kind = choose(f4, tr("&Kind of numbers:"), {{"", QStringLiteral("1, 2, 3")}, {hebrew, QString::fromUtf8("א, ב, ג")}}, p.value(QStringLiteral("numbers")));
    auto* hr = text(f4, tr("Header, on the &right:"), QStringLiteral("header-right"));
    auto* hc = text(f4, tr("Header, in the &middle:"), QStringLiteral("header-center"));
    auto* hl = text(f4, tr("Header, on the &left:"), QStringLiteral("header-left"));
    auto* hint = new QLabel(tr("{title} is the name of the document, and {chapter} the heading of the page."), &d);
    hint->setWordWrap(true);
    f4->addRow(hint);
    auto* hrule = check(f4, tr("A line under the &header"), isYes("header-rule", false));
    auto* notes = check(f4, tr("&Footnotes with letters instead of numbers"), p.value(QStringLiteral("notes")) == hebrew);
    if (!rtl) notes->hide(), kind->setEnabled(false);

    auto* f5 = page(tr("About the document"));
    auto* title = text(f5, tr("&Name:"), QStringLiteral("title"));
    auto* author = text(f5, tr("&Author:"), QStringLiteral("author"));
    auto* subject = text(f5, tr("&Subject:"), QStringLiteral("subject"));
    auto* lang = choose(f5, tr("&Language:"), {{"he", QString::fromUtf8("עברית")}, {"en", "English"}, {"ru", QString::fromUtf8("Русский")}}, p.value(QStringLiteral("lang"), QStringLiteral("he")));

    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
    lay->addWidget(bb);
    connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    d.resize(std::max(d.sizeHint().width(), tabs->tabBar()->sizeHint().width() + 60), d.sizeHint().height());
    const double headWas = headSize->value(), noteWas = noteSize->value();
    const QString noteFontWas = noteFamily->currentFont().family();
    const QString headFontWas = headFamily->currentFont().family();
    if (d.exec() != QDialog::Accepted) return;

    auto yn = [](bool on) { return on ? QStringLiteral("yes") : QStringLiteral("no"); };
    auto n = [](double v) { return QString::number(v); };
    p.set(QStringLiteral("page"), paper->currentData().toString());
    p.set(QStringLiteral("margins"), QStringList{n(top->value()), n(right->value()), n(bottom->value()), n(left->value())}.join(' '));
    p.set(QStringLiteral("columns"), columns->currentData().toString() == QLatin1String("1") ? QString() : columns->currentData().toString());
    p.set(QStringLiteral("frame"), frame->currentData().toString());
    p.set(QStringLiteral("font"), family->currentFont().family());
    p.set(QStringLiteral("size"), n(size->value()));
    p.set(QStringLiteral("leading"), n(leading->value()));
    p.set(QStringLiteral("space"), n(std::max(0.1, space->value())));
    p.set(QStringLiteral("indent"), indent->value() > 0 ? n(indent->value()) : QString());
    if (noteFamily->currentFont().family() != noteFontWas) p.set(QStringLiteral("note-font"), noteFamily->currentFont().family());
    if (std::abs(noteSize->value() - noteWas) > 0.01) p.set(QStringLiteral("note-size"), n(noteSize->value()));
    p.set(QStringLiteral("justify"), yn(justify->isChecked()));
    if (headFamily->currentFont().family() != headFontWas) p.set(QStringLiteral("heading-font"), headFamily->currentFont().family());
    if (std::abs(headSize->value() - headWas) > 0.01) p.set(QStringLiteral("heading1-size"), n(headSize->value()));
    p.set(QStringLiteral("accent"), accent.name());
    p.set(QStringLiteral("heading-align"), centred->isChecked() ? QStringLiteral("center") : QString());
    p.set(QStringLiteral("heading-rule"), rule->isChecked() ? yn(true) : QString());
    p.set(QStringLiteral("chapter-break"), own->isChecked() ? yn(true) : QString());
    p.set(QStringLiteral("clauses"), clauses->isChecked() ? yn(true) : QString());
    const QString to = numbers->currentData().toString();
    if (to != where || to == foot[1]) {
        for (const QString& k : foot)
            if (p.value(k).contains(QLatin1String("{page}"))) p.set(k, {});
        if (to == QLatin1String("none")) p.set(QStringLiteral("footer-center"), QStringLiteral(" "));
        else p.set(to, QStringLiteral("{page}"));
    }
    p.set(QStringLiteral("numbers"), kind->currentData().toString());
    p.set(QStringLiteral("header-right"), hr->text().trimmed());
    p.set(QStringLiteral("header-center"), hc->text().trimmed());
    p.set(QStringLiteral("header-left"), hl->text().trimmed());
    p.set(QStringLiteral("header-rule"), hrule->isChecked() ? yn(true) : QString());
    p.set(QStringLiteral("notes"), notes->isChecked() ? hebrew : QString());
    p.set(QStringLiteral("title"), title->text().trimmed());
    p.set(QStringLiteral("author"), author->text().trimmed());
    p.set(QStringLiteral("subject"), subject->text().trimmed());
    p.set(QStringLiteral("lang"), lang->currentData().toString());
    setPath(m_path);
    setDirection();
    changed();
}

}  // namespace yeria
