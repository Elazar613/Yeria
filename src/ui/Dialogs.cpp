#include "ui/Dialogs.h"
#include "app/ShownPath.h"

#include "app/Icons.h"
#include "app/Settings.h"
#include "core/Ocr.h"
#include "core/PdfDocument.h"
#include "core/Pdfium.h"
#include "core/QpdfTools.h"

#include <QApplication>
#include <QPainter>
#include <QFontMetricsF>
#include <QSettings>
#include <cmath>
#include <QButtonGroup>
#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDir>
#include <QRandomGenerator>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QUrl>
#include <QFontComboBox>
#include "ui/FontChoice.h"
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QImageReader>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QSpinBox>
#include <QTabWidget>
#include <QToolButton>
#include <QVBoxLayout>

namespace yeria {

static QDialogButtonBox* okCancel(QDialog* d, const QString& okText = {}) {
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, d);
    if (!okText.isEmpty()) bb->button(QDialogButtonBox::Ok)->setText(okText);
    bb->button(QDialogButtonBox::Cancel)->setText(QDialog::tr("Cancel"));
    if (okText.isEmpty()) bb->button(QDialogButtonBox::Ok)->setText(QDialog::tr("OK"));
    QObject::connect(bb, &QDialogButtonBox::accepted, d, &QDialog::accept);
    QObject::connect(bb, &QDialogButtonBox::rejected, d, &QDialog::reject);
    return bb;
}

QSizeF paperSize(const QString& id) {
    if (id == "A3") return {841.89, 1190.55};
    if (id == "A5") return {419.53, 595.28};
    if (id == "Letter") return {612, 792};
    if (id == "Legal") return {612, 1008};
    return {595.28, 841.89};
}

// ============================================================ PageSelector
PageSelector::PageSelector(int count, int current, QWidget* parent, bool defaultAll)
    : QWidget(parent), m_count(count), m_current(current) {
    auto* lay = new QGridLayout(this);
    lay->setContentsMargins(0, 0, 0, 0);
    m_all = new QRadioButton(tr("All pages (%1)").arg(count), this);
    m_current_ = new QRadioButton(tr("Current page (%1)").arg(current + 1), this);
    m_range = new QRadioButton(tr("Pages:"), this);
    m_edit = new QLineEdit(this);
    m_edit->setPlaceholderText(tr("e.g. 1-3, 5, 8-"));
    m_edit->setLayoutDirection(Qt::LeftToRight);
    lay->addWidget(m_all, 0, 0, 1, 2);
    lay->addWidget(m_current_, 1, 0, 1, 2);
    lay->addWidget(m_range, 2, 0);
    lay->addWidget(m_edit, 2, 1);
    (defaultAll ? m_all : m_current_)->setChecked(true);
    connect(m_edit, &QLineEdit::textEdited, this, [this] { m_range->setChecked(true); });
}

void PageSelector::setRange(const QString& r) {
    m_edit->setText(r);
    m_range->setChecked(true);
}

QList<int> PageSelector::pages(bool* ok) const {
    if (ok) *ok = true;
    if (m_all->isChecked()) return tools::parsePageRange("all", m_count);
    if (m_current_->isChecked()) return {m_current};
    return tools::parsePageRange(m_edit->text(), m_count, ok);
}

// ============================================================ ColorButton
ColorButton::ColorButton(const QColor& c, QWidget* parent) : QWidget(parent) {
    auto* lay = new QHBoxLayout(this);
    lay->setContentsMargins(0, 0, 0, 0);
    m_btn = new QToolButton(this);
    m_btn->setIconSize(QSize(20, 20));
    m_btn->setAutoRaise(false);
    lay->addWidget(m_btn);
    lay->addStretch();
    setColor(c);
    connect(m_btn, &QToolButton::clicked, this, [this] {
        QColor c = QColorDialog::getColor(m_color, this, tr("Choose color"), QColorDialog::ShowAlphaChannel);
        if (c.isValid()) setColor(c);
    });
}

void ColorButton::setColor(const QColor& c) {
    m_color = c;
    m_btn->setIcon(Icons::colorSwatch(c));
    m_btn->setToolTip(c.name());
    emit colorChanged(c);
}

// ============================================================ password
QString askPassword(QWidget* parent, const QString& fileName, bool retry, bool* ok) {
    QString msg = retry ? QDialog::tr("Incorrect password. Try again.\n\n%1").arg(fileName)
                        : QDialog::tr("The document \"%1\" is protected.\nEnter the password to open it:").arg(fileName);
    return QInputDialog::getText(parent, QDialog::tr("Password required"), msg, QLineEdit::Password, QString(), ok);
}

// ============================================================ EncryptDialog
EncryptDialog::EncryptDialog(QWidget* parent) : QDialog(parent) {
    setWindowTitle(tr("Protect with password"));
    auto* lay = new QVBoxLayout(this);
    auto* openBox = new QGroupBox(tr("Password to open the document"), this);
    auto* of = new QFormLayout(openBox);
    m_requireOpen = new QCheckBox(tr("Require a password to open the document"), openBox);
    m_requireOpen->setChecked(true);
    m_user = new QLineEdit(openBox);
    m_user2 = new QLineEdit(openBox);
    m_user->setEchoMode(QLineEdit::Password);
    m_user2->setEchoMode(QLineEdit::Password);
    of->addRow(m_requireOpen);
    of->addRow(tr("Password:"), m_user);
    of->addRow(tr("Confirm:"), m_user2);
    connect(m_requireOpen, &QCheckBox::toggled, m_user, &QWidget::setEnabled);
    connect(m_requireOpen, &QCheckBox::toggled, m_user2, &QWidget::setEnabled);
    lay->addWidget(openBox);

    auto* permBox = new QGroupBox(tr("Permissions (owner password)"), this);
    auto* pf = new QFormLayout(permBox);
    m_owner = new QLineEdit(permBox);
    m_owner2 = new QLineEdit(permBox);
    m_owner->setEchoMode(QLineEdit::Password);
    m_owner2->setEchoMode(QLineEdit::Password);
    pf->addRow(tr("Owner password:"), m_owner);
    pf->addRow(tr("Confirm:"), m_owner2);
    m_print = new QCheckBox(tr("Allow printing"), permBox);
    m_highRes = new QCheckBox(tr("Allow high quality printing"), permBox);
    m_copy = new QCheckBox(tr("Allow copying text and images"), permBox);
    m_modify = new QCheckBox(tr("Allow editing"), permBox);
    m_annotate = new QCheckBox(tr("Allow comments"), permBox);
    m_forms = new QCheckBox(tr("Allow filling forms and signing"), permBox);
    m_assemble = new QCheckBox(tr("Allow inserting, deleting and rotating pages"), permBox);
    m_metadata = new QCheckBox(tr("Encrypt metadata (title, author...)"), permBox);
    for (QCheckBox* c : {m_print, m_highRes, m_forms, m_metadata}) c->setChecked(true);
    for (QCheckBox* c : {m_print, m_highRes, m_copy, m_modify, m_annotate, m_forms, m_assemble, m_metadata}) pf->addRow(c);
    lay->addWidget(permBox);
    auto* note = new QLabel(tr("Encryption: AES-256. Keep your passwords safe - they cannot be recovered."), this);
    note->setWordWrap(true);
    lay->addWidget(note);
    lay->addWidget(okCancel(this, tr("Protect")));
}

void EncryptDialog::accept() {
    if (m_requireOpen->isChecked()) {
        if (m_user->text().isEmpty()) {
            QMessageBox::warning(this, windowTitle(), tr("Enter a password to open the document."));
            return;
        }
        if (m_user->text() != m_user2->text()) {
            QMessageBox::warning(this, windowTitle(), tr("The open passwords do not match."));
            return;
        }
    }
    if (m_owner->text() != m_owner2->text()) {
        QMessageBox::warning(this, windowTitle(), tr("The owner passwords do not match."));
        return;
    }
    if (m_owner->text().isEmpty() && !m_requireOpen->isChecked()) {
        QMessageBox::warning(this, windowTitle(), tr("Enter at least one password."));
        return;
    }
    if (!m_owner->text().isEmpty() && m_owner->text() == m_user->text() && m_requireOpen->isChecked()) {
        QMessageBox::warning(this, windowTitle(), tr("The owner password must be different from the open password."));
        return;
    }
    QDialog::accept();
}

qpdftools::EncryptOptions EncryptDialog::options() const {
    qpdftools::EncryptOptions o;
    o.userPassword = m_requireOpen->isChecked() ? m_user->text() : QString();
    o.ownerPassword = m_owner->text().isEmpty() ? QStringLiteral("%1").arg(QRandomGenerator::system()->generate64(), 16, 16, QChar('0')) +
                                                      QString::number(QRandomGenerator::system()->generate64(), 36)
                                                : m_owner->text();
    o.allowPrint = m_print->isChecked();
    o.allowHighResPrint = m_highRes->isChecked();
    o.allowCopy = m_copy->isChecked();
    o.allowModify = m_modify->isChecked();
    o.allowAnnotate = m_annotate->isChecked();
    o.allowFillForms = m_forms->isChecked();
    o.allowAssemble = m_assemble->isChecked();
    o.encryptMetadata = m_metadata->isChecked();
    return o;
}

// ============================================================ WatermarkDialog
WatermarkDialog::WatermarkDialog(int pageCount, int current, QWidget* parent, const QImage& page) : QDialog(parent), m_page(page) {
    setWindowTitle(tr("Watermark"));
    auto* outer = new QHBoxLayout(this);
    auto* lay = new QVBoxLayout;
    outer->addLayout(lay, 1);
    auto* f = new QFormLayout;
    m_textMode = new QRadioButton(tr("Text"), this);
    m_imageMode = new QRadioButton(tr("Image"), this);
    m_textMode->setChecked(true);
    auto* modeRow = new QHBoxLayout;
    modeRow->addWidget(m_textMode);
    modeRow->addWidget(m_imageMode);
    modeRow->addStretch();
    f->addRow(tr("Type:"), modeRow);
    m_text = new QLineEdit(tr("CONFIDENTIAL"), this);
    f->addRow(tr("Text:"), m_text);
    auto* imgRow = new QHBoxLayout;
    m_imagePath = new QLineEdit(this);
    auto* browse = new QPushButton(tr("Browse..."), this);
    imgRow->addWidget(m_imagePath);
    imgRow->addWidget(browse);
    f->addRow(tr("Image:"), imgRow);
    connect(browse, &QPushButton::clicked, this, [this] {
        QString p = QFileDialog::getOpenFileName(this, tr("Choose image"), QString(), tr("Images (*.png *.jpg *.jpeg *.bmp *.gif *.webp)"));
        if (!p.isEmpty()) {
            m_imagePath->setText(p);
            m_imageMode->setChecked(true);
        }
    });
    m_font = new QFontComboBox(this);
    onlyEmbeddable(m_font);
    m_font->setCurrentFont(QFont("Arial"));
    f->addRow(tr("Font:"), m_font);
    m_color = new ColorButton(QColor(200, 0, 0), this);
    f->addRow(tr("Color:"), m_color);
    m_opacity = new QSpinBox(this);
    m_opacity->setRange(2, 100);
    m_opacity->setValue(25);
    m_opacity->setSuffix(" %");
    f->addRow(tr("Opacity:"), m_opacity);
    m_angle = new QSpinBox(this);
    m_angle->setRange(-180, 180);
    m_angle->setValue(45);
    m_angle->setSuffix(QStringLiteral("°"));
    f->addRow(tr("Angle:"), m_angle);
    m_size = new QSpinBox(this);
    m_size->setRange(5, 100);
    m_size->setValue(60);
    m_size->setSuffix(" %");
    f->addRow(tr("Size (of page):"), m_size);
    m_behind = new QCheckBox(tr("Place behind page content"), this);
    f->addRow(m_behind);
    lay->addLayout(f);
    auto* pg = new QGroupBox(tr("Pages"), this);
    auto* pgl = new QVBoxLayout(pg);
    m_pages = new PageSelector(pageCount, current, pg, true);
    pgl->addWidget(m_pages);
    lay->addWidget(pg);
    lay->addWidget(okCancel(this, tr("Add watermark")));

    // the last choices, and a preview on the page that changes with them
    QSettings& st = Settings::instance().raw();
    st.beginGroup(QStringLiteral("watermark"));
    m_text->setText(st.value(QStringLiteral("text"), m_text->text()).toString());
    m_imagePath->setText(st.value(QStringLiteral("image")).toString());
    if (st.value(QStringLiteral("imageMode"), false).toBool() && !m_imagePath->text().isEmpty()) m_imageMode->setChecked(true);
    if (st.contains(QStringLiteral("font"))) m_font->setCurrentFont(QFont(st.value(QStringLiteral("font")).toString()));
    m_color->setColor(QColor::fromString(st.value(QStringLiteral("color"), m_color->color().name()).toString()));
    m_opacity->setValue(st.value(QStringLiteral("opacity"), m_opacity->value()).toInt());
    m_angle->setValue(st.value(QStringLiteral("angle"), m_angle->value()).toInt());
    m_size->setValue(st.value(QStringLiteral("size"), m_size->value()).toInt());
    m_behind->setChecked(st.value(QStringLiteral("behind"), false).toBool());
    st.endGroup();
    if (!m_page.isNull()) {
        m_preview = new QLabel(this);
        m_preview->setAccessibleName(tr("Preview of the watermark on the page"));
        m_preview->setFrameShape(QFrame::Box);
        m_preview->setAlignment(Qt::AlignCenter);
        auto* pv = new QVBoxLayout;
        pv->addWidget(new QLabel(tr("Preview:"), this));
        pv->addWidget(m_preview);
        pv->addStretch();
        outer->addLayout(pv);
        for (QLineEdit* e : {m_text, m_imagePath}) connect(e, &QLineEdit::textChanged, this, &WatermarkDialog::updatePreview);
        for (QSpinBox* b : {m_opacity, m_angle, m_size}) connect(b, &QSpinBox::valueChanged, this, &WatermarkDialog::updatePreview);
        connect(m_font, &QFontComboBox::currentFontChanged, this, &WatermarkDialog::updatePreview);
        connect(m_textMode, &QRadioButton::toggled, this, &WatermarkDialog::updatePreview);
        connect(m_behind, &QCheckBox::toggled, this, &WatermarkDialog::updatePreview);
        connect(m_color, &ColorButton::colorChanged, this, &WatermarkDialog::updatePreview);
        updatePreview();
    }
}

void WatermarkDialog::updatePreview() {
    if (!m_preview || m_page.isNull()) return;
    const tools::WatermarkOptions o = options();
    QImage img = m_page.convertToFormat(QImage::Format_ARGB32);
    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    p.setOpacity(o.behind ? o.opacity * 0.6 : o.opacity);  // behind the content: partly hidden by it
    p.translate(img.width() / 2.0, img.height() / 2.0);
    p.rotate(-o.angle);
    if (!o.text.isEmpty()) {
        QFont f = o.font;
        f.setPixelSize(100);
        const double w = QFontMetricsF(f).horizontalAdvance(o.text);
        const double want = std::hypot(img.width(), img.height()) * o.relativeSize;
        f.setPixelSize(std::max(4, int(100 * want / std::max(1.0, w))));
        p.setFont(f);
        p.setPen(o.color);
        const QFontMetricsF fm(f);
        p.drawText(QPointF(-fm.horizontalAdvance(o.text) / 2, fm.ascent() / 2 - fm.descent() / 2), o.text);
    } else if (!o.image.isNull()) {
        const double w = img.width() * o.relativeSize;
        const QImage im = o.image.scaledToWidth(std::max(1, int(w)), Qt::SmoothTransformation);
        p.drawImage(QPointF(-im.width() / 2.0, -im.height() / 2.0), im);
    }
    p.end();
    m_preview->setPixmap(QPixmap::fromImage(img));
}

void WatermarkDialog::remember() const {
    QSettings& st = Settings::instance().raw();
    st.beginGroup(QStringLiteral("watermark"));
    st.setValue(QStringLiteral("text"), m_text->text());
    st.setValue(QStringLiteral("image"), m_imagePath->text());
    st.setValue(QStringLiteral("imageMode"), m_imageMode->isChecked());
    st.setValue(QStringLiteral("font"), m_font->currentFont().family());
    st.setValue(QStringLiteral("color"), m_color->color().name());
    st.setValue(QStringLiteral("opacity"), m_opacity->value());
    st.setValue(QStringLiteral("angle"), m_angle->value());
    st.setValue(QStringLiteral("size"), m_size->value());
    st.setValue(QStringLiteral("behind"), m_behind->isChecked());
    st.endGroup();
}

tools::WatermarkOptions WatermarkDialog::options() const {
    tools::WatermarkOptions o;
    if (m_textMode->isChecked()) o.text = m_text->text();
    else {
        QImageReader r(m_imagePath->text());
        r.setAutoTransform(true);
        o.image = r.read();
    }
    o.font = m_font->currentFont();
    o.font.setBold(true);
    o.color = m_color->color();
    o.opacity = m_opacity->value() / 100.0;
    o.angle = m_angle->value();
    o.relativeSize = m_size->value() / 100.0;
    o.behind = m_behind->isChecked();
    o.pages = m_pages->pages();
    return o;
}

// ============================================================ HeaderFooterDialog
HeaderFooterDialog::HeaderFooterDialog(int pageCount, int current, QWidget* parent, bool bates) : QDialog(parent) {
    setWindowTitle(bates ? tr("Bates numbering") : tr("Header, footer and page numbers"));
    auto* lay = new QVBoxLayout(this);
    auto* grid = new QGridLayout;
    grid->addWidget(new QLabel(tr("Left"), this), 0, 1);
    grid->addWidget(new QLabel(tr("Center"), this), 0, 2);
    grid->addWidget(new QLabel(tr("Right"), this), 0, 3);
    grid->addWidget(new QLabel(tr("Header:"), this), 1, 0);
    grid->addWidget(new QLabel(tr("Footer:"), this), 2, 0);
    m_hl = new QLineEdit(this);
    m_hc = new QLineEdit(this);
    m_hr = new QLineEdit(this);
    m_fl = new QLineEdit(this);
    m_fc = new QLineEdit(bates ? QString() : tr("Page {page} of {pages}"), this);
    m_fr = new QLineEdit(bates ? QStringLiteral("{bates}") : QString(), this);
    grid->addWidget(m_hl, 1, 1);
    grid->addWidget(m_hc, 1, 2);
    grid->addWidget(m_hr, 1, 3);
    grid->addWidget(m_fl, 2, 1);
    grid->addWidget(m_fc, 2, 2);
    grid->addWidget(m_fr, 2, 3);
    lay->addLayout(grid);
    auto* hint = new QLabel(tr("Fields: {page} {pages} {date} {time} {file} {title} {bates}"), this);
    hint->setStyleSheet("color: gray");
    lay->addWidget(hint);
    auto* f = new QFormLayout;
    m_font = new QFontComboBox(this);
    onlyEmbeddable(m_font);
    m_font->setCurrentFont(QFont("Arial"));
    f->addRow(tr("Font:"), m_font);
    m_size = new QDoubleSpinBox(this);
    m_size->setRange(4, 72);
    m_size->setValue(10);
    f->addRow(tr("Size:"), m_size);
    m_color = new ColorButton(Qt::black, this);
    f->addRow(tr("Color:"), m_color);
    m_margin = new QSpinBox(this);
    m_margin->setRange(0, 200);
    m_margin->setValue(24);
    m_margin->setSuffix(tr(" pt"));
    f->addRow(tr("Margin:"), m_margin);
    m_start = new QSpinBox(this);
    m_start->setRange(0, 9999999);
    m_start->setValue(1);
    f->addRow(bates ? tr("Start number:") : tr("First page number:"), m_start);
    m_batesPrefix = new QLineEdit(this);
    m_digits = new QSpinBox(this);
    m_digits->setRange(1, 12);
    m_digits->setValue(6);
    if (bates) {
        f->addRow(tr("Prefix:"), m_batesPrefix);
        f->addRow(tr("Digits:"), m_digits);
    } else {
        m_batesPrefix->hide();
        m_digits->hide();
    }
    lay->addLayout(f);
    auto* pg = new QGroupBox(tr("Pages"), this);
    auto* pgl = new QVBoxLayout(pg);
    m_pages = new PageSelector(pageCount, current, pg, true);
    pgl->addWidget(m_pages);
    lay->addWidget(pg);
    lay->addWidget(okCancel(this, tr("Apply")));
}

tools::HeaderFooterOptions HeaderFooterDialog::options() const {
    tools::HeaderFooterOptions o;
    o.headerLeft = m_hl->text();
    o.headerCenter = m_hc->text();
    o.headerRight = m_hr->text();
    o.footerLeft = m_fl->text();
    o.footerCenter = m_fc->text();
    o.footerRight = m_fr->text();
    o.font = m_font->currentFont();
    o.font.setPointSizeF(m_size->value());
    o.color = m_color->color();
    o.margin = m_margin->value();
    o.startNumber = m_start->value();
    o.batesPrefix = m_batesPrefix->text();
    o.batesDigits = m_digits->value();
    o.pages = m_pages->pages();
    return o;
}

// ============================================================ PropertiesDialog
PropertiesDialog::PropertiesDialog(PdfDocument* doc, QWidget* parent) : QDialog(parent) {
    setWindowTitle(tr("Document properties"));
    auto* lay = new QVBoxLayout(this);
    auto* desc = new QGroupBox(tr("Description"), this);
    auto* df = new QFormLayout(desc);
    const QList<QPair<QString, QString>> keys = {{"Title", tr("Title:")}, {"Author", tr("Author:")},
                                                 {"Subject", tr("Subject:")}, {"Keywords", tr("Keywords:")}};
    for (const auto& [k, label] : keys) {
        QString v = doc->metadata(k);
        m_original[k] = v;
        auto* e = new QLineEdit(v, desc);
        m_fields[k] = e;
        df->addRow(label, e);
    }
    lay->addWidget(desc);
    auto* info = new QGroupBox(tr("Information"), this);
    auto* inf = new QFormLayout(info);
    auto add = [&](const QString& k, const QString& v) {
        auto* l = new QLabel(v, info);
        l->setTextInteractionFlags(Qt::TextSelectableByMouse);
        l->setWordWrap(true);
        inf->addRow(k, l);
    };
    QFileInfo fi(doc->filePath());
    add(tr("File:"), doc->filePath().isEmpty() ? tr("(not saved)") : shownPath(doc->filePath()));
    if (fi.exists()) add(tr("Size:"), QLocale().formattedDataSize(fi.size()));
    add(tr("Pages:"), QString::number(doc->pageCount()));
    QSizeF ps = doc->pageSize(0);
    add(tr("Page size:"), tr("%1 × %2 mm").arg(ps.width() * 25.4 / 72, 0, 'f', 0).arg(ps.height() * 25.4 / 72, 0, 'f', 0));
    add(tr("PDF version:"), QStringLiteral("%1.%2").arg(doc->fileVersion() / 10).arg(doc->fileVersion() % 10));
    add(tr("Creator:"), doc->metadata("Creator"));
    add(tr("Producer:"), doc->metadata("Producer"));
    add(tr("Created:"), doc->metadata("CreationDate"));
    add(tr("Modified:"), doc->metadata("ModDate"));
    add(tr("Tagged (accessible):"), doc->isTagged() ? tr("Yes") : tr("No"));
    add(tr("Forms:"), doc->hasForm() ? tr("Yes") : tr("No"));
    add(tr("Digital signatures:"), QString::number(doc->signatureCount()));
    lay->addWidget(info);
    auto* sec = new QGroupBox(tr("Security"), this);
    auto* sf = new QFormLayout(sec);
    if (!doc->isEncrypted()) {
        sf->addRow(new QLabel(tr("No security"), sec));
    } else {
        sf->addRow(tr("Encryption:"), new QLabel(tr("Standard security, revision %1").arg(doc->securityRevision()), sec));
        unsigned long p = doc->permissions();
        auto yes = [&](unsigned long bit) { return (p & bit) ? tr("Allowed") : tr("Not allowed"); };
        sf->addRow(tr("Printing:"), new QLabel(yes(1 << 2), sec));
        sf->addRow(tr("Editing:"), new QLabel(yes(1 << 3), sec));
        sf->addRow(tr("Copying:"), new QLabel(yes(1 << 4), sec));
        sf->addRow(tr("Comments:"), new QLabel(yes(1 << 5), sec));
        sf->addRow(tr("Filling forms:"), new QLabel(yes(1 << 8), sec));
        sf->addRow(tr("Page assembly:"), new QLabel(yes(1 << 10), sec));
    }
    lay->addWidget(sec);
    m_removeXmp = new QCheckBox(tr("Remove XMP metadata"), this);
    lay->addWidget(m_removeXmp);
    lay->addWidget(okCancel(this));
}

QMap<QString, QString> PropertiesDialog::changedInfo() const {
    QMap<QString, QString> out;
    for (auto it = m_fields.cbegin(); it != m_fields.cend(); ++it)
        if (it.value()->text() != m_original.value(it.key())) out[it.key()] = it.value()->text();
    return out;
}

bool PropertiesDialog::removeXmp() const { return m_removeXmp->isChecked(); }

// ============================================================ CompressDialog
CompressDialog::CompressDialog(QWidget* parent) : QDialog(parent) {
    setWindowTitle(tr("Reduce file size"));
    auto* lay = new QVBoxLayout(this);
    auto* f = new QFormLayout;
    m_preset = new QComboBox(this);
    m_preset->addItems({tr("Screen (smallest, 96 dpi)"), tr("E-mail (120 dpi)"), tr("Balanced (150 dpi)"),
                        tr("Print (300 dpi)"), tr("Lossless (structure only)")});
    m_preset->setCurrentIndex(2);
    f->addRow(tr("Quality:"), m_preset);
    m_images = new QCheckBox(tr("Downsample and recompress images"), this);
    m_images->setChecked(true);
    f->addRow(m_images);
    m_dpi = new QSpinBox(this);
    m_dpi->setRange(50, 600);
    m_dpi->setValue(150);
    m_dpi->setSuffix(" dpi");
    f->addRow(tr("Maximum image resolution:"), m_dpi);
    m_quality = new QSpinBox(this);
    m_quality->setRange(10, 100);
    m_quality->setValue(70);
    f->addRow(tr("JPEG quality:"), m_quality);
    m_gray = new QCheckBox(tr("Convert images to grayscale"), this);
    f->addRow(m_gray);
    m_objStreams = new QCheckBox(tr("Compress document structure (object streams)"), this);
    m_objStreams->setChecked(true);
    f->addRow(m_objStreams);
    m_linearize = new QCheckBox(tr("Optimize for fast web view"), this);
    f->addRow(m_linearize);
    lay->addLayout(f);
    connect(m_preset, &QComboBox::currentIndexChanged, this, [this](int i) {
        static const int dpi[] = {96, 120, 150, 300, 300};
        static const int q[] = {55, 65, 70, 85, 85};
        m_dpi->setValue(dpi[i]);
        m_quality->setValue(q[i]);
        m_images->setChecked(i < 4);
    });
    lay->addWidget(okCancel(this, tr("Compress")));
}

bool CompressDialog::compressImages() const { return m_images->isChecked(); }
tools::CompressImagesOptions CompressDialog::imageOptions() const {
    tools::CompressImagesOptions o;
    o.maxDpi = m_dpi->value();
    o.jpegQuality = m_quality->value();
    o.grayscale = m_gray->isChecked();
    return o;
}
qpdftools::OptimizeOptions CompressDialog::optimizeOptions() const {
    qpdftools::OptimizeOptions o;
    o.objectStreams = m_objStreams->isChecked();
    o.linearize = m_linearize->isChecked();
    return o;
}

// ============================================================ ExportImagesDialog
ExportImagesDialog::ExportImagesDialog(int pageCount, int current, QWidget* parent) : QDialog(parent) {
    setWindowTitle(tr("Export pages as images"));
    auto* lay = new QVBoxLayout(this);
    auto* f = new QFormLayout;
    m_format = new QComboBox(this);
    m_format->addItem("PNG", "png");
    m_format->addItem("JPEG", "jpg");
    m_format->addItem("TIFF", "tiff");
    m_format->addItem("WebP", "webp");
    m_format->addItem("BMP", "bmp");
    f->addRow(tr("Format:"), m_format);
    m_dpi = new QSpinBox(this);
    m_dpi->setRange(36, 1200);
    m_dpi->setValue(150);
    m_dpi->setSuffix(" dpi");
    f->addRow(tr("Resolution:"), m_dpi);
    m_quality = new QSpinBox(this);
    m_quality->setRange(10, 100);
    m_quality->setValue(90);
    f->addRow(tr("Quality (JPEG/WebP):"), m_quality);
    lay->addLayout(f);
    auto* pg = new QGroupBox(tr("Pages"), this);
    auto* pgl = new QVBoxLayout(pg);
    m_pages = new PageSelector(pageCount, current, pg, true);
    pgl->addWidget(m_pages);
    lay->addWidget(pg);
    lay->addWidget(okCancel(this, tr("Export")));
}
QString ExportImagesDialog::format() const { return m_format->currentData().toString(); }
int ExportImagesDialog::dpi() const { return m_dpi->value(); }
int ExportImagesDialog::quality() const { return m_quality->value(); }
QList<int> ExportImagesDialog::pages() const { return m_pages->pages(); }

// ============================================================ PageRangeDialog
PageRangeDialog::PageRangeDialog(const QString& title, const QString& text, int pageCount, int current, QWidget* parent, bool defaultAll)
    : QDialog(parent) {
    setWindowTitle(title);
    auto* lay = new QVBoxLayout(this);
    if (!text.isEmpty()) {
        auto* l = new QLabel(text, this);
        l->setWordWrap(true);
        lay->addWidget(l);
    }
    m_pages = new PageSelector(pageCount, current, this, defaultAll);
    lay->addWidget(m_pages);
    m_extra = new QVBoxLayout;
    lay->addLayout(m_extra);
    lay->addWidget(okCancel(this));
}
QList<int> PageRangeDialog::pages() const {
    bool ok;
    QList<int> p = m_pages->pages(&ok);
    return ok ? p : QList<int>();
}
void PageRangeDialog::addCheckBox(QCheckBox* box) {
    box->setParent(this);
    m_extra->addWidget(box);
}

// ============================================================ TextBoxDialog
TextBoxDialog::TextBoxDialog(QWidget* parent) : QDialog(parent) {
    setWindowTitle(tr("Add text"));
    auto* lay = new QVBoxLayout(this);
    m_text = new QPlainTextEdit(this);
    m_text->setPlaceholderText(tr("Type text in any language..."));
    lay->addWidget(m_text, 1);
    auto* f = new QFormLayout;
    m_font = new QFontComboBox(this);
    onlyEmbeddable(m_font);
    m_font->setCurrentFont(QFont("Arial"));
    f->addRow(tr("Font:"), m_font);
    auto* row = new QHBoxLayout;
    m_size = new QDoubleSpinBox(this);
    m_size->setRange(4, 200);
    m_size->setValue(12);
    m_bold = new QCheckBox(tr("Bold"), this);
    m_italic = new QCheckBox(tr("Italic"), this);
    row->addWidget(m_size);
    row->addWidget(m_bold);
    row->addWidget(m_italic);
    row->addStretch();
    f->addRow(tr("Size:"), row);
    m_color = new ColorButton(Qt::black, this);
    f->addRow(tr("Color:"), m_color);
    m_align = new QComboBox(this);
    m_align->addItem(tr("Automatic (by language)"), int(Qt::AlignLeading));
    m_align->addItem(tr("Left"), int(Qt::AlignLeft | Qt::AlignAbsolute));
    m_align->addItem(tr("Center"), int(Qt::AlignHCenter));
    m_align->addItem(tr("Right"), int(Qt::AlignRight | Qt::AlignAbsolute));
    f->addRow(tr("Alignment:"), m_align);
    auto* row2 = new QHBoxLayout;
    m_fill = new QCheckBox(tr("Background"), this);
    m_bg = new ColorButton(Qt::white, this);
    m_border = new QCheckBox(tr("Border"), this);
    row2->addWidget(m_fill);
    row2->addWidget(m_bg);
    row2->addWidget(m_border);
    row2->addStretch();
    f->addRow(row2);
    lay->addLayout(f);
    lay->addWidget(okCancel(this, tr("Add")));
    auto* hint = new QLabel(tr("After adding, drag the box to move it, drag a corner to change its size, or double-click it to change the text."), this);
    hint->setWordWrap(true);
    lay->insertWidget(lay->count() - 1, hint);
    m_text->setFocus();
    resize(460, 400);
}
QString TextBoxDialog::text() const { return m_text->toPlainText(); }
void TextBoxDialog::setContent(const QString& text, const tools::TextStyle& s) {
    setWindowTitle(tr("Edit text"));
    m_text->setPlainText(text);
    m_text->selectAll();
    m_font->setCurrentFont(s.font);
    m_size->setValue(s.font.pointSizeF() > 0 ? s.font.pointSizeF() : 12);
    m_bold->setChecked(s.font.bold());
    m_italic->setChecked(s.font.italic());
    m_color->setColor(s.color);
    const int a = int(s.align & ~Qt::AlignVertical_Mask);
    for (int i = 0; i < m_align->count(); ++i)
        if (m_align->itemData(i).toInt() == a) m_align->setCurrentIndex(i);
    m_fill->setChecked(s.background.alpha() > 0);
    if (s.background.alpha() > 0) m_bg->setColor(s.background);
    m_border->setChecked(s.border.alpha() > 0);
    if (auto* box = findChild<QDialogButtonBox*>())
        if (QPushButton* ok = box->button(QDialogButtonBox::Ok)) ok->setText(tr("Save"));
}
tools::TextStyle TextBoxDialog::style() const {
    tools::TextStyle s;
    s.font = m_font->currentFont();
    s.font.setPointSizeF(m_size->value());
    s.font.setBold(m_bold->isChecked());
    s.font.setItalic(m_italic->isChecked());
    s.color = m_color->color();
    s.align = Qt::Alignment(m_align->currentData().toInt()) | Qt::AlignTop;
    s.background = m_fill->isChecked() ? m_bg->color() : QColor(Qt::transparent);
    s.border = m_border->isChecked() ? s.color : QColor(Qt::transparent);
    return s;
}

// ============================================================ OcrDialog
OcrDialog::OcrDialog(int pageCount, int current, QWidget* parent) : QDialog(parent) {
    setWindowTitle(tr("Recognize text (OCR)"));
    auto* lay = new QVBoxLayout(this);
    auto* f = new QFormLayout;
    m_lang = new QComboBox(this);
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const auto langs = ocrLanguages();
    QApplication::restoreOverrideCursor();
    for (const auto& l : langs) m_lang->addItem(l.displayName, l.tag);
    int he = m_lang->findData(defaultOcrLanguage());
    if (he < 0 || defaultOcrLanguage().isEmpty()) he = m_lang->findData("he", Qt::MatchStartsWith);
    if (he >= 0) m_lang->setCurrentIndex(he);
    f->addRow(tr("Language:"), m_lang);
    m_dpi = new QSpinBox(this);
    m_dpi->setRange(150, 600);
    m_dpi->setValue(300);
    m_dpi->setSuffix(" dpi");
    f->addRow(tr("Scan resolution:"), m_dpi);
    lay->addLayout(f);
    if (langs.isEmpty()) {
        auto* w = new QLabel(tr("No OCR languages are installed in Windows. Open Settings > Time & language > Language, add a language "
                                "(for example Hebrew) and make sure \"Optical character recognition\" is included."), this);
        w->setWordWrap(true);
        lay->addWidget(w);
    } else if (he < 0) {
        auto* w = new QLabel(tr("Tip: to recognize Hebrew, add the Hebrew language pack in Windows settings."), this);
        w->setWordWrap(true);
        lay->addWidget(w);
    }
    auto* pg = new QGroupBox(tr("Pages"), this);
    auto* pgl = new QVBoxLayout(pg);
    m_pages = new PageSelector(pageCount, current, pg, true);
    pgl->addWidget(m_pages);
    lay->addWidget(pg);
    auto* bb = okCancel(this, tr("Recognize"));
    bb->button(QDialogButtonBox::Ok)->setEnabled(!langs.isEmpty());
    lay->addWidget(bb);
}
QString OcrDialog::language() const { return m_lang->currentData().toString(); }
QList<int> OcrDialog::pages() const { return m_pages->pages(); }
int OcrDialog::dpi() const { return m_dpi->value(); }

// ============================================================ SanitizeDialog
SanitizeDialog::SanitizeDialog(QWidget* parent) : QDialog(parent) {
    setWindowTitle(tr("Sanitize document"));
    auto* lay = new QVBoxLayout(this);
    auto* l = new QLabel(tr("Remove hidden or potentially dangerous content before sharing the document:"), this);
    l->setWordWrap(true);
    lay->addWidget(l);
    m_js = new QCheckBox(tr("JavaScript, automatic actions, launch and submit actions"), this);
    m_files = new QCheckBox(tr("Embedded files (attachments)"), this);
    m_meta = new QCheckBox(tr("Metadata (author, creator software, dates, XMP)"), this);
    m_links = new QCheckBox(tr("Links"), this);
    m_comments = new QCheckBox(tr("Comments and annotations"), this);
    m_js->setChecked(true);
    m_meta->setChecked(true);
    m_files->setChecked(true);
    for (auto* c : {m_js, m_files, m_meta, m_links, m_comments}) lay->addWidget(c);
    lay->addWidget(okCancel(this, tr("Sanitize")));
}
qpdftools::SanitizeOptions SanitizeDialog::options() const {
    qpdftools::SanitizeOptions o;
    o.removeJavaScript = m_js->isChecked();
    o.removeEmbeddedFiles = m_files->isChecked();
    o.removeMetadata = m_meta->isChecked();
    o.removeLinks = m_links->isChecked();
    o.removeComments = m_comments->isChecked();
    return o;
}

// ============================================================ SplitDialog
SplitDialog::SplitDialog(int pageCount, bool hasBookmarks, QWidget* parent) : QDialog(parent) {
    setWindowTitle(tr("Split document"));
    auto* lay = new QVBoxLayout(this);
    auto* grid = new QGridLayout;
    m_every = new QRadioButton(tr("Every"), this);
    m_n = new QSpinBox(this);
    m_n->setRange(1, std::max(1, pageCount));
    m_n->setValue(1);
    m_n->setSuffix(tr(" pages"));
    m_ranges = new QRadioButton(tr("By ranges:"), this);
    m_rangeEdit = new QLineEdit(this);
    m_rangeEdit->setPlaceholderText(tr("e.g. 1-3; 4-10; 11-"));
    m_rangeEdit->setLayoutDirection(Qt::LeftToRight);
    m_bookmarks = new QRadioButton(tr("At top-level bookmarks"), this);
    m_bookmarks->setEnabled(hasBookmarks);
    // for e-mail: most mail services refuse attachments over 20-25 MB
    m_size = new QRadioButton(tr("Files of at most (for e-mail):"), this);
    m_mb = new QDoubleSpinBox(this);
    m_mb->setRange(0.5, 1000);
    m_mb->setDecimals(1);
    m_mb->setValue(20);
    m_mb->setSuffix(tr(" MB"));
    m_n->setAccessibleName(tr("Pages in each file"));
    m_rangeEdit->setAccessibleName(tr("Page ranges"));
    m_mb->setAccessibleName(tr("Largest file size in megabytes"));
    connect(m_mb, &QDoubleSpinBox::valueChanged, this, [this] { m_size->setChecked(true); });
    connect(m_n, &QSpinBox::valueChanged, this, [this] { m_every->setChecked(true); });
    m_every->setChecked(true);
    grid->addWidget(m_every, 0, 0);
    grid->addWidget(m_n, 0, 1);
    grid->addWidget(m_ranges, 1, 0);
    grid->addWidget(m_rangeEdit, 1, 1);
    grid->addWidget(m_bookmarks, 2, 0, 1, 2);
    grid->addWidget(m_size, 3, 0);
    grid->addWidget(m_mb, 3, 1);
    lay->addLayout(grid);
    connect(m_rangeEdit, &QLineEdit::textEdited, this, [this] { m_ranges->setChecked(true); });
    lay->addWidget(okCancel(this, tr("Split")));
}
int SplitDialog::mode() const { return m_every->isChecked() ? 0 : m_ranges->isChecked() ? 1 : m_size->isChecked() ? 3 : 2; }
qint64 SplitDialog::maxBytes() const { return qint64(m_mb->value() * 1024 * 1024); }
int SplitDialog::every() const { return m_n->value(); }
QList<QList<int>> SplitDialog::ranges(int pageCount, bool* ok) const {
    QList<QList<int>> out;
    *ok = true;
    for (const QString& part : m_rangeEdit->text().split(';', Qt::SkipEmptyParts)) {
        bool good;
        QList<int> r = tools::parsePageRange(part, pageCount, &good);
        if (!good) *ok = false;
        else out << r;
    }
    if (out.isEmpty()) *ok = false;
    return out;
}

// ============================================================ MergeDialog
MergeDialog::MergeDialog(const QStringList& initial, QWidget* parent) : QDialog(parent) {
    setWindowTitle(tr("Combine files"));
    auto* lay = new QVBoxLayout(this);
    lay->addWidget(new QLabel(tr("Drag to reorder. The files will be combined into a new document."), this));
    auto* row = new QHBoxLayout;
    m_list = new QListWidget(this);
    m_list->setDragDropMode(QAbstractItemView::InternalMove);
    m_list->setSelectionMode(QAbstractItemView::ExtendedSelection);
    row->addWidget(m_list, 1);
    auto* col = new QVBoxLayout;
    auto* add = new QPushButton(Icons::get("plus"), tr("Add files..."), this);
    auto* rem = new QPushButton(Icons::get("minus"), tr("Remove"), this);
    auto* up = new QPushButton(Icons::get("chevron-up"), tr("Up"), this);
    auto* down = new QPushButton(Icons::get("chevron-down"), tr("Down"), this);
    for (auto* b : {add, rem, up, down}) col->addWidget(b);
    col->addStretch();
    row->addLayout(col);
    lay->addLayout(row);
    for (const QString& f : initial) {
        auto* it = new QListWidgetItem(Icons::get("file"), QFileInfo(f).fileName(), m_list);
        it->setData(Qt::UserRole, f);
        it->setToolTip(f);
    }
    connect(add, &QPushButton::clicked, this, &MergeDialog::addFiles);
    connect(rem, &QPushButton::clicked, this, [this] { qDeleteAll(m_list->selectedItems()); });
    connect(up, &QPushButton::clicked, this, [this] {
        int r = m_list->currentRow();
        if (r > 0) {
            auto* it = m_list->takeItem(r);
            m_list->insertItem(r - 1, it);
            m_list->setCurrentRow(r - 1);
        }
    });
    connect(down, &QPushButton::clicked, this, [this] {
        int r = m_list->currentRow();
        if (r >= 0 && r + 1 < m_list->count()) {
            auto* it = m_list->takeItem(r);
            m_list->insertItem(r + 1, it);
            m_list->setCurrentRow(r + 1);
        }
    });
    lay->addWidget(okCancel(this, tr("Combine")));
    resize(520, 380);
    if (initial.isEmpty()) QMetaObject::invokeMethod(this, &MergeDialog::addFiles, Qt::QueuedConnection);
}
void MergeDialog::addFiles() {
    QStringList files = QFileDialog::getOpenFileNames(this, tr("Add files"), Settings::instance().lastDirectory(),
                                                      tr("PDF and images (*.pdf *.png *.jpg *.jpeg *.bmp *.tif *.tiff)"));
    for (const QString& f : files) {
        auto* it = new QListWidgetItem(Icons::get("file"), QFileInfo(f).fileName(), m_list);
        it->setData(Qt::UserRole, f);
        it->setToolTip(f);
    }
}
QStringList MergeDialog::files() const {
    QStringList out;
    for (int i = 0; i < m_list->count(); ++i) out << m_list->item(i)->data(Qt::UserRole).toString();
    return out;
}

// ============================================================ NUpDialog
NUpDialog::NUpDialog(QWidget* parent) : QDialog(parent) {
    setWindowTitle(tr("Pages per sheet"));
    auto* f = new QFormLayout(this);
    m_layout = new QComboBox(this);
    m_layout->addItem(tr("2 pages (side by side)"), QSize(2, 1));
    m_layout->addItem(tr("4 pages (2 × 2)"), QSize(2, 2));
    m_layout->addItem(tr("6 pages (2 × 3)"), QSize(2, 3));
    m_layout->addItem(tr("9 pages (3 × 3)"), QSize(3, 3));
    m_layout->addItem(tr("16 pages (4 × 4)"), QSize(4, 4));
    f->addRow(tr("Layout:"), m_layout);
    m_size = new QComboBox(this);
    m_size->addItems({"A4", "A3", "Letter", "Legal"});
    f->addRow(tr("Sheet size:"), m_size);
    f->addRow(okCancel(this));
}
int NUpDialog::cols() const { return m_layout->currentData().toSize().width(); }
int NUpDialog::rows() const { return m_layout->currentData().toSize().height(); }
QSizeF NUpDialog::sheet() const {
    QSizeF s = paperSize(m_size->currentText());
    if (cols() > rows()) s.transpose();  // landscape for 2-up
    return s;
}

// ============================================================ InsertBlankDialog
InsertBlankDialog::InsertBlankDialog(QSizeF current, QWidget* parent) : QDialog(parent), m_current(current) {
    setWindowTitle(tr("Insert blank page"));
    auto* f = new QFormLayout(this);
    m_size = new QComboBox(this);
    m_size->addItem(tr("Same as current page"), "current");
    for (const char* s : {"A4", "A3", "A5", "Letter", "Legal"}) m_size->addItem(s, s);
    m_size->addItem(tr("A4 landscape"), "A4L");
    f->addRow(tr("Page size:"), m_size);
    m_count = new QSpinBox(this);
    m_count->setRange(1, 500);
    f->addRow(tr("Number of pages:"), m_count);
    f->addRow(okCancel(this, tr("Insert")));
}
QSizeF InsertBlankDialog::pageSize() const {
    QString id = m_size->currentData().toString();
    if (id == "current") return m_current;
    if (id == "A4L") return paperSize("A4").transposed();
    return paperSize(id);
}
int InsertBlankDialog::count() const { return m_count->value(); }

// ============================================================ about
void showAbout(QWidget* parent) {
    QDialog dlg(parent);
    dlg.setWindowTitle(QDialog::tr("About Yeria"));
    auto* lay = new QVBoxLayout(&dlg);
    auto* tabs = new QTabWidget(&dlg);
    // ---- about, with the dedication
    auto* about = new QWidget(tabs);
    auto* al = new QVBoxLayout(about);
    auto* head = new QHBoxLayout;
    auto* icon = new QLabel(about);
    icon->setPixmap(Icons::appIcon().pixmap(72, 72));
    auto* title = new QLabel(QDialog::tr("<h2>Yeria %1</h2><p>A free PDF editor, made for Hebrew from the start.</p>").arg(YERIA_VERSION), about);
    title->setTextFormat(Qt::RichText);
    head->addWidget(icon);
    head->addWidget(title, 1);
    al->addLayout(head);
    auto* dedication = new QLabel(about);
    dedication->setTextFormat(Qt::RichText);
    dedication->setWordWrap(true);
    dedication->setAlignment(Qt::AlignCenter);
    dedication->setText(QDialog::tr("<p style='font-size:15pt'><b>Dedicated to the people of Israel</b></p>"
                                    "<p style='font-size:12pt'>and to the one who dreamed of it and pushed for it to be simple, "
                                    "readable and kind to everyone who works with documents.</p>"));
    dedication->setFrameShape(QFrame::StyledPanel);
    dedication->setMargin(16);
    al->addWidget(dedication);
    al->addStretch();
    tabs->addTab(about, QDialog::tr("About"));
    // ---- licences
    auto* page = new QWidget(tabs);
    auto* pl = new QVBoxLayout(page);
    auto* lic = new QLabel(page);
    lic->setTextFormat(Qt::RichText);
    lic->setWordWrap(true);
    lic->setOpenExternalLinks(true);
    lic->setTextInteractionFlags(Qt::TextBrowserInteraction);
    lic->setAlignment(Qt::AlignTop | Qt::AlignLeading);
    lic->setText(QDialog::tr("<p>Copyright © 2026 The Yeria authors.<br>Free software: GNU GPL v3 or later. It comes with absolutely no warranty.</p>"
                             "<p>The source code of Yeria: <a href='%1'>%1</a></p>"
                             "<p>Built with Qt %2 (LGPL 3), PDFium (BSD, Apache 2.0), qpdf %3 (Apache 2.0), Tesseract and its language files (Apache 2.0), "
                             "Leptonica (BSD) and Tabler Icons (MIT). It is based in part on the work of the Independent JPEG Group and of the FreeType Project.</p>"
                             "<p>The Qt libraries are separate files that you may replace. Their source code: <a href='%4'>download.qt.io</a></p>")
                     .arg(QStringLiteral("https://github.com/Elazar613/Yeria"), QString::fromLatin1(qVersion()), qpdftools::version(),
                          QStringLiteral("https://download.qt.io/archive/qt/%1/%2/submodules/").arg(QString::fromLatin1(qVersion()).section('.', 0, 1), QString::fromLatin1(qVersion()))));
    pl->addWidget(lic, 1);
    auto* texts = new QPushButton(Icons::get("file-text"), QDialog::tr("All the components and their licenses"), page);
    const QString notices = QCoreApplication::applicationDirPath() + QStringLiteral("/licenses/THIRD-PARTY-NOTICES.txt");
    texts->setVisible(QFileInfo::exists(notices));
    QObject::connect(texts, &QPushButton::clicked, &dlg, [notices] { QDesktopServices::openUrl(QUrl::fromLocalFile(notices)); });
    pl->addWidget(texts, 0, Qt::AlignLeading);
    tabs->addTab(page, QDialog::tr("Licences"));
    lay->addWidget(tabs);
    auto* box = new QDialogButtonBox(QDialogButtonBox::Close, &dlg);
    QObject::connect(box, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    lay->addWidget(box);
    dlg.resize(520, 380);
    dlg.exec();
}

// ===================================================================== FieldDialog
FieldDialog::FieldDialog(qpdftools::FieldKind kind, const QStringList& existing, QWidget* parent)
    : QDialog(parent), m_existing(existing) {
    using qpdftools::FieldKind;
    setWindowTitle(tr("Form field"));
    auto* lay = new QVBoxLayout(this);
    m_form = new QFormLayout;
    m_kind = new QComboBox(this);
    m_kind->addItem(Icons::get("typography"), tr("Text field"), int(FieldKind::Text));
    m_kind->addItem(Icons::get("square-check"), tr("Check box"), int(FieldKind::CheckBox));
    m_kind->addItem(Icons::get("circle"), tr("Radio button"), int(FieldKind::Radio));
    m_kind->addItem(Icons::get("chevron-down"), tr("Drop-down list"), int(FieldKind::ComboBox));
    m_kind->addItem(Icons::get("list-numbers"), tr("List box"), int(FieldKind::ListBox));
    m_kind->setCurrentIndex(m_kind->findData(int(kind)));
    m_form->addRow(tr("Type:"), m_kind);
    m_name = new QLineEdit(this);
    m_form->addRow(tr("Name:"), m_name);
    m_tooltip = new QLineEdit(this);
    m_tooltip->setPlaceholderText(tr("Shown when the mouse is over the field"));
    m_form->addRow(tr("Tooltip:"), m_tooltip);
    m_value = new QLineEdit(this);
    m_form->addRow(tr("Default value:"), m_value);
    m_options = new QPlainTextEdit(this);
    m_options->setPlaceholderText(tr("One item per line"));
    m_options->setFixedHeight(fontMetrics().lineSpacing() * 5 + 12);
    m_form->addRow(tr("Items:"), m_options);
    m_export = new QLineEdit(this);
    m_export->setPlaceholderText(tr("For example: Yes"));
    m_form->addRow(tr("Value when selected:"), m_export);
    m_checked = new QCheckBox(tr("Selected by default"), this);
    m_form->addRow(QString(), m_checked);
    m_multiline = new QCheckBox(tr("Multiple lines"), this);
    m_form->addRow(QString(), m_multiline);
    m_editable = new QCheckBox(tr("Allow typing a value that is not in the list"), this);
    m_form->addRow(QString(), m_editable);
    m_maxLen = new QSpinBox(this);
    m_maxLen->setRange(0, 10000);
    m_maxLen->setSpecialValueText(tr("No limit"));
    m_form->addRow(tr("Maximum length:"), m_maxLen);
    m_fontSize = new QSpinBox(this);
    m_fontSize->setRange(0, 72);
    m_fontSize->setSpecialValueText(tr("Automatic"));
    m_form->addRow(tr("Font size:"), m_fontSize);
    m_align = new QComboBox(this);
    m_align->addItem(tr("Right"), 2);
    m_align->addItem(tr("Centre"), 1);
    m_align->addItem(tr("Left"), 0);
    m_align->setCurrentIndex(QApplication::layoutDirection() == Qt::RightToLeft ? 0 : 2);
    m_form->addRow(tr("Alignment:"), m_align);
    m_required = new QCheckBox(tr("Required"), this);
    m_readOnly = new QCheckBox(tr("Read only"), this);
    auto* flags = new QHBoxLayout;
    flags->addWidget(m_required);
    flags->addWidget(m_readOnly);
    flags->addStretch();
    m_form->addRow(QString(), flags);
    lay->addLayout(m_form);
    auto* hint = new QLabel(tr("Radio buttons with the same name form a group: only one of them can be selected."), this);
    hint->setObjectName("radioHint");
    hint->setWordWrap(true);
    lay->addWidget(hint);
    lay->addWidget(okCancel(this, tr("Add field")));
    setMinimumWidth(fontMetrics().averageCharWidth() * 55);

    // existing radio groups can be joined by name
    for (const QString& n : existing)
        if (n.startsWith(QLatin1String("radio:"))) m_radioGroups << n.mid(6);
    m_existing.removeIf([](const QString& n) { return n.startsWith(QLatin1String("radio:")); });

    connect(m_name, &QLineEdit::textEdited, this, [this] { m_nameEdited = true; });
    connect(m_kind, &QComboBox::currentIndexChanged, this, [this] {
        if (!m_nameEdited) m_name->setText(suggestName());
        updateRows();
    });
    m_name->setText(suggestName());
    updateRows();
    m_name->selectAll();
    m_name->setFocus();
}

QString FieldDialog::suggestName() const {
    using qpdftools::FieldKind;
    const auto k = FieldKind(m_kind->currentData().toInt());
    if (k == FieldKind::Radio && !m_radioGroups.isEmpty()) return m_radioGroups.last();  // usually: add to the same group
    const QString base = k == FieldKind::Text       ? QStringLiteral("Text")
                         : k == FieldKind::CheckBox ? QStringLiteral("CheckBox")
                         : k == FieldKind::Radio    ? QStringLiteral("Group")
                         : k == FieldKind::ComboBox ? QStringLiteral("Dropdown")
                                                    : QStringLiteral("List");
    for (int i = 1;; ++i) {
        QString n = base + QString::number(i);
        if (!m_existing.contains(n) && !m_radioGroups.contains(n)) return n;
    }
}

void FieldDialog::updateRows() {
    using qpdftools::FieldKind;
    const auto k = FieldKind(m_kind->currentData().toInt());
    const bool text = k == FieldKind::Text, choice = k == FieldKind::ComboBox || k == FieldKind::ListBox,
               button = k == FieldKind::CheckBox || k == FieldKind::Radio;
    m_form->setRowVisible(m_value, text || choice);
    m_form->setRowVisible(m_options, choice);
    m_form->setRowVisible(m_export, button);
    m_form->setRowVisible(m_checked, button);
    m_form->setRowVisible(m_multiline, text);
    m_form->setRowVisible(m_editable, k == FieldKind::ComboBox);
    m_form->setRowVisible(m_maxLen, text);
    m_form->setRowVisible(m_fontSize, text || choice);
    m_form->setRowVisible(m_align, text || choice);
    if (auto* h = findChild<QLabel*>("radioHint")) h->setVisible(k == FieldKind::Radio);
    adjustSize();
}

void FieldDialog::accept() {
    using qpdftools::FieldKind;
    const QString n = m_name->text().trimmed();
    const auto k = FieldKind(m_kind->currentData().toInt());
    if (n.isEmpty() || n.contains('.')) {
        QMessageBox::warning(this, windowTitle(), tr("Please enter a field name (without dots)."));
        return;
    }
    if (m_existing.contains(n) || (k != FieldKind::Radio && m_radioGroups.contains(n))) {
        QMessageBox::warning(this, windowTitle(), tr("A field named \"%1\" already exists. Please choose another name.").arg(n));
        return;
    }
    if ((k == FieldKind::ComboBox || k == FieldKind::ListBox) && spec().options.isEmpty()) {
        QMessageBox::warning(this, windowTitle(), tr("Please enter at least one item."));
        return;
    }
    QDialog::accept();
}

qpdftools::FieldSpec FieldDialog::spec() const {
    qpdftools::FieldSpec s;
    s.kind = qpdftools::FieldKind(m_kind->currentData().toInt());
    s.name = m_name->text().trimmed();
    s.tooltip = m_tooltip->text().trimmed();
    const bool button = s.kind == qpdftools::FieldKind::CheckBox || s.kind == qpdftools::FieldKind::Radio;
    s.value = button ? (m_checked->isChecked() ? QStringLiteral("1") : QString()) : m_value->text();
    s.exportValue = m_export->text().trimmed();
    for (const QString& l : m_options->toPlainText().split('\n')) {
        QString t = l.trimmed();
        if (!t.isEmpty()) s.options << t;
    }
    s.multiline = m_multiline->isChecked();
    s.editable = m_editable->isChecked();
    s.required = m_required->isChecked();
    s.readOnly = m_readOnly->isChecked();
    s.maxLength = m_maxLen->value();
    s.fontSize = m_fontSize->value();
    s.alignment = m_align->currentData().toInt();
    return s;
}

}  // namespace yeria
