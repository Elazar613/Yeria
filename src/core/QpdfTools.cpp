#include "core/QpdfTools.h"

#include <qpdf/Buffer.hh>
#include <qpdf/Constants.h>
#include <qpdf/DLL.h>
#include <qpdf/Pl_Flate.hh>
#include <qpdf/QPDF.hh>
#include <qpdf/QPDFExc.hh>
#include <qpdf/QPDFObjectHandle.hh>
#include <qpdf/QPDFPageDocumentHelper.hh>
#include <qpdf/QPDFPageObjectHelper.hh>
#include <qpdf/QPDFWriter.hh>

#include <functional>
#include <memory>

namespace yeria::qpdftools {

namespace {

std::unique_ptr<QPDF> openPdf(const QByteArray& in, const QByteArray& password) {
    auto pdf = std::make_unique<QPDF>();
    pdf->setSuppressWarnings(true);
    pdf->setAttemptRecovery(true);
    pdf->processMemoryFile("document.pdf", in.constData(), size_t(in.size()),
                           password.isEmpty() ? nullptr : password.constData());
    return pdf;
}

QByteArray writeOut(QPDFWriter& w) {
    w.write();
    auto buf = w.getBufferSharedPointer();
    if (!buf) return {};
    return QByteArray(reinterpret_cast<const char*>(buf->getBuffer()), qsizetype(buf->getSize()));
}

void collectWarnings(QPDF& pdf, Result& r) {
    for (const auto& w : pdf.getWarnings()) r.warnings << QString::fromUtf8(w.what());
}

Result guarded(const std::function<void(Result&)>& fn) {
    Result r;
    try {
        fn(r);
    } catch (const std::exception& e) {
        r.data.clear();
        r.error = QString::fromUtf8(e.what());
    }
    return r;
}

std::string utf8(const QString& s) { return s.toUtf8().toStdString(); }

}  // namespace

Result encrypt(const QByteArray& in, const QByteArray& password, const EncryptOptions& o) {
    return guarded([&](Result& r) {
        auto pdf = openPdf(in, password);
        QPDFWriter w(*pdf);
        w.setOutputMemory();
        std::string user = utf8(o.userPassword), owner = utf8(o.ownerPassword);
        if (owner.empty()) owner = user;
        qpdf_r3_print_e print = !o.allowPrint ? qpdf_r3p_none : (o.allowHighResPrint ? qpdf_r3p_full : qpdf_r3p_low);
        w.setR6EncryptionParameters(user.c_str(), owner.c_str(), o.allowAccessibility, o.allowCopy, o.allowAssemble,
                                    o.allowAnnotate, o.allowFillForms, o.allowModify, print, o.encryptMetadata);
        r.data = writeOut(w);
        collectWarnings(*pdf, r);
    });
}

Result decrypt(const QByteArray& in, const QByteArray& password) {
    return guarded([&](Result& r) {
        auto pdf = openPdf(in, password);
        if (pdf->isEncrypted() && !pdf->ownerPasswordMatched() && !pdf->allowModifyAll()) {
            // Opened with the user password only; respecting the author's restrictions.
            throw std::runtime_error("The owner password is required to remove security from this document.");
        }
        QPDFWriter w(*pdf);
        w.setOutputMemory();
        w.setPreserveEncryption(false);
        r.data = writeOut(w);
        collectWarnings(*pdf, r);
    });
}

Result optimize(const QByteArray& in, const QByteArray& password, const OptimizeOptions& o) {
    return guarded([&](Result& r) {
        auto pdf = openPdf(in, password);
        if (o.removeUnreferenced) QPDFPageDocumentHelper(*pdf).removeUnreferencedResources();
        QPDFWriter w(*pdf);
        w.setOutputMemory();
        Pl_Flate::setCompressionLevel(o.compressionLevel);
        w.setCompressStreams(true);
        w.setDecodeLevel(qpdf_dl_generalized);
        w.setRecompressFlate(o.recompressFlate);
        if (o.objectStreams) w.setObjectStreamMode(qpdf_o_generate);
        if (o.linearize) w.setLinearization(true);
        r.data = writeOut(w);
        collectWarnings(*pdf, r);
    });
}

Result setInfo(const QByteArray& in, const QByteArray& password, const QMap<QString, QString>& info, bool removeXmp) {
    return guarded([&](Result& r) {
        auto pdf = openPdf(in, password);
        QPDFObjectHandle trailer = pdf->getTrailer();
        QPDFObjectHandle infoDict = trailer.getKey("/Info");
        if (!infoDict.isDictionary()) {
            infoDict = pdf->makeIndirectObject(QPDFObjectHandle::newDictionary());
            trailer.replaceKey("/Info", infoDict);
        }
        for (auto it = info.cbegin(); it != info.cend(); ++it) {
            std::string key = "/" + utf8(it.key());
            if (it.value().isEmpty())
                infoDict.removeKey(key);
            else
                infoDict.replaceKey(key, QPDFObjectHandle::newUnicodeString(utf8(it.value())));
        }
        if (removeXmp) pdf->getRoot().removeKey("/Metadata");
        QPDFWriter w(*pdf);
        w.setOutputMemory();
        r.data = writeOut(w);
        collectWarnings(*pdf, r);
    });
}

QMap<QString, QString> readInfo(const QByteArray& in, const QByteArray& password, QString* error) {
    QMap<QString, QString> out;
    try {
        auto pdf = openPdf(in, password);
        QPDFObjectHandle infoDict = pdf->getTrailer().getKey("/Info");
        if (infoDict.isDictionary()) {
            for (const auto& key : infoDict.getKeys()) {
                QPDFObjectHandle v = infoDict.getKey(key);
                if (v.isString()) out.insert(QString::fromStdString(key.substr(1)), QString::fromStdString(v.getUTF8Value()));
            }
        }
    } catch (const std::exception& e) {
        if (error) *error = QString::fromUtf8(e.what());
    }
    return out;
}

static bool isJavaScriptAction(QPDFObjectHandle a) {
    return a.isDictionary() && a.getKey("/S").isName() &&
           (a.getKey("/S").getName() == "/JavaScript" || a.getKey("/S").getName() == "/Launch" ||
            a.getKey("/S").getName() == "/ImportData" || a.getKey("/S").getName() == "/SubmitForm");
}

Result sanitize(const QByteArray& in, const QByteArray& password, const SanitizeOptions& o, int* removedCount) {
    int removed = 0;
    Result res = guarded([&](Result& r) {
        auto pdf = openPdf(in, password);
        QPDFObjectHandle root = pdf->getRoot();
        QPDFObjectHandle names = root.getKey("/Names");
        if (o.removeJavaScript) {
            if (names.isDictionary() && names.hasKey("/JavaScript")) {
                names.removeKey("/JavaScript");
                ++removed;
            }
            if (root.hasKey("/OpenAction") && isJavaScriptAction(root.getKey("/OpenAction"))) {
                root.removeKey("/OpenAction");
                ++removed;
            }
            QPDFObjectHandle acro = root.getKey("/AcroForm");
            if (acro.isDictionary() && acro.hasKey("/XFA")) {
                acro.removeKey("/XFA");
                ++removed;
            }
            for (QPDFObjectHandle obj : pdf->getAllObjects()) {
                if (!obj.isDictionary()) continue;
                if (obj.hasKey("/AA")) {
                    obj.removeKey("/AA");
                    ++removed;
                }
                if (obj.hasKey("/A") && isJavaScriptAction(obj.getKey("/A"))) {
                    obj.removeKey("/A");
                    ++removed;
                }
                if (obj.hasKey("/Next") && isJavaScriptAction(obj.getKey("/Next"))) {
                    obj.removeKey("/Next");
                    ++removed;
                }
            }
        }
        if (o.removeEmbeddedFiles && names.isDictionary() && names.hasKey("/EmbeddedFiles")) {
            names.removeKey("/EmbeddedFiles");
            ++removed;
        }
        if (o.removeMetadata) {
            if (root.hasKey("/Metadata")) {
                root.removeKey("/Metadata");
                ++removed;
            }
            if (pdf->getTrailer().hasKey("/Info")) {
                pdf->getTrailer().removeKey("/Info");
                ++removed;
            }
            for (QPDFObjectHandle obj : pdf->getAllObjects()) {
                if (obj.isDictionary() && obj.hasKey("/PieceInfo")) {
                    obj.removeKey("/PieceInfo");
                    ++removed;
                }
                if (obj.isStream() && obj.getDict().hasKey("/Metadata")) obj.getDict().removeKey("/Metadata");
            }
        }
        if (o.removeForms && root.hasKey("/AcroForm")) {
            root.removeKey("/AcroForm");
            ++removed;
        }
        if (o.removeEmbeddedFiles || o.removeLinks || o.removeComments || o.removeForms) {
            for (auto& page : QPDFPageDocumentHelper(*pdf).getAllPages()) {
                QPDFObjectHandle po = page.getObjectHandle();
                QPDFObjectHandle annots = po.getKey("/Annots");
                if (!annots.isArray()) continue;
                QPDFObjectHandle kept = QPDFObjectHandle::newArray();
                for (int i = 0; i < annots.getArrayNItems(); ++i) {
                    QPDFObjectHandle a = annots.getArrayItem(i);
                    std::string st = a.isDictionary() && a.getKey("/Subtype").isName() ? a.getKey("/Subtype").getName() : "";
                    bool drop = (o.removeEmbeddedFiles && st == "/FileAttachment") || (o.removeLinks && st == "/Link") ||
                                (o.removeForms && st == "/Widget") ||
                                (o.removeComments && st != "/Link" && st != "/Widget" && !st.empty());
                    if (drop)
                        ++removed;
                    else
                        kept.appendItem(a);
                }
                po.replaceKey("/Annots", kept);
            }
        }
        QPDFWriter w(*pdf);
        w.setOutputMemory();
        r.data = writeOut(w);
        collectWarnings(*pdf, r);
    });
    if (removedCount) *removedCount = removed;
    return res;
}

Result repair(const QByteArray& in, const QByteArray& password) {
    return guarded([&](Result& r) {
        auto pdf = openPdf(in, password);
        pdf->getAllObjects();  // forces full parse / xref reconstruction
        QPDFWriter w(*pdf);
        w.setOutputMemory();
        w.setCompressStreams(true);
        r.data = writeOut(w);
        collectWarnings(*pdf, r);
    });
}

QStringList check(const QByteArray& in, const QByteArray& password, bool* ok) {
    QStringList out;
    bool good = true;
    try {
        auto pdf = openPdf(in, password);
        out << QStringLiteral("PDF %1").arg(QString::fromStdString(pdf->getPDFVersion()));
        out << QStringLiteral("Objects: %1").arg(pdf->getObjectCount());
        int pages = int(QPDFPageDocumentHelper(*pdf).getAllPages().size());
        out << QStringLiteral("Pages: %1").arg(pages);
        out << QStringLiteral("Linearized: %1").arg(pdf->isLinearized() ? "yes" : "no");
        out << QStringLiteral("Encrypted: %1").arg(pdf->isEncrypted() ? "yes" : "no");
        // decode every stream to surface damage
        for (QPDFObjectHandle obj : pdf->getAllObjects()) {
            if (!obj.isStream()) continue;
            try {
                obj.getStreamData(qpdf_dl_generalized);
            } catch (const std::exception& e) {
                good = false;
                out << QString::fromUtf8(e.what());
            }
        }
        for (const auto& w : pdf->getWarnings()) {
            good = false;
            out << QString::fromUtf8(w.what());
        }
    } catch (const std::exception& e) {
        good = false;
        out << QString::fromUtf8(e.what());
    }
    if (ok) *ok = good;
    return out;
}

QString version() { return QStringLiteral(QPDF_VERSION); }

}  // namespace yeria::qpdftools
