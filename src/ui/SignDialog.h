// Yeria - digital signature dialogs.
#pragma once

#include "core/Signer.h"

#include <QDialog>
#include <QImage>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QSpinBox;

namespace yeria {

class SignaturePad : public QDialog {
    Q_OBJECT
public:
    explicit SignaturePad(QWidget* parent = nullptr);
    QImage image() const;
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
