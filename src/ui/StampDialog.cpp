#include "ui/StampDialog.h"

#include "app/Settings.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDate>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QRegularExpression>
#include <QVBoxLayout>

namespace yeria {

QImage StampDialog::render(const QString& words, const QString& date, const QString& name, const QColor& color) {
    const double k = 4.0;  // pixels per point: sharp when printed
    QFont big(QStringLiteral("Arial"));
    big.setBold(true);
    big.setPixelSize(int(22 * k));
    big.setLetterSpacing(QFont::PercentageSpacing, 104);
    QFont small(QStringLiteral("Arial"));
    small.setBold(true);
    small.setPixelSize(int(10 * k));
    const QFontMetricsF fb(big), fs(small);
    const QString second = QStringList{date, name}.filter(QRegularExpression(QStringLiteral("\\S"))).join(QStringLiteral("  ·  "));
    const double pad = 8 * k, gap = second.isEmpty() ? 0 : 3 * k;
    const double w = std::max(fb.horizontalAdvance(words), second.isEmpty() ? 0.0 : fs.horizontalAdvance(second)) + 2 * pad + 6 * k;
    const double h = fb.height() + (second.isEmpty() ? 0 : fs.height() + gap) + 2 * pad;
    QImage img(QSize(int(std::ceil(w)), int(std::ceil(h))), QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing);
    p.setRenderHint(QPainter::TextAntialiasing);
    QColor ink = color;
    ink.setAlpha(225);
    // a double frame with round corners, like a rubber stamp
    p.setPen(QPen(ink, 2.6 * k));
    p.setBrush(Qt::NoBrush);
    p.drawRoundedRect(QRectF(1.6 * k, 1.6 * k, w - 3.2 * k, h - 3.2 * k), 5 * k, 5 * k);
    p.setPen(QPen(ink, 0.9 * k));
    p.drawRoundedRect(QRectF(4.2 * k, 4.2 * k, w - 8.4 * k, h - 8.4 * k), 3.5 * k, 3.5 * k);
    p.setPen(ink);
    p.setFont(big);
    const QRectF top(0, pad, w, fb.height());
    p.drawText(top, Qt::AlignCenter, words);
    if (!second.isEmpty()) {
        p.setFont(small);
        p.drawText(QRectF(0, top.bottom() + gap, w, fs.height()), Qt::AlignCenter, second);
    }
    return img;
}

StampDialog::StampDialog(QWidget* parent) : QDialog(parent) {
    setWindowTitle(tr("Stamp"));
    auto* lay = new QVBoxLayout(this);
    auto* chooseLabel = new QLabel(tr("&Choose a stamp:"), this);
    lay->addWidget(chooseLabel);
    m_list = new QListWidget(this);
    m_list->setAccessibleName(tr("Stamps"));
    chooseLabel->setBuddy(m_list);
    for (const QString& s : {tr("Received"), tr("Approved"), tr("Rejected"), tr("True copy of the original"), tr("Paid"), tr("Draft"),
                             tr("Confidential"), tr("Urgent"), tr("For your attention"), tr("A copy")})
        m_list->addItem(s);
    m_list->addItem(tr("Other text..."));
    m_list->setMinimumHeight(190);
    lay->addWidget(m_list, 1);
    auto* form = new QFormLayout;
    m_custom = new QLineEdit(this);
    m_custom->setPlaceholderText(tr("The words of the stamp"));
    form->addRow(tr("Other text:"), m_custom);
    m_date = new QCheckBox(tr("With today's date"), this);
    form->addRow(m_date);
    auto* nameRow = new QHBoxLayout;
    m_name = new QCheckBox(tr("With a name:"), this);
    m_nameEdit = new QLineEdit(Settings::instance().author(), this);
    m_nameEdit->setAccessibleName(tr("Name on the stamp"));
    nameRow->addWidget(m_name);
    nameRow->addWidget(m_nameEdit, 1);
    form->addRow(nameRow);
    m_color = new QComboBox(this);
    m_color->addItem(tr("Red"), QColor(200, 20, 30));
    m_color->addItem(tr("Blue"), QColor(20, 50, 170));
    m_color->addItem(tr("Green"), QColor(10, 120, 50));
    m_color->addItem(tr("Black"), QColor(20, 20, 20));
    form->addRow(tr("Colour:"), m_color);
    lay->addLayout(form);
    m_preview = new QLabel(this);
    m_preview->setMinimumHeight(110);
    m_preview->setAlignment(Qt::AlignCenter);
    m_preview->setStyleSheet("background: white; border: 1px solid #999");
    m_preview->setAccessibleName(tr("Stamp preview"));
    lay->addWidget(m_preview);
    auto* info = new QLabel(tr("After choosing, click on the page where the stamp should go."), this);
    info->setWordWrap(true);
    lay->addWidget(info);
    auto* bb = new QDialogButtonBox(this);
    QPushButton* place = bb->addButton(tr("Place the stamp"), QDialogButtonBox::AcceptRole);
    place->setDefault(true);
    bb->addButton(tr("Cancel"), QDialogButtonBox::RejectRole);
    lay->addWidget(bb);
    connect(bb, &QDialogButtonBox::accepted, this, [this] {
        if (words().isEmpty()) {
            m_custom->setFocus();
            return;
        }
        auto& s = Settings::instance().raw();
        s.setValue("stamp/last", m_list->currentRow());
        s.setValue("stamp/custom", m_custom->text());
        s.setValue("stamp/date", m_date->isChecked());
        s.setValue("stamp/name", m_name->isChecked());
        s.setValue("stamp/nameText", m_nameEdit->text());
        s.setValue("stamp/color", m_color->currentIndex());
        accept();
    });
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(m_list, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row == m_list->count() - 1) m_custom->setFocus();
        updatePreview();
    });
    connect(m_list, &QListWidget::itemDoubleClicked, place, &QPushButton::click);
    connect(m_custom, &QLineEdit::textEdited, this, [this] {
        m_list->setCurrentRow(m_list->count() - 1);
        updatePreview();
    });
    for (QCheckBox* c : {m_date, m_name}) connect(c, &QCheckBox::toggled, this, &StampDialog::updatePreview);
    connect(m_nameEdit, &QLineEdit::textChanged, this, &StampDialog::updatePreview);
    connect(m_color, &QComboBox::currentIndexChanged, this, &StampDialog::updatePreview);

    auto& s = Settings::instance().raw();
    m_custom->setText(s.value("stamp/custom").toString());
    m_date->setChecked(s.value("stamp/date", true).toBool());
    m_name->setChecked(s.value("stamp/name", false).toBool());
    if (s.contains("stamp/nameText")) m_nameEdit->setText(s.value("stamp/nameText").toString());
    m_color->setCurrentIndex(s.value("stamp/color", 0).toInt());
    m_list->setCurrentRow(std::clamp(s.value("stamp/last", 0).toInt(), 0, int(m_list->count()) - 1));
    m_list->setFocus();
    resize(460, 600);
    updatePreview();
}

QString StampDialog::words() const {
    const int row = m_list->currentRow();
    if (row < 0) return {};
    return row == m_list->count() - 1 ? m_custom->text().trimmed() : m_list->item(row)->text();
}

QString StampDialog::text() const {
    QStringList parts{words()};
    if (m_date->isChecked()) parts << QLocale().toString(QDate::currentDate(), QLocale::ShortFormat);
    if (m_name->isChecked() && !m_nameEdit->text().trimmed().isEmpty()) parts << m_nameEdit->text().trimmed();
    return parts.join(QStringLiteral(", "));
}

QImage StampDialog::image() const {
    if (words().isEmpty()) return {};
    return render(words(), m_date->isChecked() ? QDate::currentDate().toString(QStringLiteral("dd.MM.yyyy")) : QString(),
                  m_name->isChecked() ? m_nameEdit->text().trimmed() : QString(), m_color->currentData().value<QColor>());
}

void StampDialog::updatePreview() {
    m_nameEdit->setEnabled(m_name->isChecked());
    const QImage img = image();
    if (img.isNull()) {
        m_preview->setPixmap({});
        m_preview->setText(tr("Type the words of the stamp"));
        return;
    }
    QImage shown(img.size(), QImage::Format_ARGB32);
    shown.fill(Qt::white);
    QPainter p(&shown);
    p.drawImage(0, 0, img);
    p.end();
    m_preview->setPixmap(QPixmap::fromImage(shown).scaled(QSize(380, 100), Qt::KeepAspectRatio, Qt::SmoothTransformation));
}

}  // namespace yeria
