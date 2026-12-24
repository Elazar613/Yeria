#include "ui/SignDialog.h"

#include "app/Icons.h"
#include "app/Settings.h"

#include <QApplication>
#include <QBuffer>
#include <QCheckBox>
#include <QRegularExpression>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QImageReader>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QSpinBox>
#include <QTabletEvent>
#include <QVBoxLayout>

namespace yeria {

// ============================================================ SignaturePad
namespace {
class PadWidget : public QWidget {
public:
    explicit PadWidget(QWidget* parent) : QWidget(parent) {
        setMinimumSize(420, 160);
        setAttribute(Qt::WA_StaticContents);
        setCursor(Qt::CrossCursor);
    }
    QVector<QVector<QPointF>> strokes;
    QColor ink = QColor(10, 30, 120);
    void clear() {
        strokes.clear();
        update();
    }
    QImage render() const {
        if (strokes.isEmpty()) return {};
        QRectF b;
        for (const auto& s : strokes)
            for (QPointF p : s) b = b.isNull() ? QRectF(p, QSizeF(1, 1)) : b.united(QRectF(p, QSizeF(1, 1)));
        b.adjust(-6, -6, 6, 6);
        const double k = 3.0;
        QImage img((b.size() * k).toSize(), QImage::Format_ARGB32);
        img.fill(Qt::transparent);
        QPainter p(&img);
        p.setRenderHint(QPainter::Antialiasing);
        p.scale(k, k);
        p.translate(-b.topLeft());
        paintStrokes(p);
        return img;
    }

protected:
    void paintStrokes(QPainter& p) const {
        p.setPen(QPen(ink, 2.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        for (const auto& s : strokes) {
            if (s.size() == 1) {
                p.drawPoint(s.first());
                continue;
            }
            QPainterPath path(s.first());
            for (int i = 1; i < s.size(); ++i) path.lineTo(s[i]);
            p.drawPath(path);
        }
    }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.fillRect(rect(), Qt::white);
        p.setPen(QPen(QColor(180, 180, 180), 1, Qt::DashLine));
        p.drawLine(20, height() - 40, width() - 20, height() - 40);
        p.setRenderHint(QPainter::Antialiasing);
        paintStrokes(p);
    }
    void mousePressEvent(QMouseEvent* e) override {
        strokes.push_back({e->position()});
        update();
    }
    void mouseMoveEvent(QMouseEvent* e) override {
        if (!(e->buttons() & Qt::LeftButton) || strokes.isEmpty()) return;
        strokes.last() << e->position();
        update();
    }
};
}  // namespace


SignaturePad::SignaturePad(QWidget* parent) : QDialog(parent) {
    setWindowTitle(tr("Draw your signature"));
    auto* lay = new QVBoxLayout(this);
    lay->addWidget(new QLabel(tr("Sign with the mouse, a pen or your finger:"), this));
    auto* pad = new PadWidget(this);
    pad->setObjectName("pad");
    lay->addWidget(pad, 1);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel | QDialogButtonBox::Reset, this);
    bb->button(QDialogButtonBox::Reset)->setText(tr("Clear"));
    bb->button(QDialogButtonBox::Ok)->setText(tr("OK"));
    bb->button(QDialogButtonBox::Cancel)->setText(tr("Cancel"));
    connect(bb->button(QDialogButtonBox::Reset), &QPushButton::clicked, pad, [pad] { pad->clear(); });
    connect(bb, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
    lay->addWidget(bb);
    resize(520, 280);
}

QImage SignaturePad::image() const {
    auto* pad = static_cast<PadWidget*>(findChild<QWidget*>("pad"));
    return pad ? pad->render() : QImage();
}

// ============================================================ MySignatureDialog
QImage MySignatureDialog::saved() {
    QImage img;
    img.loadFromData(Settings::instance().raw().value("sign/myImage").toByteArray(), "PNG");
    return img;
}

void MySignatureDialog::save(const QImage& img) {
    QByteArray png;
    QBuffer b(&png);
    b.open(QIODevice::WriteOnly);
    img.save(&b, "PNG");
    Settings::instance().raw().setValue("sign/myImage", png);
}

void MySignatureDialog::forget() { Settings::instance().raw().remove("sign/myImage"); }

QImage MySignatureDialog::cleanScan(const QImage& src) {
    QImage img = src.convertToFormat(QImage::Format_ARGB32);
    // paper (light) -> transparent, ink -> kept with a soft edge
    QRect ink;
    for (int y = 0; y < img.height(); ++y) {
        auto* row = reinterpret_cast<QRgb*>(img.scanLine(y));
        for (int x = 0; x < img.width(); ++x) {
            const QRgb c = row[x];
            const int l = qGray(c);
            const int a = l >= 215 ? 0 : l <= 150 ? 255 : (215 - l) * 255 / 65;
            row[x] = qRgba(qRed(c), qGreen(c), qBlue(c), qAlpha(c) * a / 255);
            if (qAlpha(row[x]) > 60) ink = ink.isNull() ? QRect(x, y, 1, 1) : ink.united(QRect(x, y, 1, 1));
        }
    }
    if (ink.isNull()) return {};
    return img.copy(ink.adjusted(-4, -4, 4, 4).intersected(img.rect()));
}

MySignatureDialog::MySignatureDialog(QWidget* parent) : QDialog(parent) {
    setWindowTitle(tr("My signature"));
    auto* lay = new QVBoxLayout(this);
    auto* info = new QLabel(tr("Your handwritten signature, to place on documents. After choosing it, click on the signature line in the document."), this);
    info->setWordWrap(true);
    lay->addWidget(info);
    m_preview = new QLabel(this);
    m_preview->setMinimumSize(420, 150);
    m_preview->setAlignment(Qt::AlignCenter);
    m_preview->setStyleSheet("background: white; color: #555; border: 1px solid #999");
    m_preview->setAccessibleName(tr("Signature preview"));
    lay->addWidget(m_preview, 1);
    auto* row = new QHBoxLayout;
    auto* draw = new QPushButton(Icons::get("signature"), tr("Draw a new signature..."), this);
    auto* load = new QPushButton(Icons::get("photo"), tr("From a scanned picture..."), this);
    row->addWidget(draw);
    row->addWidget(load);
    row->addStretch();
    lay->addLayout(row);
    m_keep = new QCheckBox(tr("Keep my signature on this computer for next time"), this);
    m_keep->setChecked(true);
    lay->addWidget(m_keep);
    auto* bb = new QDialogButtonBox(this);
    m_place = bb->addButton(tr("Place the signature"), QDialogButtonBox::AcceptRole);
    bb->addButton(tr("Cancel"), QDialogButtonBox::RejectRole);
    m_place->setDefault(true);
    lay->addWidget(bb);
    connect(bb, &QDialogButtonBox::accepted, this, [this] {
        if (m_image.isNull()) return;
        if (m_keep->isChecked()) save(m_image);
        else forget();
        accept();
    });
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(draw, &QPushButton::clicked, this, [this] {
        SignaturePad pad(this);
        if (pad.exec() == QDialog::Accepted && !pad.image().isNull()) setImage(pad.image());
    });
    connect(load, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("Signature picture"), Settings::instance().lastDirectory(),
                                                          tr("Images (*.png *.jpg *.jpeg *.bmp *.gif *.webp *.tif *.tiff)"));
        if (path.isEmpty()) return;
        QImageReader r(path);
        r.setAutoTransform(true);
        const QImage img = cleanScan(r.read());
        if (img.isNull()) {
            QMessageBox::warning(this, tr("My signature"), tr("No signature was found in this picture."));
            return;
        }
        setImage(img);
    });
    setImage(saved());
    if (m_image.isNull()) QMetaObject::invokeMethod(draw, &QPushButton::click, Qt::QueuedConnection);  // first time: draw right away
    resize(540, 320);
}

void MySignatureDialog::setImage(const QImage& img) {
    m_image = img;
    m_place->setEnabled(!img.isNull());
    if (img.isNull()) {
        m_preview->setPixmap({});
        m_preview->setText(tr("No signature yet"));
        return;
    }
    // shown on white, as it will look on the paper
    QImage shown(img.size(), QImage::Format_ARGB32);
    shown.fill(Qt::white);
    QPainter p(&shown);
    p.drawImage(0, 0, img);
    p.end();
    m_preview->setPixmap(QPixmap::fromImage(shown).scaled(QSize(400, 130), Qt::KeepAspectRatio, Qt::SmoothTransformation));
}

// ============================================================ CreateIdDialog
CreateIdDialog::CreateIdDialog(QWidget* parent) : QDialog(parent) {
    setWindowTitle(tr("Create a personal digital ID"));
    auto* lay = new QVBoxLayout(this);
    auto* info = new QLabel(tr("A personal (self-signed) digital ID proves that a document was not changed after you signed it. "
                               "Recipients will see your name, but Windows cannot confirm your identity like an ID issued by a "
                               "certification authority (for example the Israeli ID smart card or a Comsign/PersonalID certificate)."),
                            this);
    info->setWordWrap(true);
    lay->addWidget(info);
    auto* f = new QFormLayout;
    m_name = new QLineEdit(Settings::instance().author(), this);
    m_email = new QLineEdit(this);
    m_org = new QLineEdit(this);
    m_pin = new QLineEdit(this);
    m_pin2 = new QLineEdit(this);
    m_pin->setEchoMode(QLineEdit::Password);
    m_pin2->setEchoMode(QLineEdit::Password);
    m_years = new QSpinBox(this);
    m_years->setRange(1, 30);
    m_years->setValue(5);
    m_years->setSuffix(tr(" years"));
    f->addRow(tr("Full name:"), m_name);
    f->addRow(tr("E-mail:"), m_email);
    f->addRow(tr("Organization:"), m_org);
    f->addRow(tr("PIN (min. 4 characters):"), m_pin);
    f->addRow(tr("Confirm PIN:"), m_pin2);
    f->addRow(tr("Valid for:"), m_years);
    lay->addLayout(f);
    auto* note = new QLabel(tr("The private key is stored only in a file encrypted with your PIN (AES-256). "
                               "It cannot be used without the PIN, so choose one that is hard to guess. A forgotten PIN cannot be recovered. "
                               "This is not a certified electronic signature as the law defines it."), this);
    note->setWordWrap(true);
    lay->addWidget(note);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    bb->button(QDialogButtonBox::Ok)->setText(tr("Create"));
    bb->button(QDialogButtonBox::Cancel)->setText(tr("Cancel"));
    connect(bb, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
    lay->addWidget(bb);
}

void CreateIdDialog::accept() {
    if (m_name->text().trimmed().isEmpty()) {
        QMessageBox::warning(this, windowTitle(), tr("Enter your name."));
        return;
    }
    if (m_pin->text().size() < 4) {
        QMessageBox::warning(this, windowTitle(), tr("The PIN must have at least 4 characters."));
        return;
    }
    if (m_pin->text() != m_pin2->text()) {
        QMessageBox::warning(this, windowTitle(), tr("The PINs do not match."));
        return;
    }
    QString base = m_name->text().trimmed();
    base.replace(QRegularExpression(QStringLiteral("[\\\\/:*?\"<>|]")), "_");
    QString path = QDir(Certificate::userCertificateFolder()).filePath(base + ".pfx");
    for (int i = 2; QFileInfo::exists(path); ++i) path = QDir(Certificate::userCertificateFolder()).filePath(QStringLiteral("%1 (%2).pfx").arg(base).arg(i));
    QString err;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    bool ok = Certificate::createSelfSigned(m_name->text(), m_email->text(), m_org->text(), m_pin->text(), m_years->value(), path, &err);
    QApplication::restoreOverrideCursor();
    if (!ok) {
        QMessageBox::critical(this, windowTitle(), tr("Could not create the digital ID:\n%1").arg(err));
        return;
    }
    m_path = path;
    QDialog::accept();
}

// ============================================================ SignDialog
enum CertKind { KindStore = 1, KindPfx = 2, KindOpenFile = 3, KindCreate = 4, KindWindowsPicker = 5 };

SignDialog::SignDialog(QWidget* parent, bool hasVisibleRect) : QDialog(parent), m_visible(hasVisibleRect) {
    setWindowTitle(tr("Sign document"));
    auto* lay = new QVBoxLayout(this);

    auto* certBox = new QGroupBox(tr("Digital ID"), this);
    auto* cl = new QVBoxLayout(certBox);
    m_certs = new QComboBox(certBox);
    cl->addWidget(m_certs);
    m_certInfo = new QLabel(certBox);
    m_certInfo->setWordWrap(true);
    m_certInfo->setStyleSheet("color: palette(mid)");
    cl->addWidget(m_certInfo);
    lay->addWidget(certBox);

    auto* apBox = new QGroupBox(tr("Signature details"), this);
    auto* f = new QFormLayout(apBox);
    m_name = new QLineEdit(apBox);
    m_name->setPlaceholderText(tr("Name from the digital ID"));
    f->addRow(tr("Name shown:"), m_name);
    m_reason = new QComboBox(apBox);
    m_reason->setEditable(true);
    m_reason->addItems({QString(), tr("I approve this document"), tr("I am the author of this document"),
                        tr("I have reviewed this document"), tr("I agree to the terms of this document")});
    f->addRow(tr("Reason:"), m_reason);
    m_location = new QLineEdit(apBox);
    f->addRow(tr("Location:"), m_location);
    m_contact = new QLineEdit(apBox);
    f->addRow(tr("Contact:"), m_contact);
    auto* handRow = new QHBoxLayout;
    auto* draw = new QPushButton(Icons::get("signature"), tr("Draw..."), apBox);
    auto* load = new QPushButton(Icons::get("photo"), tr("Image..."), apBox);
    auto* none = new QPushButton(tr("None"), apBox);
    handRow->addWidget(draw);
    handRow->addWidget(load);
    handRow->addWidget(none);
    handRow->addStretch();
    f->addRow(tr("Handwritten signature:"), handRow);
    m_showText = new QCheckBox(tr("Show name, date and reason in the signature"), apBox);
    m_showText->setChecked(true);
    f->addRow(m_showText);
    m_preview = new QLabel(apBox);
    m_preview->setMinimumHeight(70);
    m_preview->setAlignment(Qt::AlignCenter);
    m_preview->setStyleSheet("background: white; border: 1px solid #bbb");
    f->addRow(m_preview);
    apBox->setVisible(true);
    m_preview->setVisible(m_visible);
    lay->addWidget(apBox);

    auto* advBox = new QGroupBox(tr("Options"), this);
    auto* af = new QFormLayout(advBox);
    m_pades = new QCheckBox(tr("Use PAdES format (European standard, recommended)"), advBox);
    m_pades->setChecked(Settings::instance().raw().value("sign/pades", true).toBool());
    af->addRow(m_pades);
    m_timestamp = new QCheckBox(tr("Add a trusted timestamp (requires internet)"), advBox);
    m_timestamp->setChecked(Settings::instance().raw().value("sign/timestamp", false).toBool());
    af->addRow(m_timestamp);
    m_tsa = new QLineEdit(Settings::instance().raw().value("sign/tsa", "http://timestamp.digicert.com").toString(), advBox);
    m_tsa->setLayoutDirection(Qt::LeftToRight);
    af->addRow(tr("Timestamp server:"), m_tsa);
    m_certify = new QCheckBox(tr("Certify document (author signature)"), advBox);
    af->addRow(m_certify);
    m_certifyLevel = new QComboBox(advBox);
    m_certifyLevel->addItem(tr("No changes allowed"), 1);
    m_certifyLevel->addItem(tr("Allow form filling and signing"), 2);
    m_certifyLevel->addItem(tr("Allow form filling, signing and comments"), 3);
    m_certifyLevel->setCurrentIndex(1);
    m_certifyLevel->setEnabled(false);
    af->addRow(tr("Allowed changes:"), m_certifyLevel);
    m_lock = new QCheckBox(tr("Lock form fields after signing"), advBox);
    af->addRow(m_lock);
    lay->addWidget(advBox);
    connect(m_certify, &QCheckBox::toggled, m_certifyLevel, &QWidget::setEnabled);
    connect(m_timestamp, &QCheckBox::toggled, m_tsa, &QWidget::setEnabled);
    m_tsa->setEnabled(m_timestamp->isChecked());

    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    bb->button(QDialogButtonBox::Ok)->setText(tr("Sign"));
    bb->button(QDialogButtonBox::Cancel)->setText(tr("Cancel"));
    connect(bb, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
    lay->addWidget(bb);

    connect(draw, &QPushButton::clicked, this, [this] {
        SignaturePad pad(this);
        if (pad.exec() == QDialog::Accepted) {
            m_handwritten = pad.image();
            updatePreview();
        }
    });
    connect(load, &QPushButton::clicked, this, [this] {
        QString p = QFileDialog::getOpenFileName(this, tr("Signature image"), QString(), tr("Images (*.png *.jpg *.jpeg *.bmp *.gif *.webp)"));
        if (p.isEmpty()) return;
        QImageReader r(p);
        r.setAutoTransform(true);
        const QImage img = r.read();
        // a scan on white paper: only the ink, so the signature does not cover the line under it
        const QImage clean = MySignatureDialog::cleanScan(img);
        m_handwritten = clean.isNull() ? img : clean;
        updatePreview();
    });
    connect(none, &QPushButton::clicked, this, [this] {
        m_handwritten = QImage();
        updatePreview();
    });
    for (auto* e : {m_name, m_location}) connect(e, &QLineEdit::textChanged, this, &SignDialog::updatePreview);
    connect(m_reason, &QComboBox::currentTextChanged, this, &SignDialog::updatePreview);
    connect(m_showText, &QCheckBox::toggled, this, &SignDialog::updatePreview);
    connect(m_certs, &QComboBox::activated, this, [this](int i) {
        int kind = m_certs->itemData(i, Qt::UserRole + 1).toInt();
        if (kind == KindCreate) {
            CreateIdDialog d(this);
            if (d.exec() == QDialog::Accepted) {
                reloadCertificates();
                int idx = m_certs->findData(d.createdPath());
                if (idx >= 0) m_certs->setCurrentIndex(idx);
            } else {
                m_certs->setCurrentIndex(0);
            }
        } else if (kind == KindOpenFile) {
            QString p = QFileDialog::getOpenFileName(this, tr("Open digital ID file"), QString(), tr("Digital ID (*.pfx *.p12)"));
            if (!p.isEmpty()) {
                m_certs->insertItem(0, Icons::get("file-certificate"), QFileInfo(p).completeBaseName(), p);
                m_certs->setItemData(0, KindPfx, Qt::UserRole + 1);
                m_certs->setCurrentIndex(0);
            } else {
                m_certs->setCurrentIndex(0);
            }
        } else if (kind == KindWindowsPicker) {
            Certificate c = Certificate::pickWithWindowsDialog(reinterpret_cast<void*>(winId()));
            if (!c.isNull()) {
                m_storeCerts << c;
                CertInfo ci = c.info();
                m_certs->insertItem(0, Icons::get("certificate"), ci.subject, int(m_storeCerts.size() - 1));
                m_certs->setItemData(0, KindStore, Qt::UserRole + 1);
            }
            m_certs->setCurrentIndex(0);
        }
        updatePreview();
    });
    reloadCertificates();
    m_location->setText(Settings::instance().raw().value("sign/location").toString());
    if (m_visible) m_handwritten = MySignatureDialog::saved();  // the signature kept under "My signature"
    updatePreview();
}

void SignDialog::reloadCertificates() {
    m_certs->clear();
    m_storeCerts = Certificate::personalCertificates();
    // Yeria personal IDs
    QDir dir(Certificate::userCertificateFolder());
    for (const QFileInfo& fi : dir.entryInfoList({"*.pfx", "*.p12"}, QDir::Files, QDir::Time)) {
        m_certs->addItem(Icons::get("id-badge"), tr("%1 (personal ID)").arg(fi.completeBaseName()), fi.absoluteFilePath());
        m_certs->setItemData(m_certs->count() - 1, KindPfx, Qt::UserRole + 1);
    }
    for (int i = 0; i < m_storeCerts.size(); ++i) {
        CertInfo ci = m_storeCerts[i].info();
        QString label = ci.subject;
        if (!ci.issuer.isEmpty() && ci.issuer != ci.subject) label += QStringLiteral(" — ") + ci.issuer;
        if (ci.hardwareToken) label += QStringLiteral(" ") + tr("[smart card]");
        m_certs->addItem(Icons::get(ci.hardwareToken ? "fingerprint" : "certificate"), label, i);
        m_certs->setItemData(m_certs->count() - 1, KindStore, Qt::UserRole + 1);
    }
    m_certs->insertSeparator(m_certs->count());
    m_certs->addItem(Icons::get("folder-open"), tr("Open a digital ID file (PFX/P12)..."));
    m_certs->setItemData(m_certs->count() - 1, KindOpenFile, Qt::UserRole + 1);
    m_certs->addItem(Icons::get("certificate"), tr("Choose from Windows certificates..."));
    m_certs->setItemData(m_certs->count() - 1, KindWindowsPicker, Qt::UserRole + 1);
    m_certs->addItem(Icons::get("plus"), tr("Create a new personal digital ID..."));
    m_certs->setItemData(m_certs->count() - 1, KindCreate, Qt::UserRole + 1);
    if (m_certs->itemData(0, Qt::UserRole + 1).toInt() == KindOpenFile)
        m_certInfo->setText(tr("You have no digital ID yet. Create a personal one, open a PFX file, or insert your smart card."));
}

void SignDialog::updatePreview() {
    int kind = m_certs->currentData(Qt::UserRole + 1).toInt();
    QString name = m_name->text();
    if (kind == KindStore) {
        CertInfo ci = m_storeCerts.value(m_certs->currentData().toInt()).info();
        if (name.isEmpty()) name = ci.subject;
        m_certInfo->setText(tr("Issued by: %1 · Valid until: %2%3")
                                .arg(ci.issuer, QLocale().toString(ci.validTo.date(), QLocale::ShortFormat),
                                     ci.hardwareToken ? QStringLiteral(" · ") + tr("Windows will ask for the card PIN") : QString()));
    } else if (kind == KindPfx) {
        if (name.isEmpty()) name = QFileInfo(m_certs->currentData().toString()).completeBaseName();
        m_certInfo->setText(tr("You will be asked for the PIN of this digital ID."));
    }
    if (!m_visible) return;
    QSize sz(360, 90);
    QImage img(sz, QImage::Format_ARGB32);
    img.fill(Qt::white);
    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    QRect textRect = img.rect().adjusted(6, 4, -6, -4);
    if (!m_handwritten.isNull()) {
        QRect hr = m_showText->isChecked() ? QRect(0, 0, sz.width() * 45 / 100, sz.height()) : img.rect();
        QSize s = m_handwritten.size().scaled(hr.size() - QSize(8, 8), Qt::KeepAspectRatio);
        p.drawImage(QRect(hr.center() - QPoint(s.width() / 2, s.height() / 2), s), m_handwritten);
        textRect.setLeft(sz.width() * 47 / 100);
    }
    if (m_showText->isChecked()) {
        QStringList lines{tr("Digitally signed by %1").arg(name), tr("Date: %1").arg(QLocale().toString(QDateTime::currentDateTime(), QLocale::ShortFormat))};
        if (!m_reason->currentText().isEmpty()) lines << tr("Reason: %1").arg(m_reason->currentText());
        if (!m_location->text().isEmpty()) lines << tr("Location: %1").arg(m_location->text());
        QFont f("Arial");
        f.setPixelSize(12);
        p.setFont(f);
        p.setPen(QColor(20, 40, 110));
        QTextOption to(Qt::AlignVCenter | Qt::AlignLeading);
        to.setWrapMode(QTextOption::WordWrap);
        to.setTextDirection(layoutDirection());
        p.drawText(textRect, lines.join('\n'), to);
    }
    p.end();
    m_preview->setPixmap(QPixmap::fromImage(img));
}

SignOptions SignDialog::options() const {
    SignOptions o;
    o.reason = m_reason->currentText();
    o.location = m_location->text();
    o.contactInfo = m_contact->text();
    o.signerName = m_name->text();
    o.handwritten = m_handwritten;
    o.showDetailsText = m_showText->isChecked();
    o.pades = m_pades->isChecked();
    o.timestamp = m_timestamp->isChecked();
    o.tsaUrl = m_tsa->text().trimmed();
    o.certify = m_certify->isChecked();
    o.certifyPermission = m_certifyLevel->currentData().toInt();
    o.lockDocumentFields = m_lock->isChecked();
    return o;
}

void SignDialog::accept() {
    int kind = m_certs->currentData(Qt::UserRole + 1).toInt();
    if (kind == KindStore) {
        m_cert = m_storeCerts.value(m_certs->currentData().toInt());
    } else if (kind == KindPfx) {
        QString path = m_certs->currentData().toString();
        for (int attempt = 0; attempt < 5; ++attempt) {
            bool ok;
            QString pin = QInputDialog::getText(this, tr("Enter PIN"),
                                                attempt == 0 ? tr("PIN for \"%1\":").arg(QFileInfo(path).completeBaseName())
                                                             : tr("Wrong PIN. Try again:"),
                                                QLineEdit::Password, QString(), &ok);
            if (!ok) return;
            QString err;
            m_cert = Certificate::fromPfx(path, pin, &err);
            pin.fill(QChar(0));
            if (!m_cert.isNull()) break;
            if (!err.contains(tr("Wrong PIN / password"))) {
                QMessageBox::warning(this, windowTitle(), err);
                return;
            }
        }
    }
    if (m_cert.isNull()) {
        QMessageBox::warning(this, windowTitle(), tr("Choose a digital ID first."));
        return;
    }
    Settings::instance().raw().setValue("sign/pades", m_pades->isChecked());
    Settings::instance().raw().setValue("sign/timestamp", m_timestamp->isChecked());
    Settings::instance().raw().setValue("sign/tsa", m_tsa->text());
    Settings::instance().raw().setValue("sign/location", m_location->text());
    QDialog::accept();
}

}  // namespace yeria
