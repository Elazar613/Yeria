// Yeria - structural PDF tools powered by qpdf (encryption, optimization,
// metadata, sanitizing, repair).
#pragma once

#include <QByteArray>
#include <QMap>
#include <QString>
#include <QStringList>

namespace yeria::qpdftools {

struct EncryptOptions {
    QString userPassword;   // required to open (may be empty)
    QString ownerPassword;  // required to change permissions (must not be empty)
    bool allowPrint = true;
    bool allowHighResPrint = true;
    bool allowModify = false;
    bool allowCopy = false;
    bool allowAnnotate = false;
    bool allowFillForms = true;
    bool allowAssemble = false;
    bool allowAccessibility = true;
    bool encryptMetadata = true;
};

struct OptimizeOptions {
    bool objectStreams = true;
    bool recompressFlate = true;
    int compressionLevel = 9;
    bool linearize = false;  // "fast web view"
    bool removeUnreferenced = true;
};

struct SanitizeOptions {
    bool removeJavaScript = true;
    bool removeEmbeddedFiles = false;
    bool removeMetadata = false;
    bool removeLinks = false;
    bool removeComments = false;
    bool removeForms = false;
};

struct Result {
    QByteArray data;
    QString error;
    QStringList warnings;
    bool ok() const { return !data.isEmpty(); }
};

Result encrypt(const QByteArray& in, const QByteArray& password, const EncryptOptions& opt);
Result decrypt(const QByteArray& in, const QByteArray& password);
Result optimize(const QByteArray& in, const QByteArray& password, const OptimizeOptions& opt);
Result setInfo(const QByteArray& in, const QByteArray& password, const QMap<QString, QString>& info, bool removeXmp);
Result sanitize(const QByteArray& in, const QByteArray& password, const SanitizeOptions& opt, int* removedCount = nullptr);
Result repair(const QByteArray& in, const QByteArray& password);

// Document information dictionary (Title, Author ...)
QMap<QString, QString> readInfo(const QByteArray& in, const QByteArray& password, QString* error = nullptr);

// Structural check; returns human-readable findings.
QStringList check(const QByteArray& in, const QByteArray& password, bool* ok);

QString version();

}  // namespace yeria::qpdftools
