#include "core/Signer.h"

#include "core/FontRights.h"

#include "core/PdfDocument.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QPainter>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTextOption>
#include <QUuid>

#define CMSG_SIGNER_ENCODE_INFO_HAS_CMS_FIELDS
#define CMSG_SIGNED_ENCODE_INFO_HAS_CMS_FIELDS
#include <windows.h>
#include <wincrypt.h>
#include <cryptuiapi.h>
#include <ncrypt.h>

#include <qpdf/QPDF.hh>
#include <qpdf/QPDFAcroFormDocumentHelper.hh>
#include <qpdf/QPDFObjectHandle.hh>
#include <qpdf/QPDFPageDocumentHelper.hh>
#include <qpdf/QPDFPageObjectHelper.hh>

#include <map>
#include <set>

namespace yeria {

// translations are filed under the namespace, or the class for its methods
static QString tr(const char* s) {
    const QString t = QCoreApplication::translate("yeria", s);
    return t != QLatin1String(s) ? t : QCoreApplication::translate("yeria::Certificate", s);
}

static constexpr DWORD kEnc = X509_ASN_ENCODING | PKCS_7_ASN_ENCODING;

// ============================================================ small helpers
static QDateTime fromFileTime(const FILETIME& ft) {
    quint64 v = (quint64(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
    if (v < 116444736000000000ULL) return {};
    return QDateTime::fromMSecsSinceEpoch(qint64((v - 116444736000000000ULL) / 10000), QTimeZone::UTC).toLocalTime();
}

static FILETIME toFileTime(const QDateTime& dt) {
    quint64 v = quint64(dt.toMSecsSinceEpoch()) * 10000ULL + 116444736000000000ULL;
    FILETIME ft;
    ft.dwLowDateTime = DWORD(v & 0xffffffff);
    ft.dwHighDateTime = DWORD(v >> 32);
    return ft;
}

static QString pdfDate(const QDateTime& dtIn) {
    QDateTime dt = dtIn.toLocalTime();
    int off = dt.offsetFromUtc() / 60;
    QChar sign = off >= 0 ? QChar('+') : QChar('-');
    off = std::abs(off);
    return QStringLiteral("D:%1%2%3'%4'").arg(dt.toString("yyyyMMddHHmmss")).arg(sign)
        .arg(off / 60, 2, 10, QChar('0')).arg(off % 60, 2, 10, QChar('0'));
}

static QDateTime parsePdfDate(QString s) {
    if (s.startsWith("D:")) s = s.mid(2);
    if (s.size() < 4) return {};
    QString digits;
    int i = 0;
    while (i < s.size() && s[i].isDigit() && digits.size() < 14) digits += s[i++];
    static const char pad[] = "00000101000000";  // defaults: month 01, day 01, 00:00:00
    while (digits.size() < 14) digits += QChar(pad[digits.size()]);
    QDateTime dt = QDateTime::fromString(digits.left(14), "yyyyMMddHHmmss");
    if (!dt.isValid()) return {};
    if (i < s.size() && (s[i] == '+' || s[i] == '-' || s[i] == 'Z')) {
        int sign = s[i] == '-' ? -1 : 1;
        int hh = s.mid(i + 1, 2).toInt(), mm = s.mid(i + 4, 2).toInt();
        dt.setTimeZone(QTimeZone::fromSecondsAheadOfUtc(s[i] == 'Z' ? 0 : sign * (hh * 3600 + mm * 60)));
    }
    return dt.toLocalTime();
}

static QString certName(PCCERT_CONTEXT c, DWORD type, DWORD flags = 0) {
    wchar_t buf[512];
    DWORD n = CertGetNameStringW(c, type, flags, nullptr, buf, 512);
    return n > 1 ? QString::fromWCharArray(buf) : QString();
}

static QByteArray certProp(PCCERT_CONTEXT c, DWORD prop) {
    DWORD cb = 0;
    if (!CertGetCertificateContextProperty(c, prop, nullptr, &cb)) return {};
    QByteArray b(int(cb), 0);
    if (!CertGetCertificateContextProperty(c, prop, b.data(), &cb)) return {};
    return b;
}

static QString winError(DWORD e = GetLastError()) {
    wchar_t* msg = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                   e, 0, reinterpret_cast<LPWSTR>(&msg), 0, nullptr);
    QString s = msg ? QString::fromWCharArray(msg).trimmed() : QString();
    if (msg) LocalFree(msg);
    return QStringLiteral("%1 (0x%2)").arg(s).arg(qulonglong(e), 8, 16, QChar('0'));
}

// DER builders
static QByteArray derLen(qsizetype n) {
    QByteArray b;
    if (n < 0x80) {
        b.append(char(n));
    } else {
        QByteArray t;
        while (n > 0) {
            t.prepend(char(n & 0xff));
            n >>= 8;
        }
        b.append(char(0x80 | t.size()));
        b.append(t);
    }
    return b;
}
static QByteArray der(unsigned char tag, const QByteArray& content) {
    QByteArray b;
    b.append(char(tag));
    b.append(derLen(content.size()));
    b.append(content);
    return b;
}
// Total length of a DER element at the start of `b` (0 if malformed).
static qsizetype derTotalLength(const QByteArray& b) {
    if (b.size() < 2) return 0;
    unsigned char l = uchar(b[1]);
    if (l < 0x80) return 2 + l;
    int n = l & 0x7f;
    if (n == 0 || n > 4 || b.size() < 2 + n) return 0;
    qsizetype len = 0;
    for (int i = 0; i < n; ++i) len = (len << 8) | uchar(b[2 + i]);
    return 2 + n + len;
}

// ============================================================ Certificate
static std::shared_ptr<const void> wrapCert(PCCERT_CONTEXT c) {
    return std::shared_ptr<const void>(c, [](const void* p) { CertFreeCertificateContext(static_cast<PCCERT_CONTEXT>(p)); });
}

CertInfo Certificate::info() const {
    CertInfo ci;
    auto c = static_cast<PCCERT_CONTEXT>(m_ctx.get());
    if (!c) return ci;
    ci.subject = certName(c, CERT_NAME_SIMPLE_DISPLAY_TYPE);
    ci.issuer = certName(c, CERT_NAME_SIMPLE_DISPLAY_TYPE, CERT_NAME_ISSUER_FLAG);
    ci.email = certName(c, CERT_NAME_EMAIL_TYPE);
    wchar_t dn[1024];
    if (CertNameToStrW(X509_ASN_ENCODING, &c->pCertInfo->Subject, CERT_X500_NAME_STR, dn, 1024) > 1)
        ci.subjectFull = QString::fromWCharArray(dn);
    QByteArray serial(reinterpret_cast<const char*>(c->pCertInfo->SerialNumber.pbData), int(c->pCertInfo->SerialNumber.cbData));
    std::reverse(serial.begin(), serial.end());
    ci.serial = QString::fromLatin1(serial.toHex(':').toUpper());
    ci.thumbprint = QString::fromLatin1(certProp(c, CERT_SHA1_HASH_PROP_ID).toHex().toUpper());
    ci.validFrom = fromFileTime(c->pCertInfo->NotBefore);
    ci.validTo = fromFileTime(c->pCertInfo->NotAfter);
    QString alg = QString::fromLatin1(c->pCertInfo->SubjectPublicKeyInfo.Algorithm.pszObjId);
    DWORD bits = CertGetPublicKeyLength(kEnc, &c->pCertInfo->SubjectPublicKeyInfo);
    ci.keyAlgorithm = (alg == QLatin1String(szOID_RSA_RSA) ? QStringLiteral("RSA") :
                       alg == QLatin1String(szOID_ECC_PUBLIC_KEY) ? QStringLiteral("ECDSA") : alg) +
                      QStringLiteral(" %1").arg(bits);
    ci.selfSigned = CertCompareCertificateName(X509_ASN_ENCODING, &c->pCertInfo->Subject, &c->pCertInfo->Issuer);
    QByteArray kpi = certProp(c, CERT_KEY_PROV_INFO_PROP_ID);
    ci.hasPrivateKey = !kpi.isEmpty() || !certProp(c, CERT_NCRYPT_KEY_HANDLE_PROP_ID).isEmpty() ||
                       !certProp(c, CERT_KEY_CONTEXT_PROP_ID).isEmpty();
    if (!kpi.isEmpty()) {
        auto* info = reinterpret_cast<const CRYPT_KEY_PROV_INFO*>(kpi.constData());
        QString prov = info->pwszProvName ? QString::fromWCharArray(info->pwszProvName) : QString();
        ci.hardwareToken = prov.contains("Smart Card", Qt::CaseInsensitive) || prov.contains("eToken", Qt::CaseInsensitive) ||
                           prov.contains("Token", Qt::CaseInsensitive) || prov.contains("Card", Qt::CaseInsensitive);
    }
    ci.source = m_source;
    return ci;
}

QByteArray Certificate::der() const {
    auto c = static_cast<PCCERT_CONTEXT>(m_ctx.get());
    if (!c) return {};
    return QByteArray(reinterpret_cast<const char*>(c->pbCertEncoded), int(c->cbCertEncoded));
}

static bool canSign(PCCERT_CONTEXT c) {
    BYTE usage = 0;
    if (CertGetIntendedKeyUsage(kEnc, c->pCertInfo, &usage, 1)) {
        if (!(usage & (CERT_DIGITAL_SIGNATURE_KEY_USAGE | CERT_NON_REPUDIATION_KEY_USAGE))) return false;
    }
    return true;
}

QList<Certificate> Certificate::personalCertificates() {
    QList<Certificate> out;
    HCERTSTORE store = CertOpenStore(CERT_STORE_PROV_SYSTEM_W, 0, 0,
                                     CERT_SYSTEM_STORE_CURRENT_USER | CERT_STORE_READONLY_FLAG | CERT_STORE_OPEN_EXISTING_FLAG, L"MY");
    if (!store) return out;
    PCCERT_CONTEXT c = nullptr;
    while ((c = CertEnumCertificatesInStore(store, c)) != nullptr) {
        if (certProp(c, CERT_KEY_PROV_INFO_PROP_ID).isEmpty()) continue;
        if (!canSign(c)) continue;
        Certificate cert;
        cert.m_ctx = wrapCert(CertDuplicateCertificateContext(c));
        cert.m_source = QStringLiteral("store");
        out << cert;
    }
    CertCloseStore(store, 0);
    return out;
}

Certificate Certificate::fromPfx(const QString& path, const QString& password, QString* error) {
    Certificate cert;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (error) *error = f.errorString();
        return cert;
    }
    QByteArray data = f.readAll();
    CRYPT_DATA_BLOB blob{DWORD(data.size()), reinterpret_cast<BYTE*>(data.data())};
    if (!PFXIsPFXBlob(&blob)) {
        if (error) *error = tr("Not a PFX/P12 certificate file");
        return cert;
    }
    std::wstring pw = password.toStdWString();
    // Keep the key in memory only (never persisted to the user's key store), as a CNG key.
    const DWORD importFlags = PKCS12_NO_PERSIST_KEY | PKCS12_ALWAYS_CNG_KSP | CRYPT_USER_KEYSET;
    HCERTSTORE store = PFXImportCertStore(&blob, pw.c_str(), importFlags);
    if (!store && password.isEmpty()) store = PFXImportCertStore(&blob, nullptr, importFlags);
    SecureZeroMemory(pw.data(), pw.size() * sizeof(wchar_t));
    if (!store) {
        DWORD e = GetLastError();
        if (error) *error = (e == ERROR_INVALID_PASSWORD || e == 0x80070056) ? tr("Wrong PIN / password") : winError(e);
        return cert;
    }
    cert.m_store = std::shared_ptr<void>(store, [](void* s) { CertCloseStore(static_cast<HCERTSTORE>(s), 0); });
    PCCERT_CONTEXT c = nullptr;
    while ((c = CertEnumCertificatesInStore(store, c)) != nullptr) {
        bool hasKey = !certProp(c, CERT_KEY_PROV_INFO_PROP_ID).isEmpty() || !certProp(c, CERT_NCRYPT_KEY_HANDLE_PROP_ID).isEmpty() ||
                      !certProp(c, CERT_KEY_CONTEXT_PROP_ID).isEmpty();
        if (hasKey) {
            cert.m_ctx = wrapCert(CertDuplicateCertificateContext(c));
            cert.m_source = QStringLiteral("file");
            CertFreeCertificateContext(c);
            break;
        }
    }
    if (cert.isNull() && error) *error = tr("The file does not contain a private key");
    return cert;
}

QString Certificate::userCertificateFolder() {
    QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/certificates");
    QDir().mkpath(dir);
    return dir;
}

static bool setKeyProp(NCRYPT_KEY_HANDLE k, LPCWSTR name, DWORD v) {
    return NCryptSetProperty(k, name, reinterpret_cast<PBYTE>(&v), sizeof(v), 0) == ERROR_SUCCESS;
}

bool Certificate::createSelfSigned(const QString& name, const QString& email, const QString& organization,
                                   const QString& pin, int validYears, const QString& pfxPath, QString* error) {
    if (name.trimmed().isEmpty()) {
        if (error) *error = tr("A name is required");
        return false;
    }
    if (pin.size() < 4) {
        if (error) *error = tr("The PIN must have at least 4 characters");
        return false;
    }
    NCRYPT_PROV_HANDLE prov = 0;
    NCRYPT_KEY_HANDLE key = 0;
    PCCERT_CONTEXT cert = nullptr;
    HCERTSTORE mem = nullptr;
    bool ok = false;
    std::wstring container = QStringLiteral("Yeria-%1").arg(QUuid::createUuid().toString(QUuid::WithoutBraces)).toStdWString();
    auto fail = [&](const QString& what) {
        if (error) *error = what + QStringLiteral(": ") + winError();
    };
    do {
        if (NCryptOpenStorageProvider(&prov, MS_KEY_STORAGE_PROVIDER, 0) != ERROR_SUCCESS) { fail("NCryptOpenStorageProvider"); break; }
        if (NCryptCreatePersistedKey(prov, &key, BCRYPT_RSA_ALGORITHM, container.c_str(), 0, 0) != ERROR_SUCCESS) { fail("NCryptCreatePersistedKey"); break; }
        setKeyProp(key, NCRYPT_LENGTH_PROPERTY, 3072);
        setKeyProp(key, NCRYPT_EXPORT_POLICY_PROPERTY, NCRYPT_ALLOW_EXPORT_FLAG | NCRYPT_ALLOW_PLAINTEXT_EXPORT_FLAG);
        setKeyProp(key, NCRYPT_KEY_USAGE_PROPERTY, NCRYPT_ALLOW_SIGNING_FLAG);
        if (NCryptFinalizeKey(key, 0) != ERROR_SUCCESS) { fail("NCryptFinalizeKey"); break; }

        auto esc = [](QString s) { s.replace('"', "\"\""); return QStringLiteral("\"%1\"").arg(s); };
        QString dn = QStringLiteral("CN=%1").arg(esc(name.trimmed()));
        if (!organization.trimmed().isEmpty()) dn += QStringLiteral(", O=%1").arg(esc(organization.trimmed()));
        if (!email.trimmed().isEmpty()) dn += QStringLiteral(", E=%1").arg(esc(email.trimmed()));
        std::wstring dnw = dn.toStdWString();
        DWORD cb = 0;
        DWORD strFlags = CERT_X500_NAME_STR | CERT_NAME_STR_COMMA_FLAG | CERT_NAME_STR_FORCE_UTF8_DIR_STR_FLAG;
        if (!CertStrToNameW(X509_ASN_ENCODING, dnw.c_str(), strFlags, nullptr, nullptr, &cb, nullptr)) { fail("CertStrToName"); break; }
        QByteArray nameBlob(int(cb), 0);
        if (!CertStrToNameW(X509_ASN_ENCODING, dnw.c_str(), strFlags, nullptr, reinterpret_cast<BYTE*>(nameBlob.data()), &cb, nullptr)) { fail("CertStrToName"); break; }
        CERT_NAME_BLOB subject{cb, reinterpret_cast<BYTE*>(nameBlob.data())};

        // Extensions: key usage + extended key usage (document signing, email protection)
        BYTE kuBits = CERT_DIGITAL_SIGNATURE_KEY_USAGE | CERT_NON_REPUDIATION_KEY_USAGE;
        CRYPT_BIT_BLOB ku{1, &kuBits, 0};
        BYTE* kuEnc = nullptr;
        DWORD kuLen = 0;
        CryptEncodeObjectEx(X509_ASN_ENCODING, X509_KEY_USAGE, &ku, CRYPT_ENCODE_ALLOC_FLAG, nullptr, &kuEnc, &kuLen);
        LPSTR ekuOids[] = {const_cast<LPSTR>("1.3.6.1.4.1.311.10.3.12"), const_cast<LPSTR>(szOID_PKIX_KP_EMAIL_PROTECTION)};
        CERT_ENHKEY_USAGE eku{2, ekuOids};
        BYTE* ekuEnc = nullptr;
        DWORD ekuLen = 0;
        CryptEncodeObjectEx(X509_ASN_ENCODING, X509_ENHANCED_KEY_USAGE, &eku, CRYPT_ENCODE_ALLOC_FLAG, nullptr, &ekuEnc, &ekuLen);
        CERT_EXTENSION exts[2] = {
            {const_cast<LPSTR>(szOID_KEY_USAGE), TRUE, {kuLen, kuEnc}},
            {const_cast<LPSTR>(szOID_ENHANCED_KEY_USAGE), FALSE, {ekuLen, ekuEnc}},
        };
        CERT_EXTENSIONS extensions{2, exts};

        CRYPT_KEY_PROV_INFO kpi{};
        kpi.pwszContainerName = const_cast<LPWSTR>(container.c_str());
        kpi.pwszProvName = const_cast<LPWSTR>(MS_KEY_STORAGE_PROVIDER);
        kpi.dwProvType = 0;
        kpi.dwKeySpec = 0;
        CRYPT_ALGORITHM_IDENTIFIER sigAlg{};
        sigAlg.pszObjId = const_cast<LPSTR>(szOID_RSA_SHA256RSA);
        SYSTEMTIME start, end;
        GetSystemTime(&start);
        end = start;
        end.wYear = WORD(end.wYear + std::clamp(validYears, 1, 30));
        if (end.wMonth == 2 && end.wDay == 29) end.wDay = 28;
        cert = CertCreateSelfSignCertificate(key, &subject, 0, &kpi, &sigAlg, &start, &end, &extensions);
        if (kuEnc) LocalFree(kuEnc);
        if (ekuEnc) LocalFree(ekuEnc);
        if (!cert) { fail("CertCreateSelfSignCertificate"); break; }

        mem = CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, 0, nullptr);
        PCCERT_CONTEXT added = nullptr;
        if (!CertAddCertificateContextToStore(mem, cert, CERT_STORE_ADD_ALWAYS, &added)) { fail("CertAddCertificateContextToStore"); break; }
        CertSetCertificateContextProperty(added, CERT_KEY_PROV_INFO_PROP_ID, 0, &kpi);
        CertFreeCertificateContext(added);

        std::wstring pw = pin.toStdWString();
        CRYPT_DATA_BLOB pfx{0, nullptr};
        DWORD flags = EXPORT_PRIVATE_KEYS | REPORT_NOT_ABLE_TO_EXPORT_PRIVATE_KEY | REPORT_NO_PRIVATE_KEY;
        PKCS12_PBES2_EXPORT_PARAMS pbes2{sizeof(PKCS12_PBES2_EXPORT_PARAMS), nullptr, const_cast<LPWSTR>(PKCS12_PBES2_ALG_AES256_SHA256)};
        bool aes = PFXExportCertStoreEx(mem, &pfx, pw.c_str(), &pbes2, flags | PKCS12_EXPORT_PBES2_PARAMS);
        void* para = &pbes2;
        if (!aes) {  // older Windows: default (3DES) protection
            flags &= ~PKCS12_EXPORT_PBES2_PARAMS;
            para = nullptr;
            if (!PFXExportCertStoreEx(mem, &pfx, pw.c_str(), nullptr, flags)) { fail("PFXExportCertStoreEx"); break; }
        } else {
            flags |= PKCS12_EXPORT_PBES2_PARAMS;
        }
        QByteArray out(int(pfx.cbData), 0);
        pfx.pbData = reinterpret_cast<BYTE*>(out.data());
        if (!PFXExportCertStoreEx(mem, &pfx, pw.c_str(), para, flags)) { fail("PFXExportCertStoreEx"); break; }
        SecureZeroMemory(pw.data(), pw.size() * sizeof(wchar_t));
        QSaveFile sf(pfxPath);
        if (!sf.open(QIODevice::WriteOnly) || sf.write(out) != out.size() || !sf.commit()) {
            if (error) *error = sf.errorString();
            break;
        }
        ok = true;
    } while (false);
    if (cert) CertFreeCertificateContext(cert);
    if (mem) CertCloseStore(mem, 0);
    if (key) {
        NCryptDeleteKey(key, 0);  // the private key only lives in the PIN protected PFX
        key = 0;
    }
    if (prov) NCryptFreeObject(prov);
    return ok;
}

Certificate Certificate::pickWithWindowsDialog(void* hwnd) {
    Certificate cert;
    HCERTSTORE store = CertOpenStore(CERT_STORE_PROV_SYSTEM_W, 0, 0, CERT_SYSTEM_STORE_CURRENT_USER | CERT_STORE_READONLY_FLAG, L"MY");
    if (!store) return cert;
    PCCERT_CONTEXT c = CryptUIDlgSelectCertificateFromStore(store, static_cast<HWND>(hwnd), nullptr, nullptr, 0, 0, nullptr);
    if (c) {
        cert.m_ctx = wrapCert(c);
        cert.m_source = QStringLiteral("store");
    }
    CertCloseStore(store, 0);
    return cert;
}

void Certificate::showDetails(void* hwnd) const {
    auto c = static_cast<PCCERT_CONTEXT>(m_ctx.get());
    if (c) CryptUIDlgViewContext(CERT_STORE_CERTIFICATE_CONTEXT, c, static_cast<HWND>(hwnd), nullptr, 0, nullptr);
}

// ============================================================ CMS creation
namespace {

struct KeyHandle {
    HCRYPTPROV_OR_NCRYPT_KEY_HANDLE h = 0;
    DWORD spec = 0;
    BOOL mustFree = FALSE;
    ~KeyHandle() {
        if (!mustFree || !h) return;
        if (spec == CERT_NCRYPT_KEY_SPEC) NCryptFreeObject(h);
        else CryptReleaseContext(h, 0);
    }
};

QByteArray signingCertificateV2(PCCERT_CONTEXT c) {
    QByteArray hash = QCryptographicHash::hash(
        QByteArray::fromRawData(reinterpret_cast<const char*>(c->pbCertEncoded), int(c->cbCertEncoded)), QCryptographicHash::Sha256);
    QByteArray issuerName(reinterpret_cast<const char*>(c->pCertInfo->Issuer.pbData), int(c->pCertInfo->Issuer.cbData));
    QByteArray serialBE(reinterpret_cast<const char*>(c->pCertInfo->SerialNumber.pbData), int(c->pCertInfo->SerialNumber.cbData));
    std::reverse(serialBE.begin(), serialBE.end());
    if (!serialBE.isEmpty() && (uchar(serialBE[0]) & 0x80)) serialBE.prepend('\0');
    QByteArray generalNames = der(0x30, der(0xA4, issuerName));  // GeneralNames { directoryName [4] Name }
    QByteArray issuerSerial = der(0x30, generalNames + der(0x02, serialBE));
    QByteArray essCertIdV2 = der(0x30, der(0x04, hash) + issuerSerial);  // hashAlgorithm defaults to SHA-256
    return der(0x30, der(0x30, essCertIdV2));
}

QByteArray createCms(PCCERT_CONTEXT cert, const QByteArray& part1, const QByteArray& part2, bool pades, bool timestamp,
                     const QString& tsaUrl, QString* error) {
    KeyHandle key;
    bool haveKey = CryptAcquireCertificatePrivateKey(cert, CRYPT_ACQUIRE_ALLOW_NCRYPT_KEY_FLAG, nullptr, &key.h, &key.spec, &key.mustFree);
    if (!haveKey) {
        // Keys imported from a PFX without persisting are attached directly to the context.
        QByteArray h = certProp(cert, CERT_NCRYPT_KEY_HANDLE_PROP_ID);
        if (h.size() == sizeof(NCRYPT_KEY_HANDLE)) {
            key.h = *reinterpret_cast<const NCRYPT_KEY_HANDLE*>(h.constData());
            key.spec = CERT_NCRYPT_KEY_SPEC;
            key.mustFree = FALSE;
            haveKey = true;
        } else {
            QByteArray kc = certProp(cert, CERT_KEY_CONTEXT_PROP_ID);
            if (kc.size() >= int(sizeof(CERT_KEY_CONTEXT))) {
                auto* ctx = reinterpret_cast<const CERT_KEY_CONTEXT*>(kc.constData());
                key.h = ctx->hCryptProv;
                key.spec = ctx->dwKeySpec;
                key.mustFree = FALSE;
                haveKey = key.h != 0;
            }
        }
    }
    if (!haveKey) {
        DWORD e = GetLastError();
        if (error) *error = (e == SCARD_W_CANCELLED_BY_USER || e == ERROR_CANCELLED) ? tr("Cancelled by user")
                                                                                       : tr("Cannot access the private key: %1").arg(winError(e));
        return {};
    }
    // certificate chain to embed
    std::vector<CERT_BLOB> certBlobs;
    PCCERT_CHAIN_CONTEXT chain = nullptr;
    CERT_CHAIN_PARA cp{};
    cp.cbSize = sizeof(cp);
    if (CertGetCertificateChain(nullptr, cert, nullptr, cert->hCertStore, &cp, 0, nullptr, &chain) && chain && chain->cChain > 0) {
        for (DWORD i = 0; i < chain->rgpChain[0]->cElement; ++i) {
            PCCERT_CONTEXT cc = chain->rgpChain[0]->rgpElement[i]->pCertContext;
            certBlobs.push_back({cc->cbCertEncoded, cc->pbCertEncoded});
        }
    }
    if (certBlobs.empty()) certBlobs.push_back({cert->cbCertEncoded, cert->pbCertEncoded});

    // authenticated attributes
    QByteArray scv2 = signingCertificateV2(cert);
    CRYPT_ATTR_BLOB scv2Blob{DWORD(scv2.size()), reinterpret_cast<BYTE*>(scv2.data())};
    std::vector<CRYPT_ATTRIBUTE> attrs;
    attrs.push_back({const_cast<LPSTR>("1.2.840.113549.1.9.16.2.47"), 1, &scv2Blob});
    QByteArray timeEnc;
    CRYPT_ATTR_BLOB timeBlob{};
    if (!pades) {  // PAdES forbids the signing-time attribute; /M carries the time instead
        FILETIME now = toFileTime(QDateTime::currentDateTimeUtc());
        DWORD cb = 0;
        CryptEncodeObject(X509_ASN_ENCODING, szOID_RSA_signingTime, &now, nullptr, &cb);
        timeEnc.resize(int(cb));
        CryptEncodeObject(X509_ASN_ENCODING, szOID_RSA_signingTime, &now, reinterpret_cast<BYTE*>(timeEnc.data()), &cb);
        timeBlob = {cb, reinterpret_cast<BYTE*>(timeEnc.data())};
        attrs.push_back({const_cast<LPSTR>(szOID_RSA_signingTime), 1, &timeBlob});
    }

    CMSG_SIGNER_ENCODE_INFO signer{};
    signer.cbSize = sizeof(signer);
    signer.pCertInfo = cert->pCertInfo;
    signer.hNCryptKey = key.h;  // union with hCryptProv
    signer.dwKeySpec = key.spec;
    signer.HashAlgorithm.pszObjId = const_cast<LPSTR>(szOID_NIST_sha256);
    if (QByteArray(cert->pCertInfo->SubjectPublicKeyInfo.Algorithm.pszObjId) == szOID_ECC_PUBLIC_KEY)
        signer.HashEncryptionAlgorithm.pszObjId = const_cast<LPSTR>(szOID_ECDSA_SHA256);
    signer.cAuthAttr = DWORD(attrs.size());
    signer.rgAuthAttr = attrs.data();

    CMSG_SIGNED_ENCODE_INFO sei{};
    sei.cbSize = sizeof(sei);
    sei.cSigners = 1;
    sei.rgSigners = &signer;
    sei.cCertEncoded = DWORD(certBlobs.size());
    sei.rgCertEncoded = certBlobs.data();

    HCRYPTMSG msg = CryptMsgOpenToEncode(kEnc, CMSG_DETACHED_FLAG, CMSG_SIGNED, &sei, nullptr, nullptr);
    QByteArray out;
    if (!msg) {
        if (error) *error = winError();
    } else {
        bool ok = CryptMsgUpdate(msg, reinterpret_cast<const BYTE*>(part1.constData()), DWORD(part1.size()), FALSE) &&
                  CryptMsgUpdate(msg, reinterpret_cast<const BYTE*>(part2.constData()), DWORD(part2.size()), TRUE);
        DWORD cb = 0;
        if (ok && CryptMsgGetParam(msg, CMSG_CONTENT_PARAM, 0, nullptr, &cb)) {
            out.resize(int(cb));
            CryptMsgGetParam(msg, CMSG_CONTENT_PARAM, 0, out.data(), &cb);
            out.resize(int(cb));
        } else if (error) {
            DWORD e = GetLastError();
            *error = (e == SCARD_W_CANCELLED_BY_USER || e == ERROR_CANCELLED || e == NTE_USER_CANCELLED) ? tr("Cancelled by user")
                                                                                                           : tr("Signing failed: %1").arg(winError(e));
        }
        CryptMsgClose(msg);
    }
    if (chain) CertFreeCertificateChain(chain);
    if (out.isEmpty() || !timestamp) return out;

    // ---- RFC 3161 timestamp on the signature value
    HCRYPTMSG dec = CryptMsgOpenToDecode(kEnc, CMSG_DETACHED_FLAG, 0, 0, nullptr, nullptr);
    if (!dec) return out;
    QByteArray result = out;
    if (CryptMsgUpdate(dec, reinterpret_cast<const BYTE*>(out.constData()), DWORD(out.size()), TRUE)) {
        DWORD cb = 0;
        CryptMsgGetParam(dec, CMSG_ENCRYPTED_DIGEST, 0, nullptr, &cb);
        QByteArray sigValue(int(cb), 0);
        if (CryptMsgGetParam(dec, CMSG_ENCRYPTED_DIGEST, 0, sigValue.data(), &cb)) {
            PCRYPT_TIMESTAMP_CONTEXT ts = nullptr;
            std::wstring url = tsaUrl.toStdWString();
            CRYPT_TIMESTAMP_PARA tsp{};
            tsp.fRequestCerts = TRUE;
            if (CryptRetrieveTimeStamp(url.c_str(), 0, 20000, szOID_NIST_sha256, &tsp,
                                       reinterpret_cast<const BYTE*>(sigValue.constData()), DWORD(sigValue.size()),
                                       &ts, nullptr, nullptr) && ts) {
                CRYPT_ATTR_BLOB tokBlob{ts->cbEncoded, ts->pbEncoded};
                CRYPT_ATTRIBUTE tsAttr{const_cast<LPSTR>("1.2.840.113549.1.9.16.2.14"), 1, &tokBlob};
                BYTE* enc = nullptr;
                DWORD encLen = 0;
                if (CryptEncodeObjectEx(kEnc, PKCS_ATTRIBUTE, &tsAttr, CRYPT_ENCODE_ALLOC_FLAG, nullptr, &enc, &encLen)) {
                    CMSG_CTRL_ADD_SIGNER_UNAUTH_ATTR_PARA ua{};
                    ua.cbSize = sizeof(ua);
                    ua.dwSignerIndex = 0;
                    ua.blob = {encLen, enc};
                    if (CryptMsgControl(dec, 0, CMSG_CTRL_ADD_SIGNER_UNAUTH_ATTR, &ua)) {
                        DWORD n = 0;
                        if (CryptMsgGetParam(dec, CMSG_ENCODED_MESSAGE, 0, nullptr, &n)) {
                            QByteArray m(int(n), 0);
                            if (CryptMsgGetParam(dec, CMSG_ENCODED_MESSAGE, 0, m.data(), &n)) result = m.left(int(n));
                        }
                    }
                    LocalFree(enc);
                }
                CryptMemFree(ts);
            } else if (error) {
                *error = tr("Timestamp server did not answer (%1). The document was signed without a timestamp.").arg(winError());
            }
        }
    }
    CryptMsgClose(dec);
    return result;
}

// ============================================================ PDF incremental update
QByteArray pdfName(const QString& s) {
    QByteArray b = s.toUtf8(), out;
    for (char ch : b) {
        uchar c = uchar(ch);
        if (c < 33 || c > 126 || strchr("#()<>[]{}/%", c)) out += '#' + QByteArray::number(c, 16).rightJustified(2, '0');
        else out += ch;
    }
    return out;
}

QByteArray pdfString(const QString& s) {
    return QByteArray::fromStdString(QPDFObjectHandle::newUnicodeString(s.toUtf8().toStdString()).unparse());
}

PageGeom geomFromQpdf(QPDFPageObjectHelper& page) {
    PageGeom g;
    QPDFObjectHandle box = page.getCropBox(false, false);
    if (!box.isRectangle()) box = page.getMediaBox(false);
    if (box.isRectangle()) {
        auto r = box.getArrayAsRectangle();
        g.box = QRectF(QPointF(std::min(r.llx, r.urx), std::min(r.lly, r.ury)), QPointF(std::max(r.llx, r.urx), std::max(r.lly, r.ury)));
    } else {
        g.box = QRectF(0, 0, 612, 792);
    }
    QPDFObjectHandle rot = page.getAttribute("/Rotate", false);
    int deg = rot.isInteger() ? rot.getIntValueAsInt() : 0;
    deg = ((deg % 360) + 360) % 360;
    g.rot = deg / 90;
    return g;
}

QImage paintAppearance(const QSizeF& sizePt, const CertInfo& ci, const SignOptions& opt, double scale) {
    QSize px(std::max(8, int(sizePt.width() * scale)), std::max(8, int(sizePt.height() * scale)));
    QImage img(px, QImage::Format_ARGB32);
    img.fill(Qt::transparent);
    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing);
    p.setRenderHint(QPainter::TextAntialiasing);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    p.scale(scale, scale);
    QRectF r(QPointF(0, 0), sizePt);
    QString name = opt.signerName.isEmpty() ? ci.subject : opt.signerName;
    QRectF textRect = r.adjusted(3, 2, -3, -2);
    if (!opt.handwritten.isNull()) {
        QRectF imgRect = opt.showDetailsText ? QRectF(r.left(), r.top(), r.width() * 0.45, r.height()) : r;
        QSizeF s = QSizeF(opt.handwritten.size()).scaled(imgRect.size() - QSizeF(4, 4), Qt::KeepAspectRatio);
        p.drawImage(QRectF(imgRect.center() - QPointF(s.width() / 2, s.height() / 2), s), opt.handwritten);
        textRect.setLeft(r.left() + r.width() * 0.47);
    }
    if (opt.showDetailsText) {
        QStringList lines;
        lines << tr("Digitally signed by %1").arg(name);
        lines << tr("Date: %1").arg(QLocale().toString(QDateTime::currentDateTime(), QLocale::ShortFormat));
        if (!opt.reason.isEmpty()) lines << tr("Reason: %1").arg(opt.reason);
        if (!opt.location.isEmpty()) lines << tr("Location: %1").arg(opt.location);
        QString text = lines.join('\n');
        QFont f(QStringLiteral("Arial"));
        // fit text into the box
        double pt = 14;
        QTextOption to;
        to.setWrapMode(QTextOption::WordWrap);
        to.setTextDirection(text.isRightToLeft() || QLocale().textDirection() == Qt::RightToLeft ? Qt::RightToLeft : Qt::LeftToRight);
        for (; pt > 4; pt -= 0.5) {
            f.setPixelSize(std::max(1, int(pt * 10)));
            QFontMetricsF fm(f);
            QRectF br = fm.boundingRect(QRectF(0, 0, textRect.width() * 10, 1e6), Qt::TextWordWrap, text);
            if (br.height() <= textRect.height() * 10 && br.width() <= textRect.width() * 10) break;
        }
        p.save();
        p.scale(0.1, 0.1);
        f.setPixelSize(std::max(1, int(pt * 10)));
        p.setFont(embeddable(f));
        p.setPen(QColor(20, 40, 110));
        QRectF tr10(textRect.topLeft() * 10, textRect.size() * 10);
        to.setAlignment(Qt::AlignVCenter | Qt::AlignLeading);
        p.drawText(tr10, text, to);
        p.restore();
    }
    p.end();
    return img;
}

QByteArray zlibCompress(const QByteArray& raw) {
    QByteArray c = qCompress(raw, 9);
    return c.mid(4);  // strip Qt's 4-byte length prefix -> plain zlib stream (FlateDecode)
}

struct NewObject {
    int num;
    QByteArray body;  // everything between "n 0 obj" and "endobj"
};

}  // namespace

QByteArray signPdf(const QByteArray& pdf, const Certificate& certificate, const SignOptions& opt, QString* error) {
    auto cert = static_cast<PCCERT_CONTEXT>(certificate.context());
    if (!cert) {
        if (error) *error = tr("No certificate selected");
        return {};
    }
    CertInfo ci = certificate.info();
    if (ci.validTo.isValid() && ci.validTo < QDateTime::currentDateTime()) {
        if (error) *error = tr("The certificate has expired");
        return {};
    }
    try {
        QPDF q;
        q.setSuppressWarnings(true);
        q.processMemoryFile("in.pdf", pdf.constData(), size_t(pdf.size()));
        if (q.isEncrypted()) {
            if (error) *error = tr("Encrypted documents cannot be signed yet. Remove the password, sign, and then protect the document.");
            return {};
        }
        // ---- locate previous xref
        qsizetype sx = pdf.lastIndexOf("startxref");
        if (sx < 0) throw std::runtime_error("startxref not found");
        qint64 prevXref = pdf.mid(sx + 9, 32).trimmed().split('\n').first().split('\r').first().trimmed().toLongLong();
        QByteArray atXref = pdf.mid(prevXref, 64).trimmed();
        bool classicXref = atXref.startsWith("xref");

        QPDFObjectHandle trailer = q.getTrailer();
        QPDFObjectHandle root = q.getRoot();
        auto pages = QPDFPageDocumentHelper(q).getAllPages();
        if (pages.empty()) throw std::runtime_error("document has no pages");
        int pageIndex = std::clamp(opt.page, 0, int(pages.size()) - 1);
        QPDFPageObjectHelper pageH = pages[size_t(pageIndex)];
        QPDFObjectHandle page = pageH.getObjectHandle();
        PageGeom g = geomFromQpdf(pageH);

        int nextNum = std::max(trailer.getKey("/Size").isInteger() ? trailer.getKey("/Size").getIntValueAsInt() : 0,
                               int(q.getObjectCount()) + 1);
        auto alloc = [&] { return nextNum++; };
        auto ref = [](int n) { return QByteArray::number(n) + " 0 R"; };

        std::set<QPDFObjGen> modified;
        const int sigNum = alloc();
        const int fieldNum = alloc();
        std::vector<NewObject> objects;

        // ---- field name
        QPDFObjectHandle acro = root.getKey("/AcroForm");
        bool acroIsNew = !acro.isDictionary();
        if (acroIsNew) {
            acro = QPDFObjectHandle::newDictionary();
            root.replaceKey("/AcroForm", acro);
            modified.insert(root.getObjGen());
        } else if (acro.isIndirect()) {
            modified.insert(acro.getObjGen());
        } else {
            modified.insert(root.getObjGen());
        }
        QPDFObjectHandle fields = acro.getKey("/Fields");
        int sigCount = 0;
        std::set<std::string> names;
        for (auto& f : QPDFAcroFormDocumentHelper(q).getFormFields()) {
            names.insert(f.getFullyQualifiedName());
            if (f.getFieldType() == "/Sig") ++sigCount;
        }
        QString fieldName;
        for (int i = sigCount + 1;; ++i) {
            fieldName = QStringLiteral("Signature%1").arg(i);
            if (!names.count(fieldName.toStdString())) break;
        }

        // ---- appearance
        bool visible = !opt.viewRect.isEmpty();
        QRectF pdfRect = visible ? g.toPdf(opt.viewRect) : QRectF();
        QByteArray apRef;
        if (visible) {
            QImage img = paintAppearance(opt.viewRect.size(), ci, opt, 4.0);
            int w = img.width(), h = img.height();
            QByteArray rgb, alpha;
            rgb.reserve(w * h * 3);
            alpha.reserve(w * h);
            for (int y = 0; y < h; ++y) {
                const QRgb* line = reinterpret_cast<const QRgb*>(img.constScanLine(y));
                for (int x = 0; x < w; ++x) {
                    QRgb c = line[x];
                    rgb.append(char(qRed(c))).append(char(qGreen(c))).append(char(qBlue(c)));
                    alpha.append(char(qAlpha(c)));
                }
            }
            QByteArray rgbZ = zlibCompress(rgb), alphaZ = zlibCompress(alpha);
            int smaskNum = alloc(), imgNum = alloc(), apNum = alloc();
            objects.push_back({smaskNum, "<< /Type /XObject /Subtype /Image /Width " + QByteArray::number(w) + " /Height " +
                                             QByteArray::number(h) + " /ColorSpace /DeviceGray /BitsPerComponent 8 /Filter /FlateDecode /Length " +
                                             QByteArray::number(alphaZ.size()) + " >>\nstream\n" + alphaZ + "\nendstream"});
            objects.push_back({imgNum, "<< /Type /XObject /Subtype /Image /Width " + QByteArray::number(w) + " /Height " +
                                           QByteArray::number(h) + " /ColorSpace /DeviceRGB /BitsPerComponent 8 /Filter /FlateDecode /SMask " +
                                           ref(smaskNum) + " /Length " + QByteArray::number(rgbZ.size()) + " >>\nstream\n" + rgbZ + "\nendstream"});
            const double bw = opt.viewRect.width(), bh = opt.viewRect.height();
            QByteArray content = "q " + QByteArray::number(bw, 'f', 3) + " 0 0 " + QByteArray::number(bh, 'f', 3) + " 0 0 cm /Img Do Q";
            double m[6];
            g.stampMatrix(QRectF(QPointF(0, 0), opt.viewRect.size()), m);
            QByteArray matrix = "[" + QByteArray::number(m[0], 'f', 4) + " " + QByteArray::number(m[1], 'f', 4) + " " +
                                QByteArray::number(m[2], 'f', 4) + " " + QByteArray::number(m[3], 'f', 4) + " 0 0]";
            objects.push_back({apNum, "<< /Type /XObject /Subtype /Form /BBox [0 0 " + QByteArray::number(bw, 'f', 3) + " " +
                                          QByteArray::number(bh, 'f', 3) + "] /Matrix " + matrix +
                                          " /Resources << /XObject << /Img " + ref(imgNum) + " >> >> /Length " +
                                          QByteArray::number(content.size()) + " >>\nstream\n" + content + "\nendstream"});
            apRef = ref(apNum);
        }

        // ---- widget / field
        auto num = [](double v) { return QByteArray::number(v, 'f', 3); };
        QByteArray rectStr = visible ? "[" + num(pdfRect.left()) + " " + num(pdfRect.top()) + " " + num(pdfRect.right()) + " " + num(pdfRect.bottom()) + "]"
                                     : QByteArray("[0 0 0 0]");
        QPDFObjGen pageOg = page.getObjGen();
        QByteArray field = "<< /Type /Annot /Subtype /Widget /FT /Sig /T " + pdfString(fieldName) + " /V " + ref(sigNum) +
                           " /F " + QByteArray(visible ? "4" : "132") + " /P " + QByteArray::number(pageOg.getObj()) + " " +
                           QByteArray::number(pageOg.getGen()) + " R /Rect " + rectStr;
        if (visible) field += " /AP << /N " + apRef + " >>";
        if (opt.lockDocumentFields) field += " /Lock << /Type /SigFieldLock /Action /All >>";
        field += " >>";
        objects.push_back({fieldNum, field});

        // ---- page /Annots
        QPDFObjectHandle annots = page.getKey("/Annots");
        // we cannot reference our new object through qpdf, so serialize manually
        QByteArray annotsArray = "[";
        if (annots.isArray()) {
            for (int i = 0; i < annots.getArrayNItems(); ++i)
                annotsArray += QByteArray::fromStdString(annots.getArrayItem(i).unparse()) + " ";
        }
        annotsArray += ref(fieldNum) + "]";
        std::map<QPDFObjGen, QByteArray> rewritten;  // full replacement bodies for existing objects
        if (annots.isIndirect()) {
            rewritten[annots.getObjGen()] = annotsArray;
        } else {
            page.replaceKey("/Annots", QPDFObjectHandle::newArray());  // placeholder, replaced in text below
            modified.insert(pageOg);
        }

        // ---- AcroForm /Fields and flags
        acro.replaceKey("/SigFlags", QPDFObjectHandle::newInteger(3));
        QByteArray fieldsArray = "[";
        if (fields.isArray())
            for (int i = 0; i < fields.getArrayNItems(); ++i) fieldsArray += QByteArray::fromStdString(fields.getArrayItem(i).unparse()) + " ";
        fieldsArray += ref(fieldNum) + "]";
        if (fields.isIndirect()) {
            rewritten[fields.getObjGen()] = fieldsArray;
        } else {
            acro.replaceKey("/Fields", QPDFObjectHandle::newArray());  // placeholder
        }

        // ---- certification (DocMDP)
        QByteArray reference;
        if (opt.certify) {
            reference = " /Reference [<< /Type /SigRef /TransformMethod /DocMDP /TransformParams << /Type /TransformParams /P " +
                        QByteArray::number(std::clamp(opt.certifyPermission, 1, 3)) + " /V /1.2 >> >>]";
            root.replaceKey("/Perms", QPDFObjectHandle::newDictionary());  // placeholder
            modified.insert(root.getObjGen());
        }

        // Serialize modified existing objects, replacing placeholders with our arrays/refs.
        auto serialize = [&](QPDFObjectHandle obj) {
            QByteArray s = QByteArray::fromStdString(obj.unparseResolved());
            return s;
        };
        auto replacePlaceholder = [](QByteArray& s, const QByteArray& key, const QByteArray& value) {
            // qpdf prints an empty array as "[ ]" and an empty dictionary as "<< >>"
            for (qsizetype k = s.indexOf(key); k >= 0; k = s.indexOf(key, k + 1)) {
                qsizetype p = k + key.size();
                while (p < s.size() && s[p] == ' ') ++p;
                if (p >= s.size()) break;
                QByteArray open = s.mid(p, 2) == "<<" ? QByteArray("<<") : s.mid(p, 1);
                QByteArray close = open == "<<" ? QByteArray(">>") : QByteArray("]");
                if (open != "[" && open != "<<") continue;
                qsizetype c = s.indexOf(close, p + open.size());
                if (c < 0 || !s.mid(p + open.size(), c - p - open.size()).trimmed().isEmpty()) continue;
                s.replace(k, c + close.size() - k, key + " " + value);
                return true;
            }
            return false;
        };

        for (const QPDFObjGen& og : modified) {
            QPDFObjectHandle obj = q.getObject(og);
            QByteArray s = serialize(obj);
            if (og == pageOg && !annots.isIndirect()) replacePlaceholder(s, "/Annots", annotsArray);
            if (!fields.isIndirect() && (og == acro.getObjGen() || og == root.getObjGen())) replacePlaceholder(s, "/Fields", fieldsArray);
            if (opt.certify && og == root.getObjGen()) replacePlaceholder(s, "/Perms", "<< /DocMDP " + ref(sigNum) + " >>");
            rewritten[og] = s;
        }

        // ---- signature dictionary with placeholders
        const qsizetype baseReserve = opt.timestamp ? 20000 : 10000;
        QByteArray result;
        for (int attempt = 0; attempt < 2; ++attempt) {
            const qsizetype reserve = baseReserve * (attempt + 1) + qsizetype(ci.subjectFull.size()) * 8;
            const QByteArray brPlaceholder = "/ByteRange [0 0000000000 0000000000 0000000000]";
            QByteArray sig = "<< /Type /Sig /Filter /Adobe.PPKLite /SubFilter " +
                             QByteArray(opt.pades ? "/ETSI.CAdES.detached" : "/adbe.pkcs7.detached") + " " + brPlaceholder +
                             " /Contents <" + QByteArray(reserve * 2, '0') + "> /M " + pdfString(pdfDate(QDateTime::currentDateTime()));
            QString signerName = opt.signerName.isEmpty() ? ci.subject : opt.signerName;
            if (!signerName.isEmpty()) sig += " /Name " + pdfString(signerName);
            if (!opt.reason.isEmpty()) sig += " /Reason " + pdfString(opt.reason);
            if (!opt.location.isEmpty()) sig += " /Location " + pdfString(opt.location);
            if (!opt.contactInfo.isEmpty()) sig += " /ContactInfo " + pdfString(opt.contactInfo);
            sig += reference;
            sig += " /Prop_Build << /App << /Name /Yeria /REx (" + QByteArray(YERIA_VERSION) + ") >> >> >>";

            // ---- assemble update
            QByteArray out = pdf;
            if (!out.endsWith('\n')) out += '\n';
            std::map<int, qint64> offsets;
            auto writeObj = [&](int n, int gen, const QByteArray& body) {
                offsets[n] = out.size();
                out += QByteArray::number(n) + " " + QByteArray::number(gen) + " obj\n" + body + "\nendobj\n";
            };
            std::map<int, int> gens;
            for (auto& [og, body] : rewritten) {
                writeObj(og.getObj(), og.getGen(), body);
                gens[og.getObj()] = og.getGen();
            }
            qint64 sigOffset = out.size();
            writeObj(sigNum, 0, sig);
            for (const auto& o : objects) writeObj(o.num, 0, o.body);

            QByteArray trailerExtra = " /Root " + QByteArray::fromStdString(root.unparse());
            if (trailer.hasKey("/Info")) trailerExtra += " /Info " + QByteArray::fromStdString(trailer.getKey("/Info").unparse());
            if (trailer.hasKey("/ID")) trailerExtra += " /ID " + QByteArray::fromStdString(trailer.getKey("/ID").unparseResolved());
            trailerExtra += " /Prev " + QByteArray::number(prevXref);

            qint64 xrefOffset = out.size();
            if (classicXref) {
                out += "xref\n";
                for (auto it = offsets.begin(); it != offsets.end();) {
                    auto runEnd = it;
                    int count = 1;
                    while (std::next(runEnd) != offsets.end() && std::next(runEnd)->first == runEnd->first + 1) {
                        ++runEnd;
                        ++count;
                    }
                    out += QByteArray::number(it->first) + " " + QByteArray::number(count) + "\n";
                    for (int i = 0; i < count; ++i, ++it) {
                        int gen = gens.count(it->first) ? gens[it->first] : 0;
                        out += QByteArray::number(it->second).rightJustified(10, '0') + " " +
                               QByteArray::number(gen).rightJustified(5, '0') + " n\r\n";
                    }
                }
                out += "trailer\n<< /Size " + QByteArray::number(nextNum) + trailerExtra + " >>\n";
            } else {
                int xrefNum = nextNum;
                offsets[xrefNum] = xrefOffset;
                QByteArray index = "[", rows;
                for (auto it = offsets.begin(); it != offsets.end();) {
                    auto start = it;
                    int count = 0;
                    auto prev = it;
                    do {
                        int gen = gens.count(it->first) ? gens[it->first] : 0;
                        rows += char(1);
                        quint32 off = quint32(it->second);
                        rows += char((off >> 24) & 0xff);
                        rows += char((off >> 16) & 0xff);
                        rows += char((off >> 8) & 0xff);
                        rows += char(off & 0xff);
                        rows += char((gen >> 8) & 0xff);
                        rows += char(gen & 0xff);
                        ++count;
                        prev = it;
                        ++it;
                    } while (it != offsets.end() && it->first == prev->first + 1);
                    index += QByteArray::number(start->first) + " " + QByteArray::number(count) + " ";
                }
                index = index.trimmed() + "]";
                out += QByteArray::number(xrefNum) + " 0 obj\n<< /Type /XRef /Size " + QByteArray::number(xrefNum + 1) +
                       " /Index " + index + " /W [1 4 2]" + trailerExtra + " /Length " + QByteArray::number(rows.size()) +
                       " >>\nstream\n" + rows + "\nendstream\nendobj\n";
            }
            out += "startxref\n" + QByteArray::number(xrefOffset) + "\n%%EOF\n";

            // ---- byte range
            qsizetype brPos = out.indexOf(brPlaceholder, sigOffset);
            qsizetype lt = out.indexOf("/Contents <", sigOffset) + 10;
            qsizetype gt = out.indexOf('>', lt);
            if (brPos < 0 || lt < 10 || gt < 0) throw std::runtime_error("internal: placeholder not found");
            qint64 a = lt, b = gt + 1, len2 = out.size() - b;
            QByteArray br = "/ByteRange [0 " + QByteArray::number(a) + " " + QByteArray::number(b) + " " + QByteArray::number(len2) + "]";
            br = br.left(br.size() - 1) + QByteArray(brPlaceholder.size() - br.size(), ' ') + "]";
            out.replace(brPos, brPlaceholder.size(), br);

            QString cmsError;
            QByteArray cms = createCms(cert, out.left(a), out.mid(b), opt.pades, opt.timestamp, opt.tsaUrl, &cmsError);
            if (cms.isEmpty()) {
                if (error) *error = cmsError;
                return {};
            }
            if (!cmsError.isEmpty() && error) *error = cmsError;  // warning (e.g. timestamp failed)
            if (cms.size() > reserve) continue;  // retry with a bigger placeholder
            QByteArray hex = cms.toHex().toUpper();
            out.replace(a + 1, hex.size(), hex);
            result = out;
            break;
        }
        if (result.isEmpty() && error) *error = tr("Signature is larger than the reserved space");
        return result;
    } catch (const std::exception& e) {
        if (error) *error = tr("Cannot sign: %1").arg(QString::fromUtf8(e.what()));
        return {};
    }
}

// ============================================================ verification
static QString trustProblem(DWORD status) {
    QStringList p;
    if (status & CERT_TRUST_IS_UNTRUSTED_ROOT) p << tr("the certificate does not chain to a trusted authority (self-signed or unknown issuer)");
    if (status & CERT_TRUST_IS_PARTIAL_CHAIN) p << tr("the issuer certificate was not found");
    if (status & CERT_TRUST_IS_NOT_TIME_VALID) p << tr("the certificate was not valid at signing time");
    if (status & CERT_TRUST_IS_REVOKED) p << tr("the certificate was revoked");
    if (status & CERT_TRUST_IS_NOT_SIGNATURE_VALID) p << tr("the certificate signature is invalid");
    if (status & CERT_TRUST_IS_NOT_VALID_FOR_USAGE) p << tr("the certificate is not valid for signing");
    if (status & CERT_TRUST_IS_CYCLIC) p << tr("the certificate chain is cyclic");
    return p.join(QStringLiteral("; "));
}

// What a signature leaves out may be only the signature itself: "<hex digits>", the very bytes that are
// checked. Anything else between the two signed parts is content that nobody signed (a forged page
// can hide there while the signed bytes stay as they were).
static bool gapIsOnlySignature(const QByteArray& pdf, qint64 from, qint64 to, const std::string& contents) {
    // (a few programs leave the < and > themselves inside the signed parts)
    const bool outside = from < to && pdf[from] == '<';
    if (!outside && !(from > 0 && pdf[from - 1] == '<' && to < pdf.size() && pdf[to] == '>')) return false;
    if (outside && (to - from < 2 || pdf[to - 1] != '>')) return false;
    const qint64 a = outside ? from + 1 : from, b = outside ? to - 1 : to;
    QByteArray hex;
    hex.reserve(b - a);
    for (qint64 i = a; i < b; ++i) {
        const char c = pdf[i];
        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) hex += c;
        else if (c != ' ' && c != '\r' && c != '\n' && c != '\t' && c != '\f' && c != '\0') return false;
    }
    if (hex.size() % 2) hex += '0';
    return QByteArray::fromHex(hex) == QByteArray::fromStdString(contents);
}

QVector<SignatureStatus> verifySignatures(const QByteArray& pdf, const QByteArray& password) {
    QVector<SignatureStatus> out;
    try {
        QPDF q;
        q.setSuppressWarnings(true);
        q.processMemoryFile("in.pdf", pdf.constData(), size_t(pdf.size()), password.isEmpty() ? nullptr : password.constData());
        QPDFAcroFormDocumentHelper af(q);
        auto pages = QPDFPageDocumentHelper(q).getAllPages();
        std::map<QPDFObjGen, int> annotPage;
        for (size_t i = 0; i < pages.size(); ++i) {
            QPDFObjectHandle annots = pages[i].getObjectHandle().getKey("/Annots");
            if (annots.isArray())
                for (int k = 0; k < annots.getArrayNItems(); ++k) annotPage[annots.getArrayItem(k).getObjGen()] = int(i);
        }
        int index = 0;
        for (auto& f : af.getFormFields()) {
            if (f.getFieldType() != "/Sig") continue;
            QPDFObjectHandle v = f.getValue();
            if (!v.isDictionary()) continue;  // empty signature field
            SignatureStatus s;
            s.index = index++;
            s.fieldName = QString::fromStdString(f.getFullyQualifiedName());
            auto str = [&](const char* k) {
                QPDFObjectHandle o = v.getKey(k);
                return o.isString() ? QString::fromStdString(o.getUTF8Value()) : QString();
            };
            s.reason = str("/Reason");
            s.location = str("/Location");
            s.signerName = str("/Name");
            s.signingTime = parsePdfDate(str("/M"));
            s.subFilter = v.getKey("/SubFilter").isName() ? QString::fromStdString(v.getKey("/SubFilter").getName()).mid(1) : QString();
            s.isDocumentTimestamp = s.subFilter == QLatin1String("ETSI.RFC3161");
            QPDFObjectHandle refs = v.getKey("/Reference");
            if (refs.isArray())
                for (int i = 0; i < refs.getArrayNItems(); ++i) {
                    QPDFObjectHandle r = refs.getArrayItem(i);
                    if (r.isDictionary() && r.getKey("/TransformMethod").isName() && r.getKey("/TransformMethod").getName() == "/DocMDP") {
                        s.isCertification = true;
                        QPDFObjectHandle p = r.getKey("/TransformParams").getKey("/P");
                        s.docMdpPermission = p.isInteger() ? p.getIntValueAsInt() : 2;
                    }
                }
            // widget location
            QPDFObjectHandle fo = f.getObjectHandle();
            auto locate = [&](QPDFObjectHandle w) {
                auto it = annotPage.find(w.getObjGen());
                if (it == annotPage.end()) return false;
                s.page = it->second;
                if (w.getKey("/Rect").isRectangle()) {
                    auto r = w.getKey("/Rect").getArrayAsRectangle();
                    PageGeom g = geomFromQpdf(pages[size_t(s.page)]);
                    s.rect = g.toView(QRectF(QPointF(r.llx, r.lly), QPointF(r.urx, r.ury)).normalized());
                }
                return true;
            };
            if (!locate(fo) && fo.getKey("/Kids").isArray())
                for (int i = 0; i < fo.getKey("/Kids").getArrayNItems(); ++i)
                    if (locate(fo.getKey("/Kids").getArrayItem(i))) break;

            QPDFObjectHandle brObj = v.getKey("/ByteRange");
            QPDFObjectHandle contentsObj = v.getKey("/Contents");
            if (!brObj.isArray() || brObj.getArrayNItems() != 4 || !contentsObj.isString()) {
                s.error = tr("Malformed signature dictionary");
                out << s;
                continue;
            }
            qint64 br[4];
            for (int i = 0; i < 4; ++i) br[i] = brObj.getArrayItem(i).isInteger() ? brObj.getArrayItem(i).getIntValue() : -1;
            if (br[0] != 0 || br[1] < 0 || br[2] < br[1] || br[3] < 0 || br[2] + br[3] > pdf.size()) {
                s.error = tr("Invalid byte range");
                out << s;
                continue;
            }
            if (!gapIsOnlySignature(pdf, br[1], br[2], contentsObj.getStringValue())) {
                s.error = tr("Part of this file is not protected by the signature: it may have been forged");
                out << s;
                continue;
            }
            s.signedRevisionLength = br[2] + br[3];
            qint64 tail = pdf.size() - (br[2] + br[3]);
            s.coversWholeDocument = tail == 0 || pdf.mid(br[2] + br[3]).trimmed().isEmpty();
            QByteArray cms = QByteArray::fromStdString(contentsObj.getStringValue());
            qsizetype dl = derTotalLength(cms);
            if (dl > 0 && dl <= cms.size()) cms.truncate(dl);
            QByteArray p1 = pdf.mid(0, br[1]), p2 = pdf.mid(br[2], br[3]);

            PCCERT_CONTEXT signer = nullptr;
            HCERTSTORE msgStore = CryptGetMessageCertificates(kEnc, 0, 0, reinterpret_cast<const BYTE*>(cms.constData()), DWORD(cms.size()));
            if (s.isDocumentTimestamp) {
                QByteArray all = p1 + p2;
                PCRYPT_TIMESTAMP_CONTEXT ts = nullptr;
                if (CryptVerifyTimeStampSignature(reinterpret_cast<const BYTE*>(cms.constData()), DWORD(cms.size()),
                                                  reinterpret_cast<const BYTE*>(all.constData()), DWORD(all.size()), nullptr, &ts, &signer, nullptr)) {
                    s.integrityOk = true;
                    s.hasTimestamp = true;
                    s.timestampTime = fromFileTime(ts->pTimeStamp->ftTime);
                    s.signingTime = s.timestampTime;
                    CryptMemFree(ts);
                } else {
                    s.technical = winError();
                    s.error = tr("The signature is damaged: the document was changed or saved again after it was signed");
                }
            } else if (s.subFilter == QLatin1String("adbe.pkcs7.sha1")) {
                CRYPT_VERIFY_MESSAGE_PARA vp{sizeof(vp), kEnc, 0, nullptr, nullptr};
                DWORD decLen = 0;
                if (CryptVerifyMessageSignature(&vp, 0, reinterpret_cast<const BYTE*>(cms.constData()), DWORD(cms.size()), nullptr, &decLen, nullptr)) {
                    QByteArray dec(int(decLen), 0);
                    if (CryptVerifyMessageSignature(&vp, 0, reinterpret_cast<const BYTE*>(cms.constData()), DWORD(cms.size()),
                                                    reinterpret_cast<BYTE*>(dec.data()), &decLen, &signer)) {
                        dec.truncate(int(decLen));
                        s.integrityOk = dec == QCryptographicHash::hash(p1 + p2, QCryptographicHash::Sha1);
                    }
                }
                if (!s.integrityOk && s.error.isEmpty()) s.error = tr("The document was changed after it was signed");
            } else {
                CRYPT_VERIFY_MESSAGE_PARA vp{sizeof(vp), kEnc, 0, nullptr, nullptr};
                const BYTE* parts[2] = {reinterpret_cast<const BYTE*>(p1.constData()), reinterpret_cast<const BYTE*>(p2.constData())};
                DWORD sizes[2] = {DWORD(p1.size()), DWORD(p2.size())};
                if (CryptVerifyDetachedMessageSignature(&vp, 0, reinterpret_cast<const BYTE*>(cms.constData()), DWORD(cms.size()), 2,
                                                        parts, sizes, &signer)) {
                    s.integrityOk = true;
                } else {
                    DWORD e = GetLastError();
                    s.error = (e == DWORD(NTE_BAD_SIGNATURE) || e == DWORD(CRYPT_E_HASH_VALUE))
                                  ? tr("The document was changed after it was signed")
                                  : tr("The signature is damaged: the document was changed or saved again after it was signed");
                    s.technical = winError(e);
                }
                // signed attributes: signing time; unsigned: timestamp token
                HCRYPTMSG dec = CryptMsgOpenToDecode(kEnc, CMSG_DETACHED_FLAG, 0, 0, nullptr, nullptr);
                if (dec && CryptMsgUpdate(dec, reinterpret_cast<const BYTE*>(cms.constData()), DWORD(cms.size()), TRUE)) {
                    auto readAttrs = [&](DWORD param, auto&& fn) {
                        DWORD cb = 0;
                        if (!CryptMsgGetParam(dec, param, 0, nullptr, &cb)) return;
                        QByteArray buf(int(cb), 0);
                        if (!CryptMsgGetParam(dec, param, 0, buf.data(), &cb)) return;
                        auto* attrs = reinterpret_cast<const CRYPT_ATTRIBUTES*>(buf.constData());
                        for (DWORD i = 0; i < attrs->cAttr; ++i) fn(attrs->rgAttr[i]);
                    };
                    readAttrs(CMSG_SIGNER_AUTH_ATTR_PARAM, [&](const CRYPT_ATTRIBUTE& a) {
                        if (QByteArray(a.pszObjId) == szOID_RSA_signingTime && a.cValue > 0) {
                            FILETIME ft;
                            DWORD n = sizeof(ft);
                            if (CryptDecodeObject(X509_ASN_ENCODING, szOID_RSA_signingTime, a.rgValue[0].pbData, a.rgValue[0].cbData, 0, &ft, &n))
                                s.signingTime = fromFileTime(ft);
                        }
                    });
                    DWORD cb = 0;
                    QByteArray sigValue;
                    if (CryptMsgGetParam(dec, CMSG_ENCRYPTED_DIGEST, 0, nullptr, &cb)) {
                        sigValue.resize(int(cb));
                        CryptMsgGetParam(dec, CMSG_ENCRYPTED_DIGEST, 0, sigValue.data(), &cb);
                    }
                    readAttrs(CMSG_SIGNER_UNAUTH_ATTR_PARAM, [&](const CRYPT_ATTRIBUTE& a) {
                        if (QByteArray(a.pszObjId) == "1.2.840.113549.1.9.16.2.14" && a.cValue > 0) {
                            PCRYPT_TIMESTAMP_CONTEXT ts = nullptr;
                            if (CryptVerifyTimeStampSignature(a.rgValue[0].pbData, a.rgValue[0].cbData,
                                                              reinterpret_cast<const BYTE*>(sigValue.constData()), DWORD(sigValue.size()),
                                                              nullptr, &ts, nullptr, nullptr)) {
                                s.hasTimestamp = true;
                                s.timestampTime = fromFileTime(ts->pTimeStamp->ftTime);
                                CryptMemFree(ts);
                            }
                        }
                    });
                }
                if (dec) CryptMsgClose(dec);
            }
            if (signer) {
                s.signerSubject = certName(signer, CERT_NAME_SIMPLE_DISPLAY_TYPE);
                s.issuer = certName(signer, CERT_NAME_SIMPLE_DISPLAY_TYPE, CERT_NAME_ISSUER_FLAG);
                // the name comes from the certificate; the one written in the document proves nothing
                if (!s.signerSubject.isEmpty()) s.signerName = s.signerSubject;
                s.signerCertDer = QByteArray(reinterpret_cast<const char*>(signer->pbCertEncoded), int(signer->cbCertEncoded));
                CERT_CHAIN_PARA cp{};
                cp.cbSize = sizeof(cp);
                FILETIME at = toFileTime(s.hasTimestamp ? s.timestampTime : (s.signingTime.isValid() ? s.signingTime : QDateTime::currentDateTime()));
                PCCERT_CHAIN_CONTEXT chain = nullptr;
                if (CertGetCertificateChain(nullptr, signer, &at, msgStore, &cp, CERT_CHAIN_REVOCATION_CHECK_CACHE_ONLY, nullptr, &chain) && chain) {
                    DWORD st = chain->TrustStatus.dwErrorStatus & ~(CERT_TRUST_REVOCATION_STATUS_UNKNOWN | CERT_TRUST_IS_OFFLINE_REVOCATION);
                    s.certificateTrusted = st == CERT_TRUST_NO_ERROR;
                    s.revocationUnknown = st != chain->TrustStatus.dwErrorStatus;
                    s.certificateProblem = trustProblem(st);
                    CertFreeCertificateChain(chain);
                }
                CertFreeCertificateContext(signer);
            }
            if (msgStore) CertCloseStore(msgStore, 0);
            out << s;
        }
    } catch (const std::exception& e) {
        SignatureStatus s;
        s.error = tr("The signatures could not be checked: the file could not be read");
        s.technical = QString::fromUtf8(e.what());
        out << s;
    }
    return out;
}

QByteArray signedRevision(const QByteArray& pdf, const SignatureStatus& s) {
    if (s.signedRevisionLength <= 0 || s.signedRevisionLength > pdf.size()) return {};
    return pdf.left(s.signedRevisionLength);
}

}  // namespace yeria
