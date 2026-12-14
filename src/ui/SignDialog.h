// Yeria - digital signature dialogs.
#pragma once

#include "core/Signer.h"

#include <QDialog>
#include <QImage>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;

namespace yeria {

class SignaturePad : public QDialog {
    Q_OBJECT
public:
    explicit SignaturePad(QWidget* parent = nullptr);
    QImage image() const;
};

// "My signature": a handwritten signature (drawn, or a scanned picture) that is kept on this
// computer and placed on documents with one click - no digital ID needed (Acrobat's Fill & Sign).
class MySignatureDialog : public QDialog {
    Q_OBJECT
public:
    explicit MySignatureDialog(QWidget* parent = nullptr);
    QImage image() const { return m_image; }
    static QImage saved();
    static void save(const QImage& img);
    static void forget();
    // a scanned signature on white paper: the paper becomes transparent, the ink is kept
    static QImage cleanScan(const QImage& img);

private:
    void setImage(const QImage& img);
    QImage m_image;
    QLabel* m_preview;
    QCheckBox* m_keep;
    QPushButton* m_place;
};

class CreateIdDialog : public QDialog {
    Q_OBJECT
public:
    explicit CreateIdDialog(QWidget* parent = nullptr);
    QString createdPath() const { return m_path; }
    void accept() override;
private:
    QLineEdit *m_name, *m_email, *m_org, *m_pin, *m_pin2;
    QSpinBox* m_years;
    QString m_path;
};

class SignDialog : public QDialog {
    Q_OBJECT
public:
    explicit SignDialog(QWidget* parent = nullptr, bool hasVisibleRect = true);
    Certificate certificate() const { return m_cert; }
    SignOptions options() const;
    void accept() override;

private:
    void reloadCertificates();
    void updatePreview();
    QComboBox* m_certs;
    QLabel* m_certInfo;
    QLineEdit *m_name, *m_location, *m_contact, *m_tsa;
    QComboBox *m_reason, *m_certifyLevel;
    QCheckBox *m_showText, *m_timestamp, *m_pades, *m_certify, *m_lock;
    QLabel* m_preview;
    QImage m_handwritten;
    QList<Certificate> m_storeCerts;
    Certificate m_cert;
    bool m_visible;
};

}  // namespace yeria
