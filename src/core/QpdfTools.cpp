#include "core/QpdfTools.h"

#include <qpdf/Buffer.hh>
#include <qpdf/Constants.h>
#include <qpdf/DLL.h>
#include <qpdf/Pl_Flate.hh>
#include <qpdf/QPDF.hh>
#include <qpdf/QPDFAcroFormDocumentHelper.hh>
#include <qpdf/QPDFAnnotationObjectHelper.hh>
#include <qpdf/QPDFFormFieldObjectHelper.hh>
#include <qpdf/QPDFExc.hh>
#include <qpdf/QPDFObjectHandle.hh>
#include <qpdf/QPDFPageDocumentHelper.hh>
#include <qpdf/QPDFPageObjectHelper.hh>
#include <qpdf/QPDFWriter.hh>

#include <QRandomGenerator>

#include <cmath>
#include <cstdio>
#include <cstring>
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

// ===================================================================== form building
namespace {

constexpr int kFfReadOnly = 1 << 0, kFfRequired = 1 << 1, kFfMultiline = 1 << 12, kFfNoToggleToOff = 1 << 14,
              kFfRadio = 1 << 15, kFfCombo = 1 << 17, kFfEdit = 1 << 18;

std::string num(double v) {
    char b[32];
    std::snprintf(b, sizeof b, "%.3f", v);
    std::string s(b);
    while (!s.empty() && s.back() == '0') s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
    return s.empty() || s == "-" ? "0" : s;
}

QPDFObjectHandle text(const QString& s) { return QPDFObjectHandle::newUnicodeString(utf8(s)); }

QPDFObjectHandle fontDict(const char* base) {
    auto f = QPDFObjectHandle::newDictionary();
    f.replaceKey("/Type", QPDFObjectHandle::newName("/Font"));
    f.replaceKey("/Subtype", QPDFObjectHandle::newName("/Type1"));
    f.replaceKey("/BaseFont", QPDFObjectHandle::newName(base));
    if (std::string(base) != "/ZapfDingbats") f.replaceKey("/Encoding", QPDFObjectHandle::newName("/WinAnsiEncoding"));
    return f;
}

// Makes sure the document has an /AcroForm with default resources (Helvetica and ZapfDingbats).
QPDFObjectHandle ensureAcroForm(QPDF& pdf) {
    QPDFObjectHandle root = pdf.getRoot();
    QPDFObjectHandle af = root.getKey("/AcroForm");
    if (!af.isDictionary()) {
        af = pdf.makeIndirectObject(QPDFObjectHandle::newDictionary());
        root.replaceKey("/AcroForm", af);
    }
    if (!af.getKey("/Fields").isArray()) af.replaceKey("/Fields", QPDFObjectHandle::newArray());
    QPDFObjectHandle dr = af.getKey("/DR");
    if (!dr.isDictionary()) {
        dr = QPDFObjectHandle::newDictionary();
        af.replaceKey("/DR", dr);
    }
    QPDFObjectHandle fonts = dr.getKey("/Font");
    if (!fonts.isDictionary()) {
        fonts = QPDFObjectHandle::newDictionary();
        dr.replaceKey("/Font", fonts);
    }
    if (!fonts.hasKey("/Helv")) fonts.replaceKey("/Helv", pdf.makeIndirectObject(fontDict("/Helvetica")));
    if (!fonts.hasKey("/ZaDb")) fonts.replaceKey("/ZaDb", pdf.makeIndirectObject(fontDict("/ZapfDingbats")));
    if (!af.getKey("/DA").isString()) af.replaceKey("/DA", QPDFObjectHandle::newString("/Helv 0 Tf 0 g"));
    return af;
}

// Width/height of the field's content box: swapped on pages turned by 90/270 degrees.
void boxSize(const FieldSpec& s, double& w, double& h) {
    w = s.rect.width();
    h = s.rect.height();
    if (s.rotation % 180 != 0) std::swap(w, h);
}

std::string matrixFor(const FieldSpec& s) {
    // /Matrix that turns the upright content box onto the rotated page (PDF 12.5.5)
    double w, h;
    boxSize(s, w, h);
    switch (((s.rotation % 360) + 360) % 360) {
    case 90: return "[0 1 -1 0 " + num(h) + " 0]";
    case 180: return "[-1 0 0 -1 " + num(w) + " " + num(h) + "]";
    case 270: return "[0 -1 1 0 0 " + num(w) + "]";
    default: return "[1 0 0 1 0 0]";
    }
}

QPDFObjectHandle formXObject(QPDF& pdf, const FieldSpec& s, const std::string& content, bool zapf) {
    double w, h;
    boxSize(s, w, h);
    QPDFObjectHandle dict = QPDFObjectHandle::parse("<< /Type /XObject /Subtype /Form /BBox [0 0 " + num(w) + " " + num(h) +
                                                    "] /Matrix " + matrixFor(s) + " >>");
    const char* key = zapf ? "/ZaDb" : "/Helv";
    auto fonts = QPDFObjectHandle::newDictionary();
    fonts.replaceKey(key, pdf.getRoot().getKey("/AcroForm").getKey("/DR").getKey("/Font").getKey(key));
    auto res = QPDFObjectHandle::newDictionary();
    res.replaceKey("/Font", fonts);
    dict.replaceKey("/Resources", res);
    QPDFObjectHandle st = QPDFObjectHandle::newStream(&pdf, content);
    st.replaceDict(dict);
    return st;
}

std::string frame(const FieldSpec& s, bool round) {
    if (s.plain) return {};  // the printed form shows through
    double w, h;
    boxSize(s, w, h);
    if (round) {  // circle for radio buttons (4 Bezier arcs)
        double r = std::min(w, h) / 2 - 0.5, cx = w / 2, cy = h / 2, k = r * 0.5523;
        auto P = [&](double x, double y) { return num(cx + x) + " " + num(cy + y) + " "; };
        return "1 g 0.4 G 1 w " + P(r, 0) + "m " + P(r, k) + P(k, r) + P(0, r) + "c " + P(-k, r) + P(-r, k) + P(-r, 0) + "c " +
               P(-r, -k) + P(-k, -r) + P(0, -r) + "c " + P(k, -r) + P(r, -k) + P(r, 0) + "c b\n";
    }
    return "1 g 0.4 G 1 w 0.5 0.5 " + num(w - 1) + " " + num(h - 1) + " re b\n";
}

QPDFObjectHandle mk(const FieldSpec& s, const char* caption) {
    std::string m = s.plain ? "<<" : "<< /BC [0.4 0.4 0.4] /BG [1 1 1]";
    if (s.rotation % 360) m += " /R " + std::to_string(((s.rotation % 360) + 360) % 360);
    if (caption) m += std::string(" /CA (") + caption + ")";
    return QPDFObjectHandle::parse(m + " >>");
}

std::string nameToken(const QString& s) {
    std::string out = "/";
    for (unsigned char c : utf8(s.isEmpty() ? QStringLiteral("Yes") : s)) {
        if (c > 32 && c < 127 && !std::strchr("()<>[]{}/%#", c)) out += char(c);
        else {
            char b[4];
            std::snprintf(b, sizeof b, "#%02X", c);
            out += b;
        }
    }
    return out;
}

bool isLatin1(const QString& s) {
    for (QChar c : s)
        if (c.unicode() > 0xFF) return false;
    return true;
}

}  // namespace

Result addField(const QByteArray& in, const QByteArray& password, const FieldSpec& s) {
    return guarded([&](Result& r) {
        auto pdf = openPdf(in, password);
        auto pages = QPDFPageDocumentHelper(*pdf).getAllPages();
        if (s.page < 0 || s.page >= int(pages.size())) throw std::runtime_error("Invalid page");
        QPDFObjectHandle pageObj = pages[size_t(s.page)].getObjectHandle();
        QPDFObjectHandle af = ensureAcroForm(*pdf);
        QPDFObjectHandle fields = af.getKey("/Fields");

        const QRectF& rc = s.rect;
        auto widget = QPDFObjectHandle::newDictionary();
        widget.replaceKey("/Type", QPDFObjectHandle::newName("/Annot"));
        widget.replaceKey("/Subtype", QPDFObjectHandle::newName("/Widget"));
        widget.replaceKey("/Rect", QPDFObjectHandle::parse("[" + num(rc.left()) + " " + num(rc.top()) + " " + num(rc.right()) + " " +
                                                             num(rc.bottom()) + "]"));
        widget.replaceKey("/F", QPDFObjectHandle::newInteger(4));  // print
        widget.replaceKey("/P", pageObj);
        widget.replaceKey("/BS", QPDFObjectHandle::parse(s.plain ? "<< /W 0 /S /S >>" : "<< /W 1 /S /S >>"));
        if (!s.tooltip.isEmpty()) widget.replaceKey("/TU", text(s.tooltip));

        int ff = (s.readOnly ? kFfReadOnly : 0) | (s.required ? kFfRequired : 0);
        double w, h;
        boxSize(s, w, h);
        const std::string fs = s.fontSize > 0 ? num(s.fontSize) : "0";
        QPDFObjectHandle field = widget;  // a field with a single widget is one merged dictionary
        bool isTopLevel = true;
        bool needAppearances = false;

        switch (s.kind) {
        case FieldKind::Text:
        case FieldKind::ComboBox:
        case FieldKind::ListBox: {
            const bool isText = s.kind == FieldKind::Text;
            widget.replaceKey("/FT", QPDFObjectHandle::newName(isText ? "/Tx" : "/Ch"));
            widget.replaceKey("/DA", QPDFObjectHandle::newString("/Helv " + fs + " Tf 0 g"));
            widget.replaceKey("/MK", mk(s, nullptr));
            if (s.alignment) widget.replaceKey("/Q", QPDFObjectHandle::newInteger(s.alignment));
            if (isText) {
                if (s.multiline) ff |= kFfMultiline;
                if (s.maxLength > 0) widget.replaceKey("/MaxLen", QPDFObjectHandle::newInteger(s.maxLength));
            } else {
                if (s.kind == FieldKind::ComboBox) ff |= kFfCombo | (s.editable ? kFfEdit : 0);
                auto opt = QPDFObjectHandle::newArray();
                for (const QString& o : s.options) opt.appendItem(text(o));
                widget.replaceKey("/Opt", opt);
            }
            if (!s.value.isEmpty()) {
                widget.replaceKey("/V", text(s.value));
                widget.replaceKey("/DV", text(s.value));
            }
            // an empty, framed appearance; qpdf fills in the value where it can
            auto ap = QPDFObjectHandle::newDictionary();
            ap.replaceKey("/N", formXObject(*pdf, s, frame(s, false) + "/Tx BMC\nEMC\n", false));
            widget.replaceKey("/AP", ap);
            break;
        }
        case FieldKind::CheckBox: {
            const std::string on = nameToken(s.exportValue);
            widget.replaceKey("/FT", QPDFObjectHandle::newName("/Btn"));
            widget.replaceKey("/DA", QPDFObjectHandle::newString("/ZaDb 0 Tf 0 g"));
            widget.replaceKey("/MK", mk(s, "4"));
            const double size = s.fontSize > 0 ? s.fontSize : std::min(w, h) * 0.8;
            const std::string mark = "q BT 0 g /ZaDb " + num(size) + " Tf " + num((w - size * 0.846) / 2) + " " +
                                     num((h - size * 0.7) / 2 + size * 0.05) + " Td (4) Tj ET Q\n";
            auto n = QPDFObjectHandle::newDictionary();
            n.replaceKey(on, formXObject(*pdf, s, frame(s, false) + mark, true));
            n.replaceKey("/Off", formXObject(*pdf, s, frame(s, false), true));
            auto ap = QPDFObjectHandle::newDictionary();
            ap.replaceKey("/N", n);
            widget.replaceKey("/AP", ap);
            const bool checked = s.value == "1";
            widget.replaceKey("/V", QPDFObjectHandle::newName(checked ? on : "/Off"));
            widget.replaceKey("/AS", QPDFObjectHandle::newName(checked ? on : "/Off"));
            break;
        }
        case FieldKind::Radio: {
            // find an existing radio group with this name, or create one
            QPDFObjectHandle group;
            for (int i = 0; i < fields.getArrayNItems(); ++i) {
                QPDFObjectHandle f = fields.getArrayItem(i);
                if (f.isDictionary() && f.getKey("/T").isString() && f.getKey("/T").getUTF8Value() == utf8(s.name) &&
                    f.getKey("/Kids").isArray() && (f.getKey("/Ff").isInteger() ? f.getKey("/Ff").getIntValue() : 0) & kFfRadio) {
                    group = f;
                    break;
                }
            }
            if (!group.isInitialized()) {
                group = pdf->makeIndirectObject(QPDFObjectHandle::newDictionary());
                group.replaceKey("/FT", QPDFObjectHandle::newName("/Btn"));
                group.replaceKey("/T", text(s.name));
                group.replaceKey("/Ff", QPDFObjectHandle::newInteger(kFfRadio | kFfNoToggleToOff | ff));
                group.replaceKey("/Kids", QPDFObjectHandle::newArray());
                group.replaceKey("/V", QPDFObjectHandle::newName("/Off"));
                group.replaceKey("/DA", QPDFObjectHandle::newString("/ZaDb 0 Tf 0 g"));
                if (!s.tooltip.isEmpty()) group.replaceKey("/TU", text(s.tooltip));
                fields.appendItem(group);
            }
            QString ev = s.exportValue;
            if (ev.isEmpty()) ev = QStringLiteral("Choice%1").arg(group.getKey("/Kids").getArrayNItems() + 1);
            const std::string on = nameToken(ev);
            widget.replaceKey("/MK", mk(s, "l"));
            widget.replaceKey("/DA", QPDFObjectHandle::newString("/ZaDb 0 Tf 0 g"));
            const double d = std::min(w, h) * 0.45;
            const std::string dot = "q BT 0 g /ZaDb " + num(d) + " Tf " + num((w - d * 0.791) / 2) + " " + num((h - d * 0.71) / 2) +
                                    " Td (l) Tj ET Q\n";
            auto n = QPDFObjectHandle::newDictionary();
            n.replaceKey(on, formXObject(*pdf, s, frame(s, true) + dot, true));
            n.replaceKey("/Off", formXObject(*pdf, s, frame(s, true), true));
            auto ap = QPDFObjectHandle::newDictionary();
            ap.replaceKey("/N", n);
            widget.replaceKey("/AP", ap);
            widget.replaceKey("/Parent", group);
            const bool checked = s.value == "1";
            widget.replaceKey("/AS", QPDFObjectHandle::newName(checked ? on : "/Off"));
            if (checked) {  // only one button of the group can be on
                group.replaceKey("/V", QPDFObjectHandle::newName(on));
                QPDFObjectHandle kids = group.getKey("/Kids");
                for (int i = 0; i < kids.getArrayNItems(); ++i) kids.getArrayItem(i).replaceKey("/AS", QPDFObjectHandle::newName("/Off"));
            }
            isTopLevel = false;  // the widget is a kid, not a top-level field
            QPDFObjectHandle wref = pdf->makeIndirectObject(widget);
            group.getKey("/Kids").appendItem(wref);
            widget = wref;
            break;
        }
        }
        if (isTopLevel) {
            field.replaceKey("/T", text(s.name));
            if (ff) field.replaceKey("/Ff", QPDFObjectHandle::newInteger(ff));
            widget = pdf->makeIndirectObject(field);
            fields.appendItem(widget);
        }
        QPDFObjectHandle annots = pageObj.getKey("/Annots");
        if (!annots.isArray()) {
            annots = QPDFObjectHandle::newArray();
            pageObj.replaceKey("/Annots", annots);
        }
        annots.appendItem(widget);

        if ((s.kind == FieldKind::Text || s.kind == FieldKind::ComboBox || s.kind == FieldKind::ListBox) && !s.value.isEmpty()) {
            if (isLatin1(s.value)) {
                QPDFFormFieldObjectHelper ffh(widget);
                QPDFAnnotationObjectHelper aoh(widget);
                ffh.generateAppearance(aoh);
            } else {
                needAppearances = true;  // let the viewer draw text qpdf cannot encode (e.g. Hebrew)
            }
        }
        if (needAppearances) af.replaceKey("/NeedAppearances", QPDFObjectHandle::newBool(true));

        QPDFWriter wr(*pdf);
        wr.setOutputMemory();
        r.data = writeOut(wr);
        collectWarnings(*pdf, r);
    });
}

static FieldKind kindOf(QPDFFormFieldObjectHelper& f) {
    const std::string ft = f.getFieldType();
    const int flags = f.getFlags();
    if (ft == "/Btn") return (flags & kFfRadio) ? FieldKind::Radio : FieldKind::CheckBox;
    if (ft == "/Ch") return (flags & kFfCombo) ? FieldKind::ComboBox : FieldKind::ListBox;
    return FieldKind::Text;
}

static QRectF rectOf(QPDFObjectHandle annot) {
    QPDFObjectHandle a = annot.getKey("/Rect");
    if (!a.isArray() || a.getArrayNItems() != 4) return {};
    double v[4];
    for (int i = 0; i < 4; ++i) {
        QPDFObjectHandle n = a.getArrayItem(i);
        v[i] = n.isNumber() ? n.getNumericValue() : 0;
    }
    return QRectF(QPointF(std::min(v[0], v[2]), std::min(v[1], v[3])), QPointF(std::max(v[0], v[2]), std::max(v[1], v[3])));
}

QVector<FieldInfo> listFields(const QByteArray& in, const QByteArray& password) {
    QVector<FieldInfo> out;
    try {
        auto pdf = openPdf(in, password);
        QPDFAcroFormDocumentHelper afdh(*pdf);
        auto pages = QPDFPageDocumentHelper(*pdf).getAllPages();
        for (size_t p = 0; p < pages.size(); ++p) {
            for (auto& w : afdh.getWidgetAnnotationsForPage(pages[p])) {
                QPDFFormFieldObjectHelper f = afdh.getFieldForAnnotation(w);
                out.push_back({QString::fromStdString(f.getFullyQualifiedName()), kindOf(f), int(p), rectOf(w.getObjectHandle())});
            }
        }
    } catch (const std::exception&) {
    }
    return out;
}

Result removeFieldAt(const QByteArray& in, const QByteArray& password, int page, QPointF pt, QString* removedName) {
    return guarded([&](Result& r) {
        auto pdf = openPdf(in, password);
        QPDFAcroFormDocumentHelper afdh(*pdf);
        auto pages = QPDFPageDocumentHelper(*pdf).getAllPages();
        if (page < 0 || page >= int(pages.size())) throw std::runtime_error("Invalid page");
        QPDFObjectHandle hit;
        for (auto& w : afdh.getWidgetAnnotationsForPage(pages[size_t(page)]))
            if (rectOf(w.getObjectHandle()).contains(pt)) hit = w.getObjectHandle();  // topmost wins
        if (!hit.isInitialized()) throw std::runtime_error("There is no form field here.");
        QPDFFormFieldObjectHelper field = afdh.getFieldForAnnotation(QPDFAnnotationObjectHelper(hit));
        if (removedName) *removedName = QString::fromStdString(field.getFullyQualifiedName());

        // remove the widget from the page
        QPDFObjectHandle pageObj = pages[size_t(page)].getObjectHandle();
        QPDFObjectHandle annots = pageObj.getKey("/Annots");
        if (annots.isArray())
            for (int i = annots.getArrayNItems() - 1; i >= 0; --i)
                if (annots.getArrayItem(i).isSameObjectAs(hit)) annots.eraseItem(i);
        // remove it from its parent's kids, and drop fields that become empty
        QPDFObjectHandle node = hit;
        for (;;) {
            QPDFObjectHandle parent = node.getKey("/Parent");
            QPDFObjectHandle list = parent.isDictionary() ? parent.getKey("/Kids") : pdf->getRoot().getKey("/AcroForm").getKey("/Fields");
            if (list.isArray())
                for (int i = list.getArrayNItems() - 1; i >= 0; --i)
                    if (list.getArrayItem(i).isSameObjectAs(node)) list.eraseItem(i);
            if (!parent.isDictionary() || (list.isArray() && list.getArrayNItems() > 0)) break;
            node = parent;
        }
        QPDFWriter wr(*pdf);
        wr.setOutputMemory();
        r.data = writeOut(wr);
        collectWarnings(*pdf, r);
    });
}

QByteArray uniqueFontNames(const QByteArray& in) {
    try {
        auto pdf = openPdf(in, {});
        std::string tag;
        for (int i = 0; i < 6; ++i) tag += char('A' + QRandomGenerator::global()->bounded(26));
        auto retag = [&](QPDFObjectHandle dict, const char* key) {
            QPDFObjectHandle n = dict.getKey(key);
            if (!n.isName()) return;
            std::string name = n.getName().substr(1);
            if (name.size() > 7 && name[6] == '+') name = name.substr(7);
            dict.replaceKey(key, QPDFObjectHandle::newName("/" + tag + "+" + name));
        };
        for (QPDFObjectHandle o : pdf->getAllObjects()) {
            if (!o.isDictionary()) continue;
            QPDFObjectHandle type = o.getKey("/Type");
            if (type.isName() && type.getName() == "/Font") retag(o, "/BaseFont");
            else if (type.isName() && type.getName() == "/FontDescriptor") retag(o, "/FontName");
        }
        QPDFWriter w(*pdf);
        w.setOutputMemory();
        QByteArray out = writeOut(w);
        return out.isEmpty() ? in : out;
    } catch (const std::exception&) {
        return in;
    }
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
