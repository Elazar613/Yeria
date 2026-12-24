// Yeria - digital signatures (PAdES / adbe.pkcs7.detached) using Windows CryptoAPI.
// Supports certificates from the Windows certificate store (including smart
// cards and USB tokens - Windows asks for their PIN), PFX/P12 files protected
// by a password/PIN, and self-signed certificates created by Yeria (stored as a
// PIN protected PFX in the user's profile).
#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QImage>
#include <QList>
#include <QRectF>
#include <QString>
#include <QVector>

#include <memory>

namespace yeria {

struct CertInfo {
    QString subject;      // common name
    QString subjectFull;  // full distinguished name
    QString issuer;
    QString email;
    QString serial;
    QString thumbprint;   // SHA-1 hex
    QDateTime validFrom, validTo;
    QString keyAlgorithm;
    bool hasPrivateKey = false;
    bool selfSigned = false;
    bool hardwareToken = false;
    QString source;  // "store", "file"
};

class Certificate {
public:
    Certificate() = default;
    bool isNull() const { return !m_ctx; }
    CertInfo info() const;
    const void* context() const { return m_ctx.get(); }  // PCCERT_CONTEXT
    QByteArray der() const;

    // Signing-capable certificates (with private key) from the user's personal store.
    static QList<Certificate> personalCertificates();
    // Opens a PFX/P12 file. The key stays in memory only.
    static Certificate fromPfx(const QString& path, const QString& password, QString* error);
    // Creates a self-signed signing certificate and saves it as a PFX protected by `pin`.
    static bool createSelfSigned(const QString& name, const QString& email, const QString& organization,
                                 const QString& pin, int validYears, const QString& pfxPath, QString* error);
    // Default folder for Yeria's own certificates.
    static QString userCertificateFolder();
    // Lets the user pick with the standard Windows certificate dialog (hwnd may be null).
    static Certificate pickWithWindowsDialog(void* hwnd);
    // Shows the standard Windows certificate details dialog.
    void showDetails(void* hwnd) const;

private:
    std::shared_ptr<const void> m_ctx;  // PCCERT_CONTEXT with a deleter
    std::shared_ptr<void> m_store;      // keeps a PFX memory store alive
    QString m_source;
};

struct SignOptions {
    int page = 0;
    QRectF viewRect;  // view coordinates; empty => invisible signature
    QString reason;
    QString location;
    QString contactInfo;
    QString signerName;  // shown in appearance; defaults to certificate name
    QImage handwritten;  // optional image of a handwritten signature
    bool showDetailsText = true;
    bool pades = true;       // ETSI.CAdES.detached (PAdES baseline) instead of adbe.pkcs7.detached
    bool timestamp = false;  // RFC 3161 timestamp from tsaUrl (needs internet)
    QString tsaUrl = QStringLiteral("http://timestamp.digicert.com");
    bool certify = false;    // certification (DocMDP) signature
    int certifyPermission = 2;  // 1 = no changes, 2 = form fill + sign, 3 = + annotations
    bool lockDocumentFields = false;
};

// Signs `pdf` (complete file bytes as saved on disk) and returns the new file
// bytes (original bytes + incremental update). Existing signatures stay valid.
QByteArray signPdf(const QByteArray& pdf, const Certificate& cert, const SignOptions& opt, QString* error);

struct SignatureStatus {
    int index = 0;
    QString fieldName;
    QString signerName;
    QString signerSubject;
    QString issuer;
    QString reason;
    QString location;
    QDateTime signingTime;
    bool hasTimestamp = false;
    QDateTime timestampTime;
    QString subFilter;
    bool integrityOk = false;       // cryptographic check of the signed bytes
    bool certificateTrusted = false;  // chains to a trusted root in Windows
    QString certificateProblem;
    bool revocationUnknown = false;  // it was not possible to check whether the certificate was cancelled
    bool coversWholeDocument = false;  // nothing was appended after this signature
    bool isDocumentTimestamp = false;
    bool isCertification = false;
    int docMdpPermission = 0;
    int page = -1;
    QRectF rect;  // view coords on `page`
    QString error;      // in plain words
    QString technical;  // the system's own message, for a tooltip or a report
    QByteArray signerCertDer;
    qint64 signedRevisionLength = 0;  // byte length of the revision this signature covers
};

QVector<SignatureStatus> verifySignatures(const QByteArray& pdf, const QByteArray& password = {});

// Returns the bytes of the document revision covered by a signature (for "view signed version").
QByteArray signedRevision(const QByteArray& pdf, const SignatureStatus& s);

}  // namespace yeria
