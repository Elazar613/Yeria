#include "ui/WriterWindow.h"

#include "app/Icons.h"
#include "app/Settings.h"
#include "app/ShownPath.h"
#include "core/ComposeMarks.h"
#include "core/Drawing.h"
#include "core/PdfDocument.h"
#include "ui/Busy.h"
#include "ui/FontChoice.h"
#include "ui/PdfView.h"
#include "ui/WritingPage.h"

#include <QtConcurrent/QtConcurrentRun>

#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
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
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScrollBar>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStatusBar>
#include <QTabBar>
#include <QTabWidget>
#include <QTextBlock>
#include <QTextTable>
#include <QToolBar>
#include <QToolButton>
#include <QUuid>
#include <QVBoxLayout>
#include <QWidgetAction>

#include <functional>

namespace yeria {

namespace cp = compose::page;

namespace {

// ---- how many columns and rows: the mouse goes over the squares, and the table is seen on the page meanwhile
class TableGrid : public QWidget {
public:
    std::function<void(int, int)> onHover, onChoose;

    explicit TableGrid(QWidget* parent) : QWidget(parent) {
        setMouseTracking(true);
        setFocusPolicy(Qt::StrongFocus);
        setAccessibleName(QCoreApplication::translate("yeria::WriterWindow", "Size of the table"));
        m_cell = std::max(22, fontMetrics().height() + 6);
    }
    QSize sizeHint() const override { return {kColumns * m_cell + 16, kRows * m_cell + 16 + fontMetrics().height() + 10}; }
    void clear() { m_c = m_r = 0, update(); }

protected:
    static constexpr int kColumns = 8, kRows = 8;
    int m_cell, m_c = 0, m_r = 0;

    QRect cell(int c, int r) const {
        const int x = isRightToLeft() ? width() - 8 - (c + 1) * m_cell : 8 + c * m_cell;
        return QRect(x, 12 + fontMetrics().height() + r * m_cell, m_cell - 3, m_cell - 3);
    }
    void set(int c, int r) {
        if (c == m_c && r == m_r) return;
        m_c = c, m_r = r;
        update();
        if (onHover) onHover(c, r);
    }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setPen(palette().color(QPalette::Text));
        p.drawText(QRect(8, 6, width() - 16, fontMetrics().height() + 2), Qt::AlignCenter,
                   m_c ? QCoreApplication::translate("yeria::WriterWindow", "%1 columns, %2 rows").arg(m_c).arg(m_r) : QCoreApplication::translate("yeria::WriterWindow", "Choose how many columns and rows"));
        const QColor on = palette().color(QPalette::Highlight);
        for (int r = 0; r < kRows; ++r)
            for (int c = 0; c < kColumns; ++c) {
                const bool in = c < m_c && r < m_r;
                p.setPen(in ? on.darker(120) : palette().color(QPalette::Mid));
                QColor fill = on;
                fill.setAlphaF(0.45f);
                p.setBrush(in ? QBrush(fill) : QBrush(palette().color(QPalette::Base)));
                p.drawRect(cell(c, r));
            }
    }
    void mouseMoveEvent(QMouseEvent* e) override {
        const QPoint q = e->position().toPoint();
        const int x = isRightToLeft() ? width() - 8 - q.x() : q.x() - 8, y = q.y() - 12 - fontMetrics().height();
        if (y < -4) return set(0, 0);
        set(std::clamp(x / m_cell + 1, 1, kColumns), std::clamp(y / m_cell + 1, 1, kRows));
    }
    void leaveEvent(QEvent*) override { set(0, 0); }
    void mouseReleaseEvent(QMouseEvent* e) override {
        mouseMoveEvent(e);
        if (m_c && onChoose) onChoose(m_c, m_r);
    }
    void keyPressEvent(QKeyEvent* e) override {
        const int ahead = isRightToLeft() ? Qt::Key_Left : Qt::Key_Right, back = isRightToLeft() ? Qt::Key_Right : Qt::Key_Left;
        if (e->key() == ahead) set(std::min(m_c + 1, kColumns), std::max(1, m_r));
        else if (e->key() == back) set(std::max(m_c - 1, 1), std::max(1, m_r));
        else if (e->key() == Qt::Key_Down) set(std::max(1, m_c), std::min(m_r + 1, kRows));
        else if (e->key() == Qt::Key_Up) set(std::max(1, m_c), std::max(m_r - 1, 1));
        else if ((e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter || e->key() == Qt::Key_Space) && m_c) onChoose(m_c, m_r);
        else QWidget::keyPressEvent(e);
    }
};

// ---- a menu of pictures: how each choice looks is seen in it, and on the page while the mouse is over it
class Gallery : public QWidget {
public:
    struct Card {
        QString name;
        std::function<void(QPainter&, const QRectF&)> draw;
    };
    std::function<void(int)> onHover, onChoose;  // (-1: none)
    int current = -1;                            // the one that it is now

    Gallery(QWidget* parent, const QString& name, QVector<Card> cards, int columns, QSize card) : QWidget(parent), m_cards(std::move(cards)), m_columns(columns), m_card(card) {
        setMouseTracking(true);
        setFocusPolicy(Qt::StrongFocus);
        setAccessibleName(name);
    }
    QSize sizeHint() const override {
        const int rows = (int(m_cards.size()) + m_columns - 1) / m_columns;
        return {m_columns * (m_card.width() + 8) + 8, rows * (m_card.height() + 8) + 8};
    }
    void clear() { m_at = -1, update(); }

protected:
    QVector<Card> m_cards;
    int m_columns, m_at = -1;
    QSize m_card;

    QRect place(int i) const {
        const int c = i % m_columns, r = i / m_columns, w = (width() - 8) / m_columns;
        return QRect(isRightToLeft() ? width() - (c + 1) * w : 8 + c * w, 8 + r * (m_card.height() + 8), w - 8, m_card.height());
    }
    int at(const QPoint& p) const {
        for (int i = 0; i < m_cards.size(); ++i)
            if (place(i).adjusted(-3, -3, 3, 3).contains(p)) return i;
        return -1;
    }
    void set(int i) {
        if (i == m_at) return;
        m_at = i;
        if (i >= 0) setAccessibleDescription(m_cards[i].name);
        update();
        if (onHover) onHover(i);
    }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        for (int i = 0; i < m_cards.size(); ++i) {
            const QRectF r = place(i);
            p.fillRect(r, Qt::white);
            p.save();
            p.setClipRect(r);
            m_cards[i].draw(p, r);
            p.restore();
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(i == m_at ? palette().color(QPalette::Highlight) : i == current ? palette().color(QPalette::Text) : palette().color(QPalette::Mid), i == m_at ? 3 : i == current ? 2 : 1));
            p.drawRect(r);
        }
    }
    void mouseMoveEvent(QMouseEvent* e) override { set(at(e->position().toPoint())); }
    void leaveEvent(QEvent*) override { set(-1); }
    void mouseReleaseEvent(QMouseEvent* e) override {
        if (const int i = at(e->position().toPoint()); i >= 0 && onChoose) onChoose(i);
    }
    void keyPressEvent(QKeyEvent* e) override {
        const int ahead = isRightToLeft() ? Qt::Key_Left : Qt::Key_Right, back = isRightToLeft() ? Qt::Key_Right : Qt::Key_Left, last = int(m_cards.size()) - 1;
        if (e->key() == ahead) set(std::min(m_at + 1, last));
        else if (e->key() == back) set(std::max(m_at - 1, 0));
        else if (e->key() == Qt::Key_Down) set(m_at < 0 ? 0 : std::min(m_at + m_columns, last));
        else if (e->key() == Qt::Key_Up) set(std::max(m_at - m_columns, 0));
        else if ((e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter || e->key() == Qt::Key_Space) && m_at >= 0) onChoose(m_at);
        else QWidget::keyPressEvent(e);
    }
};

// ---- the table as it will be, beside the numbers
class TablePicture : public QWidget {
public:
    TablePicture(QWidget* parent, const cp::Sheet& s) : QWidget(parent), m_s(s) { setMinimumSize(260, 230); }
    int columns = 3, rows = 4;
    bool head = false;
    QString name;

protected:
    cp::Sheet m_s;
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.fillRect(rect(), Qt::white);
        p.setPen(QColor("#9aa4ae"));
        p.drawRect(rect().adjusted(0, 0, -1, -1));
        QRectF r = QRectF(rect()).adjusted(16, 16, -16, -16);
        if (!name.isEmpty()) {
            p.setPen(QColor("#5b6875"));
            p.drawText(QRectF(r.left(), r.top(), r.width(), 18), (m_s.rtl ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignAbsolute, fontMetrics().elidedText(name, Qt::ElideRight, int(r.width())));
            r.setTop(r.top() + 22);
        }
        const double h = std::min(24.0, r.height() / rows), w = r.width() / columns;
        for (int i = 0; i < rows; ++i)
            for (int j = 0; j < columns; ++j) {
                const QRectF c(r.left() + j * w, r.top() + i * h, w, h);
                p.fillRect(c, head && i == 0 ? QColor("#ececec") : QColor(Qt::white));
                if (h > 1.5) p.setPen(QColor("#333333")), p.drawRect(c);
            }
    }
};

// ---- signs that are not on the keyboard
struct SignGroup {
    const char* name;
    const char* signs;
};
const SignGroup kSigns[] = {
    {QT_TRANSLATE_NOOP("yeria::WriterWindow", "Common"), "₪ € $ £ ° % ‰ № § © ® ™ • · … – — ־ ׳ ״ „ “ ” ‘ ’ « » † ‡ ¶ ✓ ✗ ★ ☆ → ← ± × ÷ ½ ¼ ¾ ² ³"},
    {QT_TRANSLATE_NOOP("yeria::WriterWindow", "Mathematics"), "+ − ± ∓ × ÷ · ∗ = ≠ ≈ ≅ ≡ ∼ ∝ < > ≤ ≥ ≪ ≫ √ ∛ ∞ ∑ ∏ ∫ ∮ ∂ ∇ ∆ ∈ ∉ ⊂ ⊃ ⊆ ⊇ ∪ ∩ ∅ ∀ ∃ ¬ ∧ ∨ ⊕ ⊗ ∴ ∵ ∠ ∡ ⊥ ∥ △ ° ′ ″ ½ ⅓ ⅔ ¼ ¾ ⅕ ⅙ ⅛ ⅜ ⅝ ⅞ ⁰ ¹ ² ³ ⁴ ⁵ ⁶ ⁷ ⁸ ⁹ ⁿ ⁻ ₀ ₁ ₂ ₃ ₄ ₅ ₆ ₇ ₈ ₉"},
    {QT_TRANSLATE_NOOP("yeria::WriterWindow", "Greek letters"), "α β γ δ ε ζ η θ ι κ λ μ ν ξ ο π ρ σ ς τ υ φ χ ψ ω Α Β Γ Δ Ε Ζ Η Θ Ι Κ Λ Μ Ν Ξ Ο Π Ρ Σ Τ Υ Φ Χ Ψ Ω ϑ ϕ ϵ"},
    {QT_TRANSLATE_NOOP("yeria::WriterWindow", "Units and science"), "Ω kΩ MΩ µ µA µF µm °C °F K Å ℓ ℃ ℉ m² m³ cm² cm³ km² ‰ ⌀ ⚡ ℏ ∿ ⏚ ⎓ ℮ ♂ ♀ ☢ ☣ ⚗ ⚛"},
    {QT_TRANSLATE_NOOP("yeria::WriterWindow", "Arrows"), "← → ↑ ↓ ↔ ↕ ↖ ↗ ↘ ↙ ⇐ ⇒ ⇑ ⇓ ⇔ ↩ ↪ ↶ ↷ ↺ ↻ ➔ ➜ ➤ ⟵ ⟶ ⟷ ⇄ ⇆ ⤴ ⤵ ▲ ▼ ◀ ▶"},
    {QT_TRANSLATE_NOOP("yeria::WriterWindow", "Marks and shapes"), "✓ ✔ ✗ ✘ ☐ ☑ ☒ ■ □ ▪ ▫ ● ○ ◉ ◎ ◆ ◇ ◦ ▲ △ ▼ ▽ ★ ☆ ✦ ✱ ❖ ❤ ♥ ♦ ♣ ♠ ☎ ✉ ✂ ✎ ✍ ⌛ ⏰ ☀ ☁ ☂ ☺ ☹ ⚠ ℹ ♻ ⚖ ☞ ☜"},
    {QT_TRANSLATE_NOOP("yeria::WriterWindow", "Money"), "₪ $ € £ ¥ ¢ ₽ ₴ ₺ ₹ ₿ ƒ ₩ ₫ ₱"},
    {QT_TRANSLATE_NOOP("yeria::WriterWindow", "Hebrew and Jewish"), "־ ׳ ״ ׀ ׃ ׆ ײ ױ װ ﬡ ﬢ ﬣ ﬤ ﬥ ﬦ ﬧ ﬨ ﭏ ✡ 🕎 ﷲ ☪ ✝ ☮ ☯"},
    {QT_TRANSLATE_NOOP("yeria::WriterWindow", "Letters of other languages"), "à á â ã ä å æ ç è é ê ë ì í î ï ñ ò ó ô õ ö ø œ ù ú û ü ý ÿ ß š ž č ć đ ğ ı ł ń ř ş ț À Á Â Ä Å Æ Ç È É Ê Ë Í Î Ñ Ó Ô Ö Ø Œ Ú Û Ü Š Ž ¿ ¡ ª º"},
    {QT_TRANSLATE_NOOP("yeria::WriterWindow", "Circled numbers"), "① ② ③ ④ ⑤ ⑥ ⑦ ⑧ ⑨ ⑩ ⑪ ⑫ ⑬ ⑭ ⑮ ⑯ ⑰ ⑱ ⑲ ⑳ ❶ ❷ ❸ ❹ ❺ ❻ ❼ ❽ ❾ ❿ Ⅰ Ⅱ Ⅲ Ⅳ Ⅴ Ⅵ Ⅶ Ⅷ Ⅸ Ⅹ"},
};
// what a sign is called, for the search
QString signName(const QString& s) {
    static const QHash<QString, const char*> names{
        {"₪", QT_TRANSLATE_NOOP("yeria::WriterWindow", "shekel")}, {"€", QT_TRANSLATE_NOOP("yeria::WriterWindow", "euro")}, {"$", QT_TRANSLATE_NOOP("yeria::WriterWindow", "dollar")}, {"£", QT_TRANSLATE_NOOP("yeria::WriterWindow", "pound")},
        {"°", QT_TRANSLATE_NOOP("yeria::WriterWindow", "degree")}, {"‰", QT_TRANSLATE_NOOP("yeria::WriterWindow", "per thousand")}, {"№", QT_TRANSLATE_NOOP("yeria::WriterWindow", "number")}, {"§", QT_TRANSLATE_NOOP("yeria::WriterWindow", "section")},
        {"©", QT_TRANSLATE_NOOP("yeria::WriterWindow", "copyright")}, {"®", QT_TRANSLATE_NOOP("yeria::WriterWindow", "registered")}, {"™", QT_TRANSLATE_NOOP("yeria::WriterWindow", "trade mark")}, {"•", QT_TRANSLATE_NOOP("yeria::WriterWindow", "dot")},
        {"…", QT_TRANSLATE_NOOP("yeria::WriterWindow", "three dots")}, {"–", QT_TRANSLATE_NOOP("yeria::WriterWindow", "dash")}, {"—", QT_TRANSLATE_NOOP("yeria::WriterWindow", "long dash")}, {"־", QT_TRANSLATE_NOOP("yeria::WriterWindow", "Hebrew hyphen")},
        {"׳", QT_TRANSLATE_NOOP("yeria::WriterWindow", "geresh")}, {"״", QT_TRANSLATE_NOOP("yeria::WriterWindow", "gershayim")}, {"✓", QT_TRANSLATE_NOOP("yeria::WriterWindow", "check mark")}, {"✔", QT_TRANSLATE_NOOP("yeria::WriterWindow", "check mark")},
        {"✗", QT_TRANSLATE_NOOP("yeria::WriterWindow", "cross")}, {"✘", QT_TRANSLATE_NOOP("yeria::WriterWindow", "cross")}, {"★", QT_TRANSLATE_NOOP("yeria::WriterWindow", "star")}, {"☆", QT_TRANSLATE_NOOP("yeria::WriterWindow", "star")},
        {"→", QT_TRANSLATE_NOOP("yeria::WriterWindow", "arrow right")}, {"←", QT_TRANSLATE_NOOP("yeria::WriterWindow", "arrow left")}, {"↑", QT_TRANSLATE_NOOP("yeria::WriterWindow", "arrow up")}, {"↓", QT_TRANSLATE_NOOP("yeria::WriterWindow", "arrow down")},
        {"±", QT_TRANSLATE_NOOP("yeria::WriterWindow", "plus or minus")}, {"×", QT_TRANSLATE_NOOP("yeria::WriterWindow", "times")}, {"÷", QT_TRANSLATE_NOOP("yeria::WriterWindow", "divided by")}, {"≈", QT_TRANSLATE_NOOP("yeria::WriterWindow", "about equal")},
        {"≠", QT_TRANSLATE_NOOP("yeria::WriterWindow", "not equal")}, {"≤", QT_TRANSLATE_NOOP("yeria::WriterWindow", "less or equal")}, {"≥", QT_TRANSLATE_NOOP("yeria::WriterWindow", "greater or equal")}, {"√", QT_TRANSLATE_NOOP("yeria::WriterWindow", "root")},
        {"∞", QT_TRANSLATE_NOOP("yeria::WriterWindow", "infinity")}, {"∑", QT_TRANSLATE_NOOP("yeria::WriterWindow", "sum")}, {"∫", QT_TRANSLATE_NOOP("yeria::WriterWindow", "integral")}, {"½", QT_TRANSLATE_NOOP("yeria::WriterWindow", "half")},
        {"¼", QT_TRANSLATE_NOOP("yeria::WriterWindow", "quarter")}, {"¾", QT_TRANSLATE_NOOP("yeria::WriterWindow", "three quarters")}, {"²", QT_TRANSLATE_NOOP("yeria::WriterWindow", "squared")}, {"³", QT_TRANSLATE_NOOP("yeria::WriterWindow", "cubed")},
        {"Ω", QT_TRANSLATE_NOOP("yeria::WriterWindow", "ohm omega")}, {"µ", QT_TRANSLATE_NOOP("yeria::WriterWindow", "micro")}, {"π", QT_TRANSLATE_NOOP("yeria::WriterWindow", "pi")}, {"Δ", QT_TRANSLATE_NOOP("yeria::WriterWindow", "delta")},
        {"α", QT_TRANSLATE_NOOP("yeria::WriterWindow", "alpha")}, {"β", QT_TRANSLATE_NOOP("yeria::WriterWindow", "beta")}, {"⚠", QT_TRANSLATE_NOOP("yeria::WriterWindow", "warning")}, {"☎", QT_TRANSLATE_NOOP("yeria::WriterWindow", "telephone")},
        {"✉", QT_TRANSLATE_NOOP("yeria::WriterWindow", "letter envelope")}, {"❤", QT_TRANSLATE_NOOP("yeria::WriterWindow", "heart")}, {"✡", QT_TRANSLATE_NOOP("yeria::WriterWindow", "star of David")}, {"🕎", QT_TRANSLATE_NOOP("yeria::WriterWindow", "menorah")},
        {"☐", QT_TRANSLATE_NOOP("yeria::WriterWindow", "empty box")}, {"☑", QT_TRANSLATE_NOOP("yeria::WriterWindow", "checked box")}, {"✂", QT_TRANSLATE_NOOP("yeria::WriterWindow", "scissors")}, {"♥", QT_TRANSLATE_NOOP("yeria::WriterWindow", "heart")},
        {"∥", QT_TRANSLATE_NOOP("yeria::WriterWindow", "parallel")}, {"⊥", QT_TRANSLATE_NOOP("yeria::WriterWindow", "perpendicular")}, {"∠", QT_TRANSLATE_NOOP("yeria::WriterWindow", "angle")}, {"λ", QT_TRANSLATE_NOOP("yeria::WriterWindow", "lambda")},
        {"⌀", QT_TRANSLATE_NOOP("yeria::WriterWindow", "diameter")}, {"⚡", QT_TRANSLATE_NOOP("yeria::WriterWindow", "electricity lightning")}, {"¥", QT_TRANSLATE_NOOP("yeria::WriterWindow", "yen")}, {"₽", QT_TRANSLATE_NOOP("yeria::WriterWindow", "ruble")}};
    const char* n = names.value(s, nullptr);
    return n ? QCoreApplication::translate("yeria::WriterWindow", n) : QString();
}

QString quoted(QString s) { return s.trimmed().replace('"', QString::fromUtf8("״")).replace('\n', ' '); }

}  // namespace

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
    return new WriterWindow(list[kinds->currentRow()].source, newFolder());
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
    return w;
}

WriterWindow* WriterWindow::fromText(const QString& source, const QString& name) {
    auto* w = new WriterWindow(source, newFolder());
    if (w->m_parts.value(QStringLiteral("title")).isEmpty()) w->m_parts.set(QStringLiteral("title"), name);
    w->m_otherChange = true;
    w->changed();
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
        w->m_otherChange = true;
        w->setDirty(true);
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
    setWindowFlags(Qt::Widget);  // (a tab of Yeria's window)
    setAttribute(Qt::WA_DeleteOnClose);
    m_lock = std::make_unique<QLockFile>(m_dir + QLatin1Char('/') + QLatin1String(kLock));
    m_lock->setStaleLockTime(0);
    m_lock->tryLock(0);
    m_parts = compose::split(source);
    while (m_parts.body.startsWith('\n')) m_parts.body.remove(0, 1);

    auto* middle = new QWidget(this);
    auto* sl = new QVBoxLayout(middle);
    sl->setContentsMargins(0, 0, 0, 0);
    sl->setSpacing(0);
    m_stack = new QStackedWidget(middle);
    m_edit = new WritingPage(m_stack);
    m_edit->setAccessibleName(tr("The document"));
    m_edit->onImage = [this](const QImage& img) {
        const QString name = QStringLiteral("picture-%1.png").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss-zzz")));
        return img.save(m_dir + QLatin1Char('/') + name) ? name : QString();
    };
    // as large as it is at 150 points to the inch, and not more than the page takes well
    m_edit->widthOf = [this](const QString& name) { return std::clamp(int(QImageReader(m_dir + '/' + name).size().width() / 150.0 * 25.4), 10, std::max(20, int(m_edit->sheet().inner() / 72 * 25.4 * 0.75))); };
    m_edit->onImageFile = [this](const QString& file) { return takePicture(file); };
    m_edit->onThingMenu = [this](QMenu* m, int at) { thingMenu(m, at); };
    m_edit->onWordsMenu = [this](QMenu* m) { wordsMenu(m); };
    m_edit->load(m_parts, m_dir);
    m_stack->addWidget(m_edit);
    m_view = new PdfView(m_stack);
    m_view->setAccessibleName(tr("The pages"));
    m_view->setTool(PdfView::Tool::Hand);
    m_stack->addWidget(m_view);
    sl->addWidget(m_stack, 1);
    m_problems = new QListWidget(middle);
    m_problems->setAccessibleName(tr("What was not understood"));
    m_problems->setMaximumHeight(fontMetrics().height() * 4);
    m_problems->setWordWrap(true);
    m_problems->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_problems->hide();
    sl->addWidget(m_problems);
    m_reviewBox = new QWidget(middle);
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
        const QTextBlock b = m_reviewAt[k].block();
        select(b.position(), b.position() + b.length() - 1);
        m_edit->setFocus();
    });
    connect(m_review, &QListWidget::itemActivated, m_review, &QListWidget::itemClicked);
    m_marksBox = new QWidget(middle);
    auto* ml = new QVBoxLayout(m_marksBox);
    ml->setContentsMargins(6, 4, 6, 4);
    m_marksSay = new QLabel(m_marksBox);
    m_marksSay->setFont(rf);
    m_marksSay->setWordWrap(true);
    ml->addWidget(m_marksSay);
    m_marksList = new QListWidget(m_marksBox);
    m_marksList->setAccessibleName(tr("Corrections from the PDF"));
    m_marksList->setWordWrap(true);
    m_marksList->setMaximumHeight(fontMetrics().height() * 9);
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
        showPages(false);
        select(m_marks[k].at.selectionStart(), m_marks[k].at.selectionEnd());
    });
    setCentralWidget(middle);
    m_count = new QLabel(this);
    statusBar()->setSizeGripEnabled(false);
    statusBar()->addPermanentWidget(m_count);

    createBar();
    setPath({});
    const double z = Settings::instance().raw().value("write/zoom", 0).toDouble();
    if (z > 0) m_edit->setZoom(z);
    else QTimer::singleShot(0, m_edit, [this] { m_edit->fitWidth(); });

    m_later.setSingleShot(true);
    m_later.setInterval(350);
    connect(&m_later, &QTimer::timeout, this, &WriterWindow::typeset);
    connect(&m_work, &QFutureWatcherBase::finished, this, &WriterWindow::typesetDone);
    m_keep.setInterval(15000);
    connect(&m_keep, &QTimer::timeout, this, &WriterWindow::keepCopy);
    m_keep.start();
    // (a red line under a word is also a change of the document, but not of its words)
    m_revision = m_edit->document()->revision();
    m_edit->document()->setModified(false);
    connect(m_edit->document(), &QTextDocument::contentsChanged, this, [this] {
        if (m_revision == m_edit->document()->revision()) return;
        m_revision = m_edit->document()->revision();
        changed();
    });
    connect(m_edit, &WritingPage::looked, this, &WriterWindow::showState);
    connect(m_edit, &WritingPage::thingActivated, this, &WriterWindow::editThing);
    connect(m_edit, &WritingPage::zoomChanged, this, [](double z) { Settings::instance().raw().setValue("write/zoom", z); });
    connect(m_view, &PdfView::pageClicked, this, &WriterWindow::goTo);
    connect(m_problems, &QListWidget::itemActivated, this, [this](QListWidgetItem* i) {
        const int line = i->data(Qt::UserRole).toInt();
        if (line < 0) return;
        const int at = documentPlace(line);
        select(at, at);
        m_edit->setFocus();
    });
    connect(m_problems, &QListWidget::itemClicked, m_problems, &QListWidget::itemActivated);
    setFocusProxy(m_edit);
    m_edit->setFocus();
    showState();
    typeset();
}

WriterWindow::~WriterWindow() {
    m_work.waitForFinished();
    m_view->setDocument(nullptr);
}

bool WriterWindow::m_edit_rtl() const { return m_edit->sheet().rtl; }

QString WriterWindow::source() const {
    compose::Parts p = m_parts;
    p.body = m_edit->text().body;
    return compose::join(p);
}

QString WriterWindow::name() const {
    const QString n = m_path.isEmpty() ? m_parts.value(QStringLiteral("title")) : QFileInfo(m_path).completeBaseName();
    return n.trimmed().isEmpty() ? tr("New document") : n;
}

void WriterWindow::setPath(const QString& path) {
    m_path = path;
    emit nameChanged();
}

void WriterWindow::setDirty(bool on) {
    if (on == m_dirty) return;
    m_dirty = on;
    emit nameChanged();
}

void WriterWindow::changed() {
    setDirty(m_otherChange || m_edit->document()->isModified());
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
    m_workText = m_edit->text();
    compose::Parts p = m_parts;
    p.body = m_workText.body;
    const QString s = compose::join(p);
    m_workBodyLine = int(m_parts.settings.size()) + 3;
    m_work.setFuture(QtConcurrent::run([s, o] { return compose::write(s, o); }));
}

int WriterWindow::documentPlace(int line) const { return m_shownText.documentAt(m_shownText.offsetOfLine(std::max(0, line - m_shownBodyLine))); }

void WriterWindow::typesetDone() {
    const compose::Result r = m_work.result();
    m_shownBodyLine = m_workBodyLine;
    m_shownText = m_workText;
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
        // where each page begins, on the page that is written on
        QHash<int, int> first;
        for (const auto& p : std::as_const(m_places))
            if (p.page > 0 && p.line >= m_shownBodyLine && (!first.contains(p.page) || p.line < first[p.page])) first.insert(p.page, p.line);
        QVector<QPair<int, int>> starts;
        for (auto it = first.constBegin(); it != first.constEnd(); ++it) starts << qMakePair(documentPlace(it.value()), it.key() + 1);
        m_edit->setPageStarts(starts);
        if (!m_marks.isEmpty() && !m_marksPlaced) placeMarks();
    }
    // what the pages could not be made of
    m_problems->clear();
    for (const auto& p : r.problems) {
        auto* i = new QListWidgetItem(p.text, m_problems);
        i->setData(Qt::UserRole, p.line >= m_shownBodyLine ? p.line : -1);
    }
    m_problems->setVisible(!r.problems.isEmpty());
    static const QRegularExpression word(QStringLiteral("[\\p{L}\\p{N}][\\p{L}\\p{N}\\p{M}'\"\\x{05F3}\\x{05F4}]*"));
    int words = 0;
    for (auto it = word.globalMatch(m_edit->toPlainText()); it.hasNext(); it.next()) ++words;
    m_count->setText(tr("%n page(s)", nullptr, r.pages) + QStringLiteral("   ") + tr("%n word(s)", nullptr, words));
    if (m_again) typeset();
    else if (m_stack->currentWidget() == m_view && m_exact->property("wait").toBool()) showPlaceOfCursor();
}

// The pages exactly as they will be printed; a click on them goes back to writing, there
void WriterWindow::showPages(bool on) {
    if (m_exact->isChecked() != on) m_exact->setChecked(on);
    if ((m_stack->currentWidget() == m_view) == on) return;
    m_stack->setCurrentWidget(on ? static_cast<QWidget*>(m_view) : m_edit);
    for (QToolBar* b : findChildren<QToolBar*>())
        if (b->objectName() == QLatin1String("writerText")) b->setEnabled(!on);
    if (on) {
        if (m_later.isActive()) m_later.stop(), typeset();
        m_exact->setProperty("wait", m_work.isRunning());
        showPlaceOfCursor();
        statusBar()->showMessage(tr("This is how it will be printed. A click on the page goes back to writing in that place."), 10000);
        m_view->setFocus();
    } else m_edit->setFocus();
    showState();
}

void WriterWindow::showPlaceOfCursor() {
    if (m_later.isActive() || m_work.isRunning()) return;  // (after it is typeset)
    m_exact->setProperty("wait", false);
    const int line = m_shownText.lineOf(m_edit->textCursor().position()) + m_shownBodyLine;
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
    const int at = documentPlace(best->line);
    showPages(false);
    select(at, at);
    m_edit->setFocus();
}

void WriterWindow::select(int from, int to) {
    const int end = m_edit->document()->characterCount() - 1;
    QTextCursor c(m_edit->document());
    c.setPosition(std::clamp(from, 0, end));
    // (first the end, so that all of it is seen)
    c.setPosition(std::clamp(to, 0, end), QTextCursor::KeepAnchor);
    m_edit->setTextCursor(c);
    m_edit->ensureCursorVisible();
    const QRect r = m_edit->cursorRect();
    if (r.top() > m_edit->viewport()->height() * 0.75) m_edit->verticalScrollBar()->setValue(m_edit->verticalScrollBar()->value() + r.top() - m_edit->viewport()->height() / 3);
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
    m_otherChange = false;
    m_edit->document()->setModified(false);
    setDirty(false);
    m_warnOverwrite = false;
    QFile::remove(m_dir + QLatin1Char('/') + QLatin1String(kText));
    setPath(path);
    Settings::instance().addRecentFile(path);
    statusBar()->showMessage(tr("Saved: %1").arg(shownPath(path)), 8000);
    return true;
}

void WriterWindow::closeEvent(QCloseEvent* e) {
    if (m_dirty) {
        QMessageBox box(QMessageBox::Question, tr("Save"), tr("Save what you have written in \"%1\"?").arg(name()), QMessageBox::NoButton, this);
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
    m_work.waitForFinished();
    m_lock.reset();
    if (m_dir.startsWith(writingRoot())) QDir(m_dir).removeRecursively();
    e->accept();
}

// ===================================================================== the buttons
QAction* WriterWindow::add(QToolBar* bar, const QString& icon, const QString& text, const QString& tip, const QKeySequence& key, std::function<void()> run) {
    auto* a = new QAction(icon.isEmpty() ? QIcon() : Icons::get(icon), text, this);
    a->setShortcut(key);
    a->setShortcutContext(Qt::WidgetWithChildrenShortcut);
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
    m_exact = add(bar, "eye", tr("How it will be printed"), tr("The pages exactly as they will be in the PDF and on paper; press again to go on writing"), QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_P), [this] { showPages(m_exact->isChecked()); });
    m_exact->setCheckable(true);
    add(bar, "file-export", tr("Open as PDF"), tr("Save, and open the PDF in a tab of its own: to print, send, sign or fill in"), QKeySequence::Print, [this] {
        if ((!m_dirty && !m_path.isEmpty()) || save(false)) emit showPdf(m_path);
    });
    add(bar, "settings", tr("Page and font..."), tr("Paper, margins, font, columns, page numbers"), {}, [this] { pageSettings(); });
    bar->addSeparator();

    auto button = [this](QToolBar* to, const QString& icon, const QString& text, const QString& tip, QMenu* menu, bool words = true) {
        auto* b = new QToolButton(to);
        b->setIcon(Icons::get(icon));
        b->setText(text);
        b->setToolTip(tip.isEmpty() ? text : tip);
        b->setAccessibleName(text);
        b->setPopupMode(QToolButton::InstantPopup);
        b->setMenu(menu);
        b->setToolButtonStyle(words ? Qt::ToolButtonTextBesideIcon : Qt::ToolButtonIconOnly);
        to->addWidget(b);
        return b;
    };
    auto item = [this](QMenu* m, const QString& icon, const QString& text, std::function<void()> run, const QKeySequence& key = {}) {
        QAction* a = add(nullptr, icon, text, {}, key, std::move(run));
        m->addAction(a);
        return a;
    };
    // the squares of a new table; the same in the menu and in the bar
    auto tableMenu = [this, item](QWidget* parent) {
        auto* m = new QMenu(tr("Table"), parent);
        auto* grid = new TableGrid(m);
        auto* w = new QWidgetAction(m);
        w->setDefaultWidget(grid);
        m->addAction(w);
        grid->onHover = [this](int c, int r) { m_edit->previewTable(c, r); };
        grid->onChoose = [this, m](int c, int r) {
            m_edit->previewTable(0, 0);
            m->close();
            for (QWidget* p = m->parentWidget(); p; p = p->parentWidget())
                if (auto* up = qobject_cast<QMenu*>(p)) up->close();
            m_edit->insertTable(c, r, false, {});
            m_edit->setFocus();
        };
        connect(m, &QMenu::aboutToHide, this, [this, grid] {
            m_edit->previewTable(0, 0);
            grid->clear();
        });
        connect(m, &QMenu::aboutToShow, grid, [grid] { QTimer::singleShot(0, grid, [grid] { grid->setFocus(); }); });
        item(m, "table-export", tr("Larger, with a name..."), [this] { insertTable(); });
        return m;
    };

    auto* insert = new QMenu(this);
    item(insert, "photo", tr("Picture..."), [this] { insertPicture(); });
    QMenu* tables = tableMenu(insert);
    tables->setIcon(Icons::get("table-export"));
    insert->addMenu(tables);
    item(insert, "note", tr("Footnote..."), [this] { insertNote(); }, QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_F));
    item(insert, "sparkles", tr("Sign or formula..."), [this] { insertSymbol(); });
    item(insert, "link", tr("Link..."), [this] { insertLink(); }, QKeySequence(Qt::CTRL | Qt::Key_K));
    item(insert, "list-numbers", tr("Number of a clause..."), [this] { insertClause(); }, QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_R));
    insert->addSeparator();
    item(insert, "page-break", tr("New page"), [this] { m_edit->insertPart(QStringLiteral("---page---")); }, QKeySequence(Qt::CTRL | Qt::Key_Return));
    item(insert, "minus", tr("Line across the page"), [this] { m_edit->insertPart(QStringLiteral("---")); });
    item(insert, "list-numbers", tr("Table of contents"), [this] { m_edit->insertPart(QStringLiteral("[toc]")); });
    item(insert, "columns", tr("Two columns from here"), [this] { m_edit->insertPart(QStringLiteral("[columns 2]")); });
    item(insert, "align-justified", tr("One column from here"), [this] { m_edit->insertPart(QStringLiteral("[columns 1]")); });
    insert->addSeparator();
    QMenu* boxes = insert->addMenu(Icons::get("square"), tr("Coloured box"));
    for (const auto& [kind, name] : {std::pair<QString, QString>{"tip", tr("Blue: good to know")}, {"warn", tr("Orange: a warning")}, {"calc", tr("Green: an example")}, {"frame", tr("A frame")}})
        item(boxes, {}, name, [this, k = kind] {
            const int from = m_edit->textCursor().position();
            m_edit->insertPart(QStringLiteral("::: ") + k + (k == QLatin1String("frame") ? QString() : QLatin1Char(' ') + tr("Title")) + QStringLiteral("\n\n:::"));
            // the title is selected: typing takes its place
            for (QTextBlock b = m_edit->document()->findBlock(from); b.isValid(); b = b.next()) {
                const QTextFrame* f = QTextCursor(b).currentFrame();
                if (f->frameFormat().stringProperty(cp::kBox).isEmpty()) continue;
                select(b.position(), b.position() + b.length() - 1);
                break;
            }
        });
    QMenu* fields = insert->addMenu(Icons::get("forms"), tr("Field to fill in"));
    item(fields, "cursor-text", tr("Text..."), [this] { insertField(QStringLiteral("field")); });
    item(fields, "square-check", tr("Check box..."), [this] { insertField(QStringLiteral("check")); });
    item(fields, "id-badge", tr("Boxes for digits..."), [this] { insertField(QStringLiteral("digits")); });
    item(fields, "minus", tr("Line to write on by hand"), [this] { m_edit->insertThing(QStringLiteral("{line w=50mm}")); });
    button(bar, "plus", tr("Insert"), {}, insert);
    bar->addSeparator();
    add(bar, "search", tr("Find"), {}, QKeySequence::Find, [this] { m_found.clear(); find(); });
    add(nullptr, {}, tr("Find next"), {}, QKeySequence::FindNext, [this] { find(); });
    add(bar, "circle-check", tr("Check"), tr("Read it once more before sending: places not filled in, clauses that are not there, words written twice"), QKeySequence(Qt::Key_F7), [this] { review(); });
    auto* gap = new QWidget(bar);
    gap->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    bar->addWidget(gap);
    auto zoom = [this](double by) { m_stack->currentWidget() == m_view ? m_view->setZoom(m_view->zoom() * by) : m_edit->setZoom(m_edit->zoom() * by); };
    QAction* smaller = add(bar, "zoom-out", tr("Smaller on the screen"), {}, QKeySequence::ZoomOut, [zoom] { zoom(1 / 1.15); });
    QAction* larger = add(bar, "zoom-in", tr("Larger on the screen"), {}, QKeySequence::ZoomIn, [zoom] { zoom(1.15); });
    for (QAction* a : {smaller, larger})
        if (auto* b = qobject_cast<QToolButton*>(bar->widgetForAction(a))) b->setToolButtonStyle(Qt::ToolButtonIconOnly);

    addToolBarBreak();
    auto* look = addToolBar(tr("Text"));
    look->setObjectName(QStringLiteral("writerText"));
    look->setMovable(false);
    const QSize icon(22, 22);
    look->setIconSize(icon);
    bar->setIconSize(icon);
    QAction* u = add(look, "arrow-back-up", tr("Undo"), {}, QKeySequence::Undo, [this] { m_edit->undo(); });
    QAction* r = add(look, "arrow-forward-up", tr("Redo"), {}, QKeySequence::Redo, [this] { m_edit->redo(); });
    u->setEnabled(false);
    r->setEnabled(false);
    connect(m_edit, &QTextEdit::undoAvailable, u, &QAction::setEnabled);
    connect(m_edit, &QTextEdit::redoAvailable, r, &QAction::setEnabled);
    look->addSeparator();

    // headings: a button of their own, and each is seen as it will be
    const QStringList kinds{tr("Large heading"), tr("Medium heading"), tr("Small heading"), tr("Ordinary text")};
    auto gallery = [this](QToolBar* to, const QString& icon, const QString& text, const QString& tip, Gallery* g, std::function<void(int)> run, std::function<int()> now) {
        auto* m = new QMenu(text, this);
        auto* w = new QWidgetAction(m);
        w->setDefaultWidget(g);
        m->addAction(w);
        g->onHover = [this, run](int i) { m_edit->tryOut(i < 0 ? std::function<void()>() : [run, i] { run(i); }); };
        g->onChoose = [this, m, run](int i) {
            m_edit->tryOut({});
            m->close();
            run(i);
            m_edit->setFocus();
        };
        connect(m, &QMenu::aboutToShow, g, [g, now] {
            g->current = now();
            QTimer::singleShot(0, g, [g] { g->setFocus(); });
        });
        connect(m, &QMenu::aboutToHide, this, [this, g] {
            m_edit->tryOut({});
            g->clear();
            QTimer::singleShot(0, this, &WriterWindow::showState);  // (a click on the button itself also presses it in)
        });
        auto* b = new QToolButton(to);
        b->setIcon(Icons::get(icon));
        b->setText(text);
        b->setToolTip(tip);
        b->setAccessibleName(text);
        b->setPopupMode(QToolButton::InstantPopup);
        b->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        b->setMenu(m);
        to->addWidget(b);
        return b;
    };
    QVector<Gallery::Card> heads;
    for (int i = 0; i < 4; ++i)
        heads << Gallery::Card{kinds[i], [this, i, words = kinds[i]](QPainter& p, const QRectF& r) {
                                  const cp::Sheet& s = m_edit->sheet();
                                  QFont f(i < 3 ? s.headFamily : s.family);
                                  f.setPointSizeF(std::min(24.0, i < 3 ? s.headSize[i] : s.size));
                                  f.setBold(i < 3);
                                  p.setFont(f);
                                  p.setPen(i < 3 ? s.accent : QColor(Qt::black));
                                  p.drawText(r.adjusted(14, 0, -14, 0), (s.rtl ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignAbsolute | Qt::AlignVCenter, words);
                              }};
    m_heads = gallery(look, QStringLiteral("typography"), tr("Headings"), tr("Large, medium and small headings (Ctrl+Alt+1, 2, 3)"), new Gallery(this, tr("Kind of paragraph"), heads, 1, QSize(260, 54)),
                      [this](int i) { m_edit->setHeading(i == 3 ? 0 : i + 1); }, [this] { const int h = m_edit->state().heading; return h == 0 ? 3 : std::min(h, 3) - 1; });
    m_heads->setCheckable(true);
    for (int i = 0; i < 4; ++i) add(nullptr, {}, kinds[i], {}, QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key(i == 3 ? Qt::Key_0 : Qt::Key_1 + i)), [this, i] { m_edit->setHeading(i == 3 ? 0 : i + 1); });

    m_family = new QComboBox(look);
    m_family->setAccessibleName(tr("Font"));
    m_family->setToolTip(tr("Font of the selected words"));
    for (const QString& f : QFontDatabase::families(isRtl() ? QFontDatabase::Hebrew : QFontDatabase::Latin)) {
        if (QFontDatabase::isPrivateFamily(f) || fontRight(QFont(f)) != FontRight::Free) continue;
        m_family->addItem(f);
        QFont own(f);
        own.setPointSizeF(font().pointSizeF() * 1.15);
        m_family->setItemData(m_family->count() - 1, own, Qt::FontRole);
    }
    m_family->setMinimumContentsLength(13);
    m_family->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    connect(m_family, &QComboBox::activated, this, [this] { m_edit->setFamily(m_family->currentText()); });
    look->addWidget(m_family);

    m_size = new QComboBox(look);
    m_size->setEditable(true);
    m_size->setInsertPolicy(QComboBox::NoInsert);
    m_size->setAccessibleName(tr("Size"));
    m_size->setToolTip(tr("Size of the selected words"));
    for (int s : {8, 9, 10, 11, 12, 14, 16, 18, 20, 22, 24, 28, 36, 48, 72}) m_size->addItem(QString::number(s));
    m_size->setMinimumContentsLength(4);
    m_size->setMaximumWidth(fontMetrics().averageCharWidth() * 13);
    connect(m_size, &QComboBox::activated, this, [this] { m_edit->setSize(m_size->currentText().toDouble()); });
    connect(m_size->lineEdit(), &QLineEdit::returnPressed, this, [this] {
        if (const double v = m_size->currentText().toDouble(); v > 0) m_edit->setSize(v);
        m_edit->setFocus();
    });
    look->addWidget(m_size);
    look->addSeparator();
    auto check = [&](const QString& icon, const QString& text, const QKeySequence& key, std::function<void(bool)> run) {
        auto* a = add(look, icon, text, {}, key, [] {});
        a->setCheckable(true);
        connect(a, &QAction::triggered, this, [run = std::move(run)](bool on) { run(on); });
        return a;
    };
    m_bold = check("bold", tr("Bold"), QKeySequence::Bold, [this](bool on) { m_edit->setBold(on); });
    m_italic = check("italic", tr("Italic"), QKeySequence::Italic, [this](bool on) { m_edit->setItalic(on); });
    m_under = check("underline", tr("Underline"), QKeySequence::Underline, [this](bool on) { m_edit->setUnderlined(on); });
    auto* colours = new QMenu(this);
    for (const auto& [c, name] : {std::pair<QColor, QString>{QColor("#000000"), tr("Black")}, {QColor("#b3261e"), tr("Red")}, {QColor("#1f4e9e"), tr("Blue")}, {QColor("#1d7a46"), tr("Green")}, {QColor("#c2560a"), tr("Orange")}, {QColor("#6c3fa1"), tr("Purple")}, {QColor("#5b6875"), tr("Grey")}})
        connect(colours->addAction(Icons::colorSwatch(c), name), &QAction::triggered, this, [this, c = c] { m_edit->setInk(c); });
    colours->addSeparator();
    connect(colours->addAction(tr("Other colour...")), &QAction::triggered, this, [this] {
        if (const QColor c = QColorDialog::getColor(Qt::black, this, tr("Text colour")); c.isValid()) m_edit->setInk(c);
    });
    button(look, "palette", tr("Colour"), tr("Colour of the selected words"), colours, false);
    add(look, "eraser", tr("As the words around it"), tr("Takes away bold, colours, fonts and sizes from the selected words"), QKeySequence(Qt::CTRL | Qt::Key_Space), [this] { m_edit->clearLook(); });
    look->addSeparator();
    m_bullets = check("list", tr("List"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_L), [this](bool) { m_edit->toggleList(QStringLiteral("-")); });
    m_numbers = check("list-numbers", tr("Numbered list"), {}, [this](bool) { m_edit->toggleList(QStringLiteral("1.")); });
    if (Settings::instance().language() == QLatin1String("he") || isRtl()) {
        m_letters = check({}, tr("List with letters"), {}, [this](bool) { m_edit->toggleList(QString::fromUtf8("א.")); });
        m_letters->setIconText(QString::fromUtf8("א. ב."));
    }
    look->addSeparator();
    // the sides of the page, as they are seen
    auto side = [&](const QString& icon, const QString& text, Qt::Key key, std::function<char()> which, char right) {
        QAction* a = check(icon, text, QKeySequence(Qt::CTRL | key), [this, which](bool) { m_edit->setSide(which()); });
        m_sides.insert(right, a);
    };
    side("align-right", tr("To the right"), Qt::Key_R, [this] { return isRtl() ? 's' : 'e'; }, 'r');
    side("align-center", tr("Centred"), Qt::Key_E, [] { return 'c'; }, 'c');
    side("align-left", tr("To the left"), Qt::Key_L, [this] { return isRtl() ? 'e' : 's'; }, 'l');
    side("align-justified", tr("Justified"), Qt::Key_J, [] { return 'j'; }, 'j');
    look->addSeparator();
    add(look, "photo", tr("Picture..."), {}, {}, [this] { insertPicture(); });
    button(look, "table-export", tr("Table"), {}, tableMenu(this), false);
    add(look, "note", tr("Footnote..."), {}, {}, [this] { insertNote(); });
    add(look, "sparkles", tr("Sign or formula..."), {}, {}, [this] { insertSymbol(); });

    addToolBarBreak();
    m_tableBar = addToolBar(tr("Table"));
    m_tableBar->setObjectName(QStringLiteral("writerTable"));
    m_tableBar->setMovable(false);
    m_tableBar->setIconSize(icon);
    m_tableBar->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    m_tableBar->addWidget(new QLabel(QStringLiteral(" ") + tr("Table:") + QStringLiteral(" "), m_tableBar));
    add(m_tableBar, "plus", tr("Row"), tr("Add a row below"), {}, [this] { m_edit->addRow(true); });
    add(m_tableBar, "plus", tr("Column"), tr("Add a column after this one"), {}, [this] { m_edit->addColumn(true); });
    add(m_tableBar, "minus", tr("Delete row"), {}, {}, [this] { m_edit->removeRow(); });
    add(m_tableBar, "minus", tr("Delete column"), {}, {}, [this] { m_edit->removeColumn(); });
    add(m_tableBar, "layers-intersect", tr("Join cells"), tr("Select some cells with the mouse, and they become one"), {}, [this] {
        if (m_edit->textCursor().hasComplexSelection()) m_edit->joinCells();
        else statusBar()->showMessage(tr("First select the cells: drag the mouse from one to the other."), 6000);
    });
    // how the table looks
    const QStringList looks{tr("Plain"), tr("Bold heading"), tr("Grey heading"), tr("Coloured"), tr("Lines between rows"), tr("Without lines")};
    QVector<Gallery::Card> designs;
    for (int i = 0; i < looks.size(); ++i)
        designs << Gallery::Card{looks[i], [this, i, words = looks[i]](QPainter& p, const QRectF& r) {
                                    const auto o = WritingPage::designOpts(i);
                                    const bool head = i != WritingPage::Plain && i != WritingPage::NoLines, coloured = i == WritingPage::Coloured;
                                    const QString border = o.value(QStringLiteral("border"));
                                    const double h = fontMetrics().height() + 4;
                                    const QRectF t = r.adjusted(12, 10, -12, -h - 4);
                                    const double w = t.width() / 3, y = t.height() / 4;
                                    for (int a = 0; a < 4; ++a)
                                        for (int b = 0; b < 3; ++b) {
                                            const QRectF c(t.left() + b * w, t.top() + a * y, w, y);
                                            if (coloured) p.fillRect(c, a == 0 ? m_edit->sheet().accent : a % 2 ? QColor("#f1f5fb") : QColor(Qt::white));
                                            else if (i == WritingPage::GreyHead && a == 0) p.fillRect(c, QColor("#dddddd"));
                                            p.setPen(QPen(border == QLatin1String("none") ? QColor("#d5dae0") : coloured ? QColor("#b8c4d3") : QColor("#222222"), 1, border == QLatin1String("none") ? Qt::DotLine : Qt::SolidLine));
                                            p.setBrush(Qt::NoBrush);
                                            if (border == QLatin1String("rows")) {
                                                p.drawLine(c.bottomLeft(), c.bottomRight());
                                                if (a == 0) p.drawLine(c.topLeft(), c.topRight());
                                            } else p.drawRect(c);
                                            // (words, as grey strokes)
                                            const bool strong = head && a == 0;
                                            p.fillRect(QRectF(c.left() + w * 0.2, c.center().y() - (strong ? 1.5 : 0.75), w * 0.6, strong ? 3 : 1.5), coloured && strong ? QColor(Qt::white) : strong ? QColor("#222222") : QColor("#9aa4ae"));
                                        }
                                    p.setFont(font());
                                    p.setPen(Qt::black);
                                    p.drawText(QRectF(r.left(), r.bottom() - h - 1, r.width(), h), Qt::AlignCenter, words);
                                }};
    gallery(m_tableBar, QStringLiteral("table-export"), tr("Design"), tr("How the table looks: plain, with a heading, coloured"), new Gallery(this, tr("Design of the table"), designs, 3, QSize(150, 104)),
            [this](int i) { m_edit->setDesign(i); }, [] { return -1; });
    m_headRow = add(m_tableBar, "typography", tr("Heading row"), tr("The first row is a heading"), {}, [this] { m_edit->setHeadRow(m_headRow->isChecked()); });
    m_headRow->setCheckable(true);
    auto* lines = new QMenu(this);
    item(lines, {}, tr("All the lines"), [this] { m_edit->setBorders(QStringLiteral("all")); });
    item(lines, {}, tr("Only between the rows"), [this] { m_edit->setBorders(QStringLiteral("rows")); });
    item(lines, {}, tr("Only around it"), [this] { m_edit->setBorders(QStringLiteral("outer")); });
    item(lines, {}, tr("None (only to put things in their places)"), [this] { m_edit->setBorders(QStringLiteral("none")); });
    button(m_tableBar, "square", tr("Lines"), tr("Lines of the table"), lines);
    auto* cells = new QMenu(this);
    for (const auto& [c, name] : {std::pair<QColor, QString>{QColor("#fff3bf"), tr("Yellow")}, {QColor("#dcebff"), tr("Blue")}, {QColor("#dff3e3"), tr("Green")}, {QColor("#fde0dc"), tr("Red")}, {QColor("#e9ecef"), tr("Grey")}})
        connect(cells->addAction(Icons::colorSwatch(c), name), &QAction::triggered, this, [this, c = c] { m_edit->setCellColour(c); });
    connect(cells->addAction(tr("No colour")), &QAction::triggered, this, [this] { m_edit->setCellColour({}); });
    button(m_tableBar, "palette", tr("Cell colour"), {}, cells);
    add(m_tableBar, "trash", tr("Delete the table"), {}, {}, [this] { m_edit->removeTable(); });
    m_tableBar->hide();
}

void WriterWindow::showState() {
    if (!m_tableBar || m_showing) return;
    m_showing = true;
    const auto s = m_edit->state();
    m_heads->setChecked(s.heading > 0);
    if (int i = m_family->findText(s.family, Qt::MatchFixedString); i >= 0) m_family->setCurrentIndex(i);
    else m_family->setCurrentIndex(-1), m_family->setPlaceholderText(s.family);
    if (!m_size->lineEdit()->hasFocus()) m_size->setEditText(QString::number(std::round(s.size * 10) / 10));
    m_bold->setChecked(s.bold);
    m_italic->setChecked(s.italic);
    m_under->setChecked(s.underline);
    m_bullets->setChecked(s.list == QLatin1String("-"));
    m_numbers->setChecked(s.list.contains('1'));
    if (m_letters) m_letters->setChecked(s.list.contains(QChar(0x05D0)));
    const bool rtl = isRtl();
    m_sides['r']->setChecked(s.align == (rtl ? 's' : 'e'));
    m_sides['l']->setChecked(s.align == (rtl ? 'e' : 's'));
    m_sides['c']->setChecked(s.align == 'c');
    m_sides['j']->setChecked(s.align == 'j');
    m_headRow->setChecked(s.headRow);
    if (const bool on = s.table && m_stack->currentWidget() == m_edit; m_tableBar->isHidden() == on) m_tableBar->setVisible(on);
    m_showing = false;
}

// ===================================================================== what is put in
void WriterWindow::insertTable() {
    QDialog d(this);
    d.setWindowTitle(tr("Table"));
    auto* lay = new QHBoxLayout;
    auto* all = new QVBoxLayout(&d);
    all->addLayout(lay);
    auto* form = new QFormLayout;
    lay->addLayout(form, 1);
    auto* picture = new TablePicture(&d, m_edit->sheet());
    lay->addWidget(picture, 1);
    auto* cols = new QSpinBox(&d);
    cols->setRange(1, 12);
    cols->setValue(3);
    auto* rows = new QSpinBox(&d);
    rows->setRange(1, 200);
    rows->setValue(4);
    auto* caption = new QLineEdit(&d);
    auto* head = new QCheckBox(tr("The first row is a heading"), &d);
    form->addRow(tr("&Columns:"), cols);
    form->addRow(tr("&Rows:"), rows);
    form->addRow(tr("&Name of the table (not needed):"), caption);
    form->addRow(head);
    auto show = [=] {
        picture->columns = cols->value();
        picture->rows = rows->value();
        picture->head = head->isChecked();
        picture->name = caption->text();
        picture->update();
    };
    connect(cols, &QSpinBox::valueChanged, &d, show);
    connect(rows, &QSpinBox::valueChanged, &d, show);
    connect(caption, &QLineEdit::textChanged, &d, show);
    connect(head, &QCheckBox::toggled, &d, show);
    show();
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
    all->addWidget(bb);
    connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    if (d.exec() != QDialog::Accepted) return;
    m_edit->insertTable(cols->value(), rows->value(), head->isChecked(), caption->text());
    m_edit->setFocus();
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
    m_edit->insertPart(QStringLiteral("![](%1){width=%2mm}").arg(name).arg(m_edit->widthOf(name)));
    statusBar()->showMessage(tr("Click on the picture and drag a corner to change its size; the right button has more."), 9000);
}

void WriterWindow::insertField(const QString& kind) {
    bool ok = false;
    QString name = quoted(QInputDialog::getText(this, tr("Field to fill in"), tr("What is written in this field? (for example: first name)"), QLineEdit::Normal, {}, &ok));
    if (!ok) return;
    if (name.isEmpty()) name = tr("Field");
    name.replace('{', '(').replace('}', ')');
    if (kind == QLatin1String("digits")) {
        const int n = QInputDialog::getInt(this, tr("Field to fill in"), tr("How many digits?"), 9, 2, 30, 1, &ok);
        if (!ok) return;
        return m_edit->insertThing(QStringLiteral("{digits name=\"%1\" n=%2}").arg(name).arg(n));
    }
    m_edit->insertThing(kind == QLatin1String("check") ? QStringLiteral("{check name=\"%1\"}").arg(name) : QStringLiteral("{field name=\"%1\" w=50mm}").arg(name));
    m_edit->insertWords(QStringLiteral(" "));
}

void WriterWindow::insertLink() {
    QDialog d(this);
    d.setWindowTitle(tr("Link"));
    auto* lay = new QVBoxLayout(&d);
    const QString words = m_edit->textCursor().selectedText().remove(QChar::ObjectReplacementCharacter);
    auto* web = new QRadioButton(tr("To an address on the &internet, or an e-mail address:"), &d);
    auto* address = new QLineEdit(&d);
    address->setPlaceholderText(QStringLiteral("https://"));
    address->setLayoutDirection(Qt::LeftToRight);
    address->setAccessibleName(tr("Address"));
    auto* here = new QRadioButton(tr("To a &heading in this document:"), &d);
    auto* heads = new QListWidget(&d);
    heads->setAccessibleName(tr("Headings"));
    for (const auto& h : m_edit->numbers().headings) heads->addItem(h.text);
    here->setEnabled(heads->count() > 0);
    heads->setEnabled(false);
    web->setChecked(true);
    lay->addWidget(web);
    lay->addWidget(address);
    lay->addWidget(here);
    lay->addWidget(heads);
    connect(here, &QRadioButton::toggled, heads, &QWidget::setEnabled);
    connect(web, &QRadioButton::toggled, address, &QWidget::setEnabled);
    auto* form = new QFormLayout;
    auto* shown = new QLineEdit(words, &d);
    if (words.isEmpty()) form->addRow(tr("&Words of the link:"), shown);
    else shown->hide();
    lay->addLayout(form);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
    lay->addWidget(bb);
    connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    address->setFocus();
    d.resize(460, 380);
    if (d.exec() != QDialog::Accepted) return;
    QString to;
    if (here->isChecked()) {
        const int i = heads->currentRow();
        if (i < 0) return;
        const auto& h = m_edit->numbers().headings[i];
        to = '#' + (h.id.isEmpty() ? h.text : h.id);
    } else {
        to = address->text().trimmed().remove(' ');
        if (to.isEmpty()) return;
        if (!to.contains(QLatin1String("://")) && !to.startsWith(QLatin1String("mailto:"))) to.prepend(to.contains('@') ? QStringLiteral("mailto:") : QStringLiteral("https://"));
    }
    to.replace(')', QLatin1String("%29"));
    m_edit->setLink(to, shown->text().trimmed().isEmpty() ? (here->isChecked() ? to.mid(1) : address->text().trimmed()) : shown->text().trimmed());
}

// ---- footnotes
QString WriterWindow::askNote(const QString& now, bool* ok) {
    QDialog d(this);
    d.setWindowTitle(tr("Footnote"));
    auto* lay = new QVBoxLayout(&d);
    lay->addWidget(new QLabel(tr("The words of the note, that will be at the bottom of the page:"), &d));
    auto* e = new WritingPage(&d);
    e->setLetterMode(true);
    compose::Parts p = m_parts;
    p.body = now;
    e->load(p, m_dir);
    e->setZoom(1.25);
    e->setMinimumSize(520, 150);
    e->moveCursor(QTextCursor::End);
    lay->addWidget(e, 1);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
    lay->addWidget(bb);
    connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    e->setFocus();
    *ok = d.exec() == QDialog::Accepted;
    if (!*ok) return now;
    QString s = cp::inlineText(e->document(), e->sheet());
    // (a bracket that is not closed would close the note)
    int open = 0;
    bool even = true;
    for (QChar c : std::as_const(s)) {
        open += c == '[' ? 1 : c == ']' ? -1 : 0;
        even = even && open >= 0;
    }
    if (open != 0 || !even) s.replace(QLatin1String("\\["), QLatin1String("(")).replace('[', '(').replace(']', ')');
    return s;
}

void WriterWindow::insertNote() {
    bool ok = false;
    const QString s = askNote({}, &ok);
    if (ok && !s.trimmed().isEmpty()) m_edit->insertThing(QStringLiteral("^[") + s + ']');
    m_edit->setFocus();
}

// ---- formulas: the words of the formula, and the formula itself under them while they are typed
QString WriterWindow::askFormula(const QString& now, bool* ok) {
    QDialog d(this);
    d.setWindowTitle(tr("Formula"));
    auto* lay = new QVBoxLayout(&d);
    auto* seen = new QLabel(&d);
    seen->setMinimumSize(520, 130);
    seen->setAlignment(Qt::AlignCenter);
    seen->setStyleSheet(QStringLiteral("background: white; border: 1px solid #9aa4ae;"));
    lay->addWidget(seen);
    auto* keys = new QHBoxLayout;
    auto* e = new QLineEdit(now, &d);
    e->setLayoutDirection(Qt::LeftToRight);
    e->setAccessibleName(tr("The formula"));
    QFont f(QStringLiteral("Consolas"));
    f.setPointSizeF(font().pointSizeF() * 1.25);
    e->setFont(f);
    for (const auto& [name, code, back] : {std::tuple<QString, QString, int>{tr("Fraction"), "\\frac{}{}", 3}, {tr("Power"), "^{}", 1}, {tr("Index"), "_{}", 1}, {tr("Root"), "\\sqrt{}", 1}, {"×", "\\times ", 0}, {"≤", "\\le ", 0}, {"≥", "\\ge ", 0}, {"≈", "\\approx ", 0}, {"±", "\\pm ", 0}, {"π", "\\pi ", 0}, {"Σ", "\\sum ", 0}, {"Ω", "\\Omega ", 0}, {"Δ", "\\Delta ", 0}}) {
        auto* b = new QPushButton(name, &d);
        b->setAutoDefault(false);
        b->setMinimumWidth(10);
        connect(b, &QPushButton::clicked, e, [e, code = code, back = back] {
            const QString chosen = e->selectedText();
            e->insert(back > 0 && !chosen.isEmpty() ? QString(code).insert(code.indexOf('{') + 1, chosen) : code);
            if (back > 0) e->setCursorPosition(e->cursorPosition() - (chosen.isEmpty() ? back : code.endsWith(QLatin1String("}{}")) ? 1 : 0));
            e->setFocus();
        });
        keys->addWidget(b);
    }
    lay->addLayout(keys);
    lay->addWidget(e);
    auto draw = [this, seen, e] {
        const qreal dpr = devicePixelRatioF();
        QPixmap p(seen->size() * dpr);
        p.setDevicePixelRatio(dpr);
        p.fill(Qt::white);
        QPainter pt(&p);
        pt.setRenderHint(QPainter::Antialiasing);
        const auto m = drawing::Formula::parse(e->text().trimmed(), QFont(QStringLiteral("Cambria"), 22), seen);
        const double k = std::min(1.0, (seen->width() - 20) / std::max(1.0, m->width));
        pt.translate((seen->width() - m->width * k) / 2, (seen->height() - (m->ascent + m->descent) * k) / 2 + m->ascent * k);
        pt.scale(k, k);
        m->draw(pt, 0, 0);
        pt.end();
        seen->setPixmap(p);
    };
    connect(e, &QLineEdit::textChanged, &d, draw);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
    lay->addWidget(bb);
    connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    QTimer::singleShot(0, &d, draw);
    e->setFocus();
    *ok = d.exec() == QDialog::Accepted;
    return *ok ? e->text().trimmed().remove('$') : now;
}

void WriterWindow::insertSymbol(int tab) {
    QDialog d(this);
    d.setWindowTitle(tr("Signs and formulas"));
    auto* lay = new QVBoxLayout(&d);
    auto* tabs = new QTabWidget(&d);
    lay->addWidget(tabs, 1);
    const qreal dpr = devicePixelRatioF();
    auto list = [&](QWidget* parent, const QString& name, QSize icon) {
        auto* l = new QListWidget(parent);
        l->setAccessibleName(name);
        l->setViewMode(QListView::IconMode);
        l->setResizeMode(QListView::Adjust);
        l->setMovement(QListView::Static);
        l->setIconSize(icon);
        l->setSpacing(4);
        l->setWordWrap(true);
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
        p.fill(Qt::white);
        return p;
    };
    // ---- the signs: a click puts one in the document, and the window stays for another
    auto* signPage = new QWidget(tabs);
    auto* sl = new QHBoxLayout(signPage);
    auto* groups = new QListWidget(signPage);
    groups->setAccessibleName(tr("Kind of signs"));
    for (const auto& g : kSigns) groups->addItem(tr(g.name));
    groups->setMaximumWidth(groups->sizeHintForColumn(0) + 40);
    sl->addWidget(groups);
    auto* right = new QVBoxLayout;
    sl->addLayout(right, 1);
    auto* search = new QLineEdit(signPage);
    search->setPlaceholderText(tr("Search: arrow, euro, root..."));
    search->setClearButtonEnabled(true);
    search->setAccessibleName(tr("Search"));
    right->addWidget(search);
    auto* signs = new QListWidget(signPage);
    signs->setAccessibleName(tr("Signs"));
    signs->setViewMode(QListView::IconMode);
    signs->setResizeMode(QListView::Adjust);
    signs->setMovement(QListView::Static);
    signs->setSpacing(2);
    QFont sf(QStringList{QStringLiteral("Segoe UI"), QStringLiteral("Segoe UI Symbol"), QStringLiteral("Cambria Math")});
    sf.setPointSizeF(font().pointSizeF() * 1.9);
    signs->setFont(sf);
    right->addWidget(signs, 1);
    auto fill = [=, this] {
        signs->clear();
        const QString want = search->text().trimmed();
        QStringList now;
        const QStringList lately = Settings::instance().raw().value("write/signs").toStringList();
        if (want.isEmpty()) {
            now = QString::fromUtf8(kSigns[std::max(0, groups->currentRow())].signs).split(' ');
            if (groups->currentRow() <= 0) now = lately + now;
        } else
            for (const auto& g : kSigns)
                for (const QString& c : QString::fromUtf8(g.signs).split(' '))
                    if (c == want || signName(c).contains(want, Qt::CaseInsensitive) || tr(g.name).contains(want, Qt::CaseInsensitive)) now << c;
        now.removeDuplicates();
        for (const QString& c : std::as_const(now)) {
            auto* i = new QListWidgetItem(c, signs);
            i->setTextAlignment(Qt::AlignCenter);
            const int side = QFontMetrics(signs->font()).height() + 8;
            i->setSizeHint(QSize(std::max(side, QFontMetrics(signs->font()).horizontalAdvance(c) + 14), side));
            i->setToolTip(signName(c));
            if (!signName(c).isEmpty()) i->setData(Qt::AccessibleTextRole, signName(c));
        }
    };
    connect(groups, &QListWidget::currentRowChanged, &d, fill);
    connect(search, &QLineEdit::textChanged, &d, fill);
    groups->setCurrentRow(0);
    auto take = [this](QListWidgetItem* i) {
        if (!i) return;
        QStringList lately = Settings::instance().raw().value("write/signs").toStringList();
        lately.removeAll(i->text());
        lately.prepend(i->text());
        Settings::instance().raw().setValue("write/signs", QStringList(lately.mid(0, 10)));
        m_edit->insertWords(i->text());
    };
    connect(signs, &QListWidget::itemClicked, &d, take);
    tabs->addTab(signPage, tr("Signs"));

    auto* formulas = list(tabs, tr("Formulas"), QSize(150, 60));
    connect(formulas, &QListWidget::itemDoubleClicked, &d, &QDialog::accept);
    tabs->addTab(formulas, tr("Formulas"));
    for (const auto& [name, code] : {std::pair<QString, QString>{tr("A formula of my own"), "x = a + b"}, {tr("Fraction"), "\\frac{a}{b}"}, {tr("Power"), "x^{2}"}, {tr("Index"), "V_{in}"}, {tr("Root"), "\\sqrt{a^2 + b^2}"},
                                     {tr("Quadratic equation"), "x = \\frac{-b \\pm \\sqrt{b^2 - 4 a c}}{2 a}"}, {tr("Area of a circle"), "S = \\pi r^2"}, {tr("Average"), "\\text{avg} = \\frac{\\sum x}{n}"},
                                     {tr("Percent"), "p = \\frac{a}{b} \\cdot 100%"}, {tr("Ohm's law"), "V = I \\cdot R"}, {tr("Power, electric"), "P = V \\cdot I = \\frac{V^2}{R}"}, {tr("Parallel resistors"), "R_T = \\frac{R_1 \\cdot R_2}{R_1 + R_2}"}, {tr("Voltage divider"), "V_{out} = V_{in} \\cdot \\frac{R_2}{R_1 + R_2}"}}) {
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
    auto* symbols = list(tabs, tr("Electronic symbols and graphs"), QSize(120, 100));
    connect(symbols, &QListWidget::itemDoubleClicked, &d, &QDialog::accept);
    tabs->addTab(symbols, tr("Electronic symbols and graphs"));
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
    auto* say = new QLabel(&d);
    lay->addWidget(say);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Close, &d);
    QPushButton* ok = bb->button(QDialogButtonBox::Ok);
    ok->setText(tr("Insert"));
    ok->setAutoDefault(true);
    bb->button(QDialogButtonBox::Close)->setText(tr("Close"));
    lay->addWidget(bb);
    auto about = [=, this] {
        say->setText(tabs->currentIndex() == 0 ? tr("A click puts the sign in the document. The window stays open for more.") : tr("Choose, and press Insert. A double click on it in the document changes it."));
        ok->setVisible(tabs->currentIndex() != 0);
    };
    connect(tabs, &QTabWidget::currentChanged, &d, about);
    tabs->setCurrentIndex(tab);
    about();
    connect(signs, &QListWidget::itemActivated, &d, [take, signs](QListWidgetItem* i) {
        if (!(QApplication::mouseButtons() & Qt::LeftButton) && signs->hasFocus() && QApplication::keyboardModifiers() == Qt::NoModifier && !signs->underMouse()) take(i);
    });
    connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    d.resize(760, 540);
    if (d.exec() != QDialog::Accepted || tabs->currentIndex() == 0) return;
    auto* l = qobject_cast<QListWidget*>(tabs->currentWidget());
    if (!l || !l->currentItem()) return;
    QString code = l->currentItem()->data(Qt::UserRole).toString();
    if (l == symbols) return m_edit->insertPart(QStringLiteral("```draw {width=5cm alt=\"%1\"}\n%2\n```").arg(quoted(l->currentItem()->text()), code));
    bool yes = false;
    code = askFormula(code, &yes);
    if (!yes || code.isEmpty()) return;
    // in the middle of the page when the paragraph is empty, in the line when it is not
    if (m_edit->textCursor().block().length() == 1 && !m_edit->table()) m_edit->insertPart(QStringLiteral("$$ ") + code + QStringLiteral(" $$"));
    else m_edit->insertThing('$' + code + '$');
}

// ---- a double click on something, and its menu
void WriterWindow::editThing(int at) {
    const QString code = m_edit->codeAt(at);
    bool ok = false;
    if (code.startsWith(QLatin1String("^["))) {
        const QString s = askNote(code.mid(2).chopped(1), &ok);
        if (ok) m_edit->setCode(at, QStringLiteral("^[") + s + ']');
    } else if (code.startsWith(QLatin1String("$$"))) {
        const QString s = askFormula(code.mid(2).chopped(2).trimmed(), &ok);
        if (ok && !s.isEmpty()) m_edit->setCode(at, QStringLiteral("$$ ") + s + QStringLiteral(" $$"));
    } else if (code.startsWith('$')) {
        const QString s = askFormula(code.mid(1).chopped(1), &ok);
        if (ok && !s.isEmpty()) m_edit->setCode(at, '$' + s + '$');
    } else if (code.startsWith('{')) {
        compose::tree::Opts o = compose::tree::parseOpts(code.mid(1).chopped(1).section(' ', 1));
        const QString s = quoted(QInputDialog::getText(this, tr("Field to fill in"), tr("What is written in this field? (for example: first name)"), QLineEdit::Normal, o.value(QStringLiteral("name")), &ok));
        if (!ok || s.isEmpty()) return;
        o.insert(QStringLiteral("name"), QString(s).replace('{', '(').replace('}', ')'));
        m_edit->setCode(at, code.section(' ', 0, 0).remove('}') + ' ' + cp::optsText(o) + '}');
    } else if (code.startsWith(QLatin1String("```"))) {
        QDialog d(this);
        d.setWindowTitle(tr("Drawing"));
        auto* lay = new QVBoxLayout(&d);
        auto* seen = new QLabel(&d);
        seen->setMinimumSize(560, 260);
        seen->setAlignment(Qt::AlignCenter);
        seen->setStyleSheet(QStringLiteral("background: white; border: 1px solid #9aa4ae;"));
        lay->addWidget(seen);
        lay->addWidget(new QLabel(tr("Each line draws one thing; change the numbers and the names:"), &d));
        auto* e = new QPlainTextEdit(code.section('\n', 1), &d);
        e->setLayoutDirection(Qt::LeftToRight);
        lay->addWidget(e, 1);
        auto draw = [this, seen, e] {
            const qreal dpr = devicePixelRatioF();
            QPixmap p(seen->size() * dpr);
            p.setDevicePixelRatio(dpr);
            p.fill(Qt::white);
            QPainter pt(&p);
            pt.setRenderHint(QPainter::Antialiasing);
            const QSizeF s = drawing::size(e->toPlainText());
            const double k = std::min((seen->width() - 10) / std::max(1.0, s.width()), (seen->height() - 10) / std::max(1.0, s.height()));
            pt.translate((seen->width() - s.width() * k) / 2, 5);
            pt.scale(k, k);
            drawing::paint(pt, e->toPlainText(), QFont(m_edit->sheet().headFamily));
            pt.end();
            seen->setPixmap(p);
        };
        connect(e, &QPlainTextEdit::textChanged, &d, draw);
        QTimer::singleShot(0, &d, draw);
        auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
        lay->addWidget(bb);
        connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
        connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
        d.resize(640, 640);
        if (d.exec() == QDialog::Accepted) m_edit->setCode(at, code.section('\n', 0, 0) + '\n' + e->toPlainText().remove(QStringLiteral("```")));
    }
}

// the look of the words, where the mouse is: font and size, and under them bold, italic, underline and colours
void WriterWindow::wordsMenu(QMenu* m) {
    auto* w = new QWidget(m);
    auto* rows = new QVBoxLayout(w);
    rows->setContentsMargins(8, 6, 8, 6);
    rows->setSpacing(4);
    auto* first = new QHBoxLayout;
    auto* second = new QHBoxLayout;
    rows->addLayout(first);
    rows->addLayout(second);
    const auto now = m_edit->state();
    auto* family = new QComboBox(w);
    family->setAccessibleName(tr("Font"));
    family->setToolTip(tr("Font of the selected words"));
    family->setObjectName(QStringLiteral("menuFont"));
    family->setModel(m_family->model());
    family->setMinimumContentsLength(12);
    family->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    family->setCurrentIndex(family->findText(now.family, Qt::MatchFixedString));
    if (family->currentIndex() < 0) family->setPlaceholderText(now.family);
    first->addWidget(family, 1);
    auto* size = new QComboBox(w);
    size->setEditable(true);
    size->setInsertPolicy(QComboBox::NoInsert);
    size->setObjectName(QStringLiteral("menuSize"));
    size->setAccessibleName(tr("Size"));
    size->setToolTip(tr("Size of the selected words"));
    for (int i = 0; i < m_size->count(); ++i) size->addItem(m_size->itemText(i));
    size->setMinimumContentsLength(4);
    size->setEditText(QString::number(std::round(now.size * 10) / 10));
    first->addWidget(size);
    connect(family, &QComboBox::activated, this, [this, m, family] {
        m->close();
        m_edit->setFamily(family->currentText());
    });
    auto sized = [this, m, size] {
        const double v = size->currentText().toDouble();
        m->close();
        if (v > 0) m_edit->setSize(v);
    };
    connect(size, &QComboBox::activated, this, sized);
    connect(size->lineEdit(), &QLineEdit::returnPressed, this, sized);
    // (these stay open, for more than one)
    auto button = [&](const QString& icon, const QString& text, bool on, std::function<void(bool)> run) {
        auto* b = new QToolButton(w);
        b->setIcon(Icons::get(icon));
        b->setIconSize({20, 20});
        b->setAutoRaise(true);
        b->setCheckable(true);
        b->setChecked(on);
        b->setToolTip(text);
        b->setObjectName(QStringLiteral("menu-") + icon);
        b->setAccessibleName(text);
        connect(b, &QToolButton::toggled, this, [run = std::move(run)](bool x) { run(x); });
        second->addWidget(b);
    };
    button("bold", tr("Bold"), now.bold, [this](bool on) { m_edit->setBold(on); });
    button("italic", tr("Italic"), now.italic, [this](bool on) { m_edit->setItalic(on); });
    button("underline", tr("Underline"), now.underline, [this](bool on) { m_edit->setUnderlined(on); });
    second->addSpacing(6);
    for (const auto& [c, name] : {std::pair<QColor, QString>{QColor("#000000"), tr("Black")}, {QColor("#b3261e"), tr("Red")}, {QColor("#1f4e9e"), tr("Blue")}, {QColor("#1d7a46"), tr("Green")}, {QColor("#c2560a"), tr("Orange")}}) {
        auto* b = new QToolButton(w);
        b->setIcon(Icons::colorSwatch(c));
        b->setAutoRaise(true);
        b->setToolTip(name);
        b->setAccessibleName(name);
        connect(b, &QToolButton::clicked, this, [this, m, c = c] {
            m->close();
            m_edit->setInk(c);
        });
        second->addWidget(b);
    }
    second->addStretch(1);
    auto* a = new QWidgetAction(m);
    a->setDefaultWidget(w);
    QAction* top = m->actions().value(0);
    m->insertAction(top, a);
    m->insertSeparator(top);
}

void WriterWindow::thingMenu(QMenu* m, int at) {
    const QString code = m_edit->codeAt(at);
    const bool photo = code.startsWith(QLatin1String("![")), drawn = code.startsWith(QLatin1String("```"));
    auto item = [&](QMenu* to, const QString& icon, const QString& text, std::function<void()> run) {
        connect(to->addAction(icon.isEmpty() ? QIcon() : Icons::get(icon), text), &QAction::triggered, this, [run = std::move(run)] { run(); });
    };
    if (photo || drawn) {
        QMenu* sizes = m->addMenu(Icons::get("arrows-maximize"), tr("Size"));
        const double inner = m_edit->sheet().inner() / 72 * 25.4;
        for (const auto& [name, part] : {std::pair<QString, double>{tr("Small"), 0.3}, {tr("Medium"), 0.55}, {tr("Large"), 0.8}, {tr("As wide as the page"), 1.0}})
            item(sizes, {}, name, [this, at, code, mm = std::round(inner * part)] {
                auto o = cp::pictureOpts(code);
                o.insert(QStringLiteral("width"), QString::number(mm) + QStringLiteral("mm"));
                m_edit->setCode(at, cp::withOpts(code, o));
            });
        if (photo) {
            QMenu* where = m->addMenu(Icons::get("align-center"), tr("Place"));
            item(where, "align-right", tr("To the right"), [this] { m_edit->setSide(isRtl() ? 's' : 'e'); });
            item(where, "align-center", tr("Centred"), [this] { m_edit->setSide('c'); });
            item(where, "align-left", tr("To the left"), [this] { m_edit->setSide(isRtl() ? 'e' : 's'); });
        }
        if (drawn) item(m, "pencil", tr("Change the drawing..."), [this, at] { editThing(at); });
        item(m, "typography", tr("Words under the picture"), [this, at] { m_edit->nameUnder(at); });
        item(m, "accessible", tr("Description for blind readers..."), [this, at, code] {
            auto o = cp::pictureOpts(code);
            bool ok = false;
            const QString s = QInputDialog::getMultiLineText(this, tr("Description for blind readers"),
                                                             tr("People who do not see use a program that reads the PDF aloud. When it comes to this picture, it will say these words.\nThey are not seen on the page and are not printed. Without them the picture is only passed over."), o.value(QStringLiteral("alt")), &ok);
            if (!ok) return;
            quoted(s).isEmpty() ? (void)o.remove(QStringLiteral("alt")) : (void)o.insert(QStringLiteral("alt"), quoted(s).replace('{', '(').replace('}', ')'));
            m_edit->setCode(at, cp::withOpts(code, o));
        });
    } else if (code.startsWith(QLatin1String("^["))) item(m, "pencil", tr("Change the note..."), [this, at] { editThing(at); });
    else if (code.startsWith('$')) item(m, "pencil", tr("Change the formula..."), [this, at] { editThing(at); });
    else if (code.startsWith('{') && !code.startsWith(QLatin1String("{line"))) item(m, "pencil", tr("Name of the field..."), [this, at] { editThing(at); });
    item(m, "trash", tr("Delete"), [this] { m_edit->textCursor().removeSelectedText(); });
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
    const auto found = compose::locate(m_shownText.body, m_shownBodyLine, m_places, m_clauses, comments);
    const int end = m_edit->document()->characterCount() - 1;
    for (int k = 0; k < m_marks.size() && k < found.size(); ++k) {
        QTextCursor c(m_edit->document());
        c.setPosition(std::clamp(m_shownText.documentAt(found[k].from), 0, end));
        // (after its last letter: what comes next in the text may stand elsewhere)
        c.setPosition(std::clamp(found[k].to > found[k].from ? m_shownText.documentAt(found[k].to - 1) + 1 : m_shownText.documentAt(found[k].from), 0, end), QTextCursor::KeepAnchor);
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
        if (m.put.isEmpty()) m_edit->removeLines(m.at);
        else m.at.insertText(m.put);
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
    showPages(false);
    compose::Parts p = m_parts;
    const cp::Text t = m_edit->text();
    p.body = t.body;
    const auto found = compose::review(compose::join(p));
    const int body = int(m_parts.settings.size()) + 3;
    m_review->clear();
    m_reviewAt.clear();
    for (const auto& x : found) {
        QTextCursor c(m_edit->document());
        c.setPosition(std::clamp(t.documentAt(t.offsetOfLine(std::max(0, x.line - body))), 0, m_edit->document()->characterCount() - 1));
        m_reviewAt << c;
        auto* i = new QListWidgetItem(x.text, m_review);
        i->setToolTip(c.block().text().remove(QChar::ObjectReplacementCharacter).left(120));
    }
    m_reviewSays->setText(found.isEmpty() ? tr("Nothing was found. It is still worth reading it once yourself.") : tr("%n thing(s) to look at:", nullptr, int(found.size())));
    m_review->setVisible(!found.isEmpty());
    m_reviewBox->show();
    if (!found.isEmpty()) m_review->setFocus();
}

// ---- "as said in clause 7.2": the number of a clause, that stays right when the clauses move
void WriterWindow::insertClause() {
    const auto list = m_edit->numbers().list;
    if (list.isEmpty()) {
        if (QMessageBox::question(this, tr("Number of a clause"), tr("The clauses of this document are not numbered by Yeria. Number them (1, 1.1, 1.1.1)?"), QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes) != QMessageBox::Yes) return;
        const int at = m_edit->textCursor().position();
        m_parts.body = m_edit->text().body;
        m_parts.set(QStringLiteral("clauses"), QStringLiteral("yes"));
        m_edit->load(m_parts, m_dir);
        select(at, at);
        m_otherChange = true;
        changed();
        statusBar()->showMessage(m_edit->numbers().list.isEmpty() ? tr("Large headings and numbered items will have numbers of clauses. There are none yet.") : tr("The clauses are numbered now. Choose the number again."), 8000);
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
    for (const auto& c : list) l->addItem(QString(c.level * 4, QChar(' ')) + QChar(0x200F) + c.number + QStringLiteral("  ") + c.text.left(90));
    lay->addWidget(l, 1);
    const int here = m_edit->textCursor().block().position();
    connect(search, &QLineEdit::textChanged, l, [l, here, list](const QString& t) {
        int shown = -1, best = 0;
        for (int i = 0; i < l->count(); ++i) {
            const bool on = l->item(i)->text().contains(t, Qt::CaseInsensitive);
            l->item(i)->setHidden(!on);
            if (!on) continue;
            // the one that is called so, before the ones that mention it; and not the clause that is being written
            const auto& c = list[i];
            const int rank = c.position == here ? 1 : c.text.compare(t, Qt::CaseInsensitive) == 0 ? 4 : c.text.startsWith(t, Qt::CaseInsensitive) ? 3 : 2;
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
    const auto& c = list[l->currentRow()];
    static const QRegularExpression word(QStringLiteral("[\\p{L}\\p{N}]+"));
    QStringList w;
    for (auto it = word.globalMatch(c.text); it.hasNext() && w.size() < 3;) w << it.next().captured();
    m_edit->insertThing(QStringLiteral("[[") + m_edit->nameOfClause(c.position, w) + QStringLiteral("]]"));
}

void WriterWindow::find() {
    showPages(false);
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
    // the page as it is now
    const int at = m_edit->textCursor().position();
    p.body = m_edit->text().body;
    m_edit->load(p, m_dir);
    select(at, at);
    setPath(m_path);
    m_otherChange = true;
    changed();
    showState();
}

}  // namespace yeria
