#include "core/PdfA.h"

#include "core/PdfDocument.h"
#include "core/TrueType.h"

#include <QColorSpace>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <QTimeZone>

#include <qpdf/Buffer.hh>
#include <qpdf/QPDF.hh>
#include <qpdf/QPDFObjectHandle.hh>
#include <qpdf/QPDFPageDocumentHelper.hh>
#include <qpdf/QPDFPageObjectHelper.hh>
#include <qpdf/QPDFWriter.hh>

#include <functional>
#include <memory>

namespace yeria::pdfa {

static QString tr(const char* s) { return QCoreApplication::translate("yeria::pdfa", s); }

namespace {

using qpdftools::Result;
using OH = QPDFObjectHandle;

std::unique_ptr<QPDF> openPdf(const QByteArray& in, const QByteArray& password) {
    auto pdf = std::make_unique<QPDF>();
    pdf->setSuppressWarnings(true);
    pdf->setAttemptRecovery(true);
    pdf->processMemoryFile("document.pdf", in.constData(), size_t(in.size()), password.isEmpty() ? nullptr : password.constData());
    return pdf;
}

QString nameOf(OH o) { return o.isName() ? QString::fromStdString(o.getName()).mid(1) : QString(); }
QString strOf(OH o) { return o.isString() ? QString::fromStdString(o.getUTF8Value()) : QString(); }
OH ustr(const QString& s) { return OH::newUnicodeString(s.toUtf8().toStdString()); }
OH name(const QString& s) { return OH::newName(("/" + s).toStdString()); }
QString key(OH o) { return o.isIndirect() ? QString::fromStdString(o.getObjGen().unparse()) : QString(); }

QByteArray streamData(OH s) {
    try {
        auto b = s.getStreamData(qpdf_dl_generalized);
        return QByteArray(reinterpret_cast<const char*>(b->getBuffer()), qsizetype(b->getSize()));
    } catch (const std::exception&) {
        return {};
    }
}

QString subsetTag() {
    QString t;
    for (int i = 0; i < 6; ++i) t += QChar('A' + QRandomGenerator::global()->bounded(26));
    return t;
}

// ------------------------------------------------------------------ Windows fonts
struct InstalledFont {
    QString family;  // normalized: lower case, no spaces
    bool bold = false, italic = false;
    QString path;
};

QString normalized(QString s) {
    s = s.toLower();
    s.remove(QRegularExpression(QStringLiteral("[^a-z0-9]")));
    return s;
}

const QVector<InstalledFont>& installedFonts() {
    static const QVector<InstalledFont> list = [] {
        QVector<InstalledFont> out;
        const QString winFonts = QDir(qEnvironmentVariable("WINDIR", QStringLiteral("C:/Windows"))).filePath(QStringLiteral("Fonts"));
        for (const char* root : {"HKEY_LOCAL_MACHINE", "HKEY_CURRENT_USER"}) {
            QSettings reg(QStringLiteral("%1\\SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Fonts").arg(QLatin1String(root)), QSettings::NativeFormat);
            for (const QString& k : reg.allKeys()) {
                QString file = reg.value(k).toString();
                if (!file.endsWith(QLatin1String(".ttf"), Qt::CaseInsensitive)) continue;  // TrueType outlines, one font per file
                if (QFileInfo(file).isRelative()) file = QDir(winFonts).filePath(file);
                QString n = k;
                n.remove(QRegularExpression(QStringLiteral("\\s*\\((TrueType|OpenType)\\)\\s*$")));
                InstalledFont f;
                f.bold = n.contains(QLatin1String("Bold"));
                f.italic = n.contains(QLatin1String("Italic")) || n.contains(QLatin1String("Oblique"));
                n.remove(QRegularExpression(QStringLiteral("\\b(Bold|Italic|Oblique|Regular)\\b")));
                f.family = normalized(n);
                f.path = file;
                out.push_back(f);
            }
        }
        return out;
    }();
    return list;
}

// "ABCDEF+TimesNewRomanPS-BoldItalicMT" -> Times New Roman Bold Italic
QString findFont(const QString& baseFont, bool* exactStyle) {
    QString n = baseFont;
    if (n.size() > 7 && n[6] == '+') n = n.mid(7);
    const QString lower = n.toLower();
    const bool bold = lower.contains(QLatin1String("bold")) || lower.contains(QLatin1String("black")) || lower.contains(QLatin1String("heavy"));
    const bool italic = lower.contains(QLatin1String("italic")) || lower.contains(QLatin1String("oblique"));
    QString fam = n.section(',', 0, 0).section('-', 0, 0);
    fam.remove(QRegularExpression(QStringLiteral("(PSMT|PS|MT)$")));
    QString f = normalized(fam);
    static const QHash<QString, QString> alias{{QStringLiteral("helvetica"), QStringLiteral("arial")},
                                               {QStringLiteral("times"), QStringLiteral("timesnewroman")},
                                               {QStringLiteral("timesroman"), QStringLiteral("timesnewroman")},
                                               {QStringLiteral("courier"), QStringLiteral("couriernew")},
                                               {QStringLiteral("symbol"), QStringLiteral("symbol")}};
    f = alias.value(f, f);
    const InstalledFont* any = nullptr;
    for (const InstalledFont& i : installedFonts()) {
        if (i.family != f) continue;
        if (i.bold == bold && i.italic == italic) {
            if (exactStyle) *exactStyle = true;
            return i.path;
        }
        if (!any || (!i.bold && !i.italic)) any = &i;
    }
    if (exactStyle) *exactStyle = false;
    return any ? any->path : QString();
}

// ------------------------------------------------------------------ encodings
uint winAnsi(int code) {
    static const ushort high[32] = {0x20AC, 0, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0, 0x017D, 0,
                                    0, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0, 0x017E, 0x0178};
    if (code >= 0x80 && code < 0xA0) return high[code - 0x80];
    return uint(code);
}

uint glyphNameToUnicode(const QString& n) {
    static const QHash<QString, uint> names{
        {"space", 0x20}, {"exclam", 0x21}, {"quotedbl", 0x22}, {"numbersign", 0x23}, {"dollar", 0x24}, {"percent", 0x25}, {"ampersand", 0x26},
        {"quotesingle", 0x27}, {"parenleft", 0x28}, {"parenright", 0x29}, {"asterisk", 0x2A}, {"plus", 0x2B}, {"comma", 0x2C}, {"hyphen", 0x2D},
        {"period", 0x2E}, {"slash", 0x2F}, {"zero", 0x30}, {"one", 0x31}, {"two", 0x32}, {"three", 0x33}, {"four", 0x34}, {"five", 0x35},
        {"six", 0x36}, {"seven", 0x37}, {"eight", 0x38}, {"nine", 0x39}, {"colon", 0x3A}, {"semicolon", 0x3B}, {"less", 0x3C}, {"equal", 0x3D},
        {"greater", 0x3E}, {"question", 0x3F}, {"at", 0x40}, {"bracketleft", 0x5B}, {"backslash", 0x5C}, {"bracketright", 0x5D},
        {"asciicircum", 0x5E}, {"underscore", 0x5F}, {"grave", 0x60}, {"braceleft", 0x7B}, {"bar", 0x7C}, {"braceright", 0x7D},
        {"asciitilde", 0x7E}, {"bullet", 0x2022}, {"endash", 0x2013}, {"emdash", 0x2014}, {"quoteleft", 0x2018}, {"quoteright", 0x2019},
        {"quotedblleft", 0x201C}, {"quotedblright", 0x201D}, {"ellipsis", 0x2026}, {"Euro", 0x20AC}, {"copyright", 0xA9}, {"registered", 0xAE},
        {"trademark", 0x2122}, {"degree", 0xB0}, {"section", 0xA7}, {"paragraph", 0xB6}, {"nbspace", 0xA0}, {"minus", 0x2212},
        // the rest of Windows-1252
        {"quotesinglbase", 0x201A}, {"florin", 0x192}, {"quotedblbase", 0x201E}, {"dagger", 0x2020}, {"daggerdbl", 0x2021},
        {"circumflex", 0x2C6}, {"perthousand", 0x2030}, {"Scaron", 0x160}, {"guilsinglleft", 0x2039}, {"OE", 0x152}, {"Zcaron", 0x17D},
        {"tilde", 0x2DC}, {"ilde", 0x2DC}, {"scaron", 0x161}, {"guilsinglright", 0x203A}, {"oe", 0x153}, {"zcaron", 0x17E},
        {"Ydieresis", 0x178}, {"exclamdown", 0xA1}, {"cent", 0xA2}, {"sterling", 0xA3}, {"currency", 0xA4},
        {"yen", 0xA5}, {"brokenbar", 0xA6}, {"dieresis", 0xA8}, {"ordfeminine", 0xAA}, {"guillemotleft", 0xAB}, {"logicalnot", 0xAC},
        {"sfthyphen", 0xAD}, {"macron", 0xAF}, {"plusminus", 0xB1}, {"twosuperior", 0xB2}, {"threesuperior", 0xB3}, {"acute", 0xB4},
        {"mu", 0xB5}, {"periodcentered", 0xB7}, {"middot", 0xB7}, {"cedilla", 0xB8}, {"onesuperior", 0xB9}, {"ordmasculine", 0xBA},
        {"guillemotright", 0xBB}, {"onequarter", 0xBC}, {"onehalf", 0xBD}, {"threequarters", 0xBE}, {"questiondown", 0xBF},
        {"multiply", 0xD7}, {"divide", 0xF7}, {"germandbls", 0xDF}, {"AE", 0xC6}, {"ae", 0xE6}, {"Eth", 0xD0}, {"eth", 0xF0},
        {"Thorn", 0xDE}, {"thorn", 0xFE}, {"Oslash", 0xD8}, {"oslash", 0xF8}, {"dotlessi", 0x131}, {"fi", 0xFB01}, {"fl", 0xFB02},
        {"Lslash", 0x141}, {"lslash", 0x142}, {"ring", 0x2DA}, {"caron", 0x2C7}, {"breve", 0x2D8}, {"dotaccent", 0x2D9},
        {"ogonek", 0x2DB}, {"hungarumlaut", 0x2DD}, {"fraction", 0x2044},
        // Hebrew (Windows-1255 and the Adobe glyph list)
        {"afii57636", 0x20AA}, {"sheqel", 0x20AA}, {"afii57799", 0x5B0}, {"afii57801", 0x5B1}, {"afii57800", 0x5B2}, {"afii57802", 0x5B3},
        {"afii57793", 0x5B4}, {"afii57794", 0x5B5}, {"afii57795", 0x5B6}, {"afii57798", 0x5B7}, {"afii57797", 0x5B8}, {"afii57806", 0x5B9},
        {"afii57796", 0x5BB}, {"afii57807", 0x5BC}, {"afii57839", 0x5BD}, {"afii57645", 0x5BE}, {"afii57841", 0x5BF}, {"afii57842", 0x5C0},
        {"afii57804", 0x5C1}, {"afii57803", 0x5C2}, {"afii57658", 0x5C3}, {"afii57716", 0x5F0}, {"afii57717", 0x5F1}, {"afii57718", 0x5F2},
        {"gereshhebrew", 0x5F3}, {"gershayimhebrew", 0x5F4}, {"afii299", 0x200E}, {"afii300", 0x200F}, {"afii301", 0x200D},
        {"afii61664", 0x200C}};
    if (n.size() == 1) return n[0].unicode();
    {  // the accented Latin letters, À (0xC0) to ÿ (0xFF), and the Hebrew letters, afii57664 (א) to afii57690 (ת)
        static const char* const accented[] = {
            "Agrave", "Aacute", "Acircumflex", "Atilde", "Adieresis", "Aring", nullptr, "Ccedilla", "Egrave", "Eacute", "Ecircumflex",
            "Edieresis", "Igrave", "Iacute", "Icircumflex", "Idieresis", nullptr, "Ntilde", "Ograve", "Oacute", "Ocircumflex", "Otilde",
            "Odieresis", nullptr, nullptr, "Ugrave", "Uacute", "Ucircumflex", "Udieresis", "Yacute"};
        for (int i = 0; i < int(sizeof accented / sizeof *accented); ++i) {
            if (!accented[i]) continue;
            if (n == QLatin1String(accented[i])) return 0xC0 + uint(i);
            QString lower = QString::fromLatin1(accented[i]);
            lower[0] = lower[0].toLower();
            if (n == lower) return 0xE0 + uint(i);
        }
        if (n == QLatin1String("ydieresis")) return 0xFF;
        if (n.startsWith(QLatin1String("afii576"))) {
            const int v = n.mid(4).toInt();
            if (v >= 57664 && v <= 57690) return 0x5D0 + uint(v - 57664);
        }
    }
    if (n.startsWith(QLatin1String("uni")) && n.size() >= 7) return n.mid(3, 4).toUInt(nullptr, 16);
    if (n.startsWith('u') && n.size() >= 5 && n.size() <= 7) {
        bool ok = false;
        const uint v = n.mid(1).toUInt(&ok, 16);
        if (ok) return v;
    }
    return names.value(n, 0);
}

// "<0003> <0020>" bfchar and "<0004> <0010> <0041>" bfrange entries of a ToUnicode map
QHash<uint, uint> parseToUnicode(const QByteArray& cmap) {
    QHash<uint, uint> out;
    const QString s = QString::fromLatin1(cmap);
    static const QRegularExpression block(QStringLiteral("begin(bfchar|bfrange)(.*?)end\\1"), QRegularExpression::DotMatchesEverythingOption);
    static const QRegularExpression hex(QStringLiteral("<([0-9A-Fa-f]+)>"));
    auto it = block.globalMatch(s);
    while (it.hasNext()) {
        const auto m = it.next();
        QVector<uint> v;
        QVector<int> lens;
        auto h = hex.globalMatch(m.captured(2));
        while (h.hasNext()) {
            const auto hm = h.next();
            const QString x = hm.captured(1);
            // a destination of several UTF-16 units: the first one is enough here
            v << (x.size() > 4 ? x.left(4) : x).toUInt(nullptr, 16);
            lens << int(x.size());
        }
        if (m.captured(1) == QLatin1String("bfchar")) {
            for (int i = 0; i + 1 < v.size(); i += 2) out.insert(v[i], v[i + 1]);
        } else {
            for (int i = 0; i + 2 < v.size(); i += 3)
                for (uint c = v[i]; c <= v[i + 1] && c - v[i] < 65536; ++c) out.insert(c, v[i + 2] + (c - v[i]));
        }
    }
    return out;
}

// DeviceCMYK itself, or a space built on it (Indexed, Separation, DeviceN)
bool isCmyk(OH cs, int depth = 0) {
    if (depth > 4) return false;
    if (nameOf(cs) == QLatin1String("DeviceCMYK") || nameOf(cs) == QLatin1String("CMYK")) return true;
    if (!cs.isArray() || cs.getArrayNItems() < 2) return false;
    const QString kind = nameOf(cs.getArrayItem(0));
    if (kind == QLatin1String("Indexed") || kind == QLatin1String("I")) return isCmyk(cs.getArrayItem(1), depth + 1);
    if ((kind == QLatin1String("Separation") || kind == QLatin1String("DeviceN")) && cs.getArrayNItems() >= 3) return isCmyk(cs.getArrayItem(2), depth + 1);
    return false;
}

// ------------------------------------------------------------------ the conversion
class Converter {
public:
    Converter(QPDF& pdf, Report& report) : m_pdf(pdf), m_report(report) {}
    // the strings of this class are in the context lupdate gives them
    static QString tr(const char* s) { return QCoreApplication::translate("yeria::pdfa::Converter", s); }
    void run();

private:
    void cleanCatalog();
    void cleanActions();
    void cleanAnnotations();
    void visitResources(OH res, const QByteArray& content);
    void scanContent(const QByteArray& content);
    void fixFont(OH font);
    bool embedSimple(OH font, const QString& base);
    bool embedCid(OH font, OH desc, const QString& base);
    bool embedDingbats(OH font);
    bool refused(const ttf::Font& font);  // its maker does not allow it
    QString fontProblem(const QString& base) const;
    QString m_refusedFont;
    OH fontFileStream(const QByteArray& data);
    OH descriptor(OH existing, const ttf::Font& f, const QString& fontName, bool symbolic, bool italic, OH file);
    void addOutputIntent();
    void addDefaultCmyk();
    void writeMetadata();
    void change(const QString& s) {
        if (!m_report.changes.contains(s)) m_report.changes << s;
    }
    void problem(const QString& s) {
        if (!m_report.problems.contains(s)) m_report.problems << s;
    }

    QPDF& m_pdf;
    Report& m_report;
    QSet<QString> m_seen;      // resources, fonts and streams already done
    QVector<OH> m_resources;   // every resource dictionary (for DefaultCMYK)
    QVector<OH> m_cmykShadings;  // shadings in DeviceCMYK (DefaultCMYK does not reach into patterns)
    bool m_cmyk = false;
    QStringList m_embedded;
};

void Converter::run() {
    cleanCatalog();
    cleanActions();
    cleanAnnotations();
    for (auto& page : QPDFPageDocumentHelper(m_pdf).getAllPages()) {
        OH po = page.getObjectHandle();
        QByteArray content;
        for (auto& s : page.getPageContents()) content += streamData(s) + '\n';
        OH res = page.getAttribute("/Resources", true);
        if (!res.isDictionary()) {
            res = OH::newDictionary();
            po.replaceKey("/Resources", res);
        }
        visitResources(res, content);
        // transparency group colour space
        OH group = po.getKey("/Group");
        if (group.isDictionary() && nameOf(group.getKey("/CS")) == QLatin1String("DeviceCMYK")) m_cmyk = true;
        // annotation appearances
        OH annots = po.getKey("/Annots");
        if (annots.isArray())
            for (int i = 0; i < annots.getArrayNItems(); ++i) {
                OH ap = annots.getArrayItem(i).getKey("/AP");
                if (!ap.isDictionary()) continue;
                OH n = ap.getKey("/N");
                QVector<OH> streams;
                if (n.isStream()) streams << n;
                else if (n.isDictionary())
                    for (auto& k : n.getKeys())
                        if (n.getKey(k).isStream()) streams << n.getKey(k);
                for (OH s : streams) {
                    if (!s.getDict().getKey("/Resources").isDictionary()) s.getDict().replaceKey("/Resources", OH::newDictionary());
                    visitResources(s.getDict().getKey("/Resources"), streamData(s));
                }
            }
    }
    m_embedded.removeDuplicates();
    if (!m_embedded.isEmpty()) change(tr("Fonts embedded: %1").arg(m_embedded.join(QStringLiteral(", "))));
    addOutputIntent();
    if (m_cmyk) addDefaultCmyk();
    writeMetadata();
}

void Converter::cleanCatalog() {
    OH root = m_pdf.getRoot();
    if (root.hasKey("/AA")) {
        root.removeKey("/AA");
        change(tr("Automatic actions removed"));
    }
    OH open = root.getKey("/OpenAction");
    if (open.isDictionary() && nameOf(open.getKey("/S")) != QLatin1String("GoTo")) {
        root.removeKey("/OpenAction");
        change(tr("JavaScript removed"));
    }
    OH names = root.getKey("/Names");
    if (names.isDictionary()) {
        if (names.hasKey("/JavaScript")) {
            names.removeKey("/JavaScript");
            change(tr("JavaScript removed"));
        }
        if (names.hasKey("/EmbeddedFiles")) {
            names.removeKey("/EmbeddedFiles");
            change(tr("Attached files removed (an archive keeps only the document itself)"));
        }
    }
    if (root.hasKey("/AF")) root.removeKey("/AF");
    OH af = root.getKey("/AcroForm");
    if (af.isDictionary()) {
        if (af.hasKey("/XFA")) {
            af.removeKey("/XFA");
            change(tr("XFA form data removed (the form fields stay)"));
        }
        if (af.hasKey("/NeedAppearances")) af.removeKey("/NeedAppearances");
        // the signatures cannot stay valid in a rewritten file (PDF/A wants a signature to cover
        // the whole file): the signature fields become empty, their drawing stays on the page
        bool unsigned_ = false;
        std::function<void(OH)> walk = [&](OH field) {
            if (!field.isDictionary()) return;
            if (nameOf(field.getKey("/FT")) == QLatin1String("Sig") && field.hasKey("/V")) {
                field.removeKey("/V");
                unsigned_ = true;
            }
            OH kids = field.getKey("/Kids");
            if (kids.isArray())
                for (int i = 0; i < kids.getArrayNItems(); ++i) walk(kids.getArrayItem(i));
        };
        OH fields = af.getKey("/Fields");
        if (fields.isArray())
            for (int i = 0; i < fields.getArrayNItems(); ++i) walk(fields.getArrayItem(i));
        if (unsigned_) {
            if (af.hasKey("/SigFlags")) af.removeKey("/SigFlags");
            if (root.hasKey("/Perms")) root.removeKey("/Perms");
        }
    }
    // optional content: every configuration needs a name, no automatic states
    OH oc = root.getKey("/OCProperties");
    if (oc.isDictionary()) {
        QVector<OH> configs;
        if (oc.getKey("/D").isDictionary()) configs << oc.getKey("/D");
        OH more = oc.getKey("/Configs");
        if (more.isArray())
            for (int i = 0; i < more.getArrayNItems(); ++i) configs << more.getArrayItem(i);
        int n = 0;
        for (OH c : configs) {
            if (!c.isDictionary()) continue;
            if (!c.getKey("/Name").isString()) c.replaceKey("/Name", ustr(tr("Layers %1").arg(++n)));
            if (c.hasKey("/AS")) c.removeKey("/AS");
        }
    }
    OH info = m_pdf.getTrailer().getKey("/Info");
    if (info.isDictionary() && info.hasKey("/Trapped") && nameOf(info.getKey("/Trapped")) != QLatin1String("True") &&
        nameOf(info.getKey("/Trapped")) != QLatin1String("False"))
        info.removeKey("/Trapped");
}

void Converter::cleanActions() {
    static const QSet<QString> banned{"JavaScript", "Launch", "Sound", "Movie", "ResetForm", "ImportData", "Hide", "SetOCGState", "Rendition", "Trans", "GoTo3DView"};
    for (OH o : m_pdf.getAllObjects()) {
        if (!o.isDictionary()) continue;
        if (o.hasKey("/AA")) {
            o.removeKey("/AA");
            change(tr("Automatic actions removed"));
        }
        OH a = o.getKey("/A");
        if (a.isDictionary() && banned.contains(nameOf(a.getKey("/S")))) {
            const QString what = nameOf(a.getKey("/S"));
            o.removeKey("/A");
            change(what == QLatin1String("JavaScript") ? tr("JavaScript removed") : tr("Actions that run programs or media removed"));
        }
        // PostScript and alternate images
        if (o.isStream()) {
            OH d = o.getDict();
            const QString sub = nameOf(d.getKey("/Subtype"));
            if (sub == QLatin1String("PS") || d.hasKey("/PS")) {
                if (d.hasKey("/PS")) d.removeKey("/PS");
                problem(tr("The document has PostScript code, which an archive cannot have."));
            }
        }
    }
}

void Converter::cleanAnnotations() {
    static const QSet<QString> banned{"Sound", "Movie", "Screen", "3D", "FileAttachment", "RichMedia", "TrapNet"};
    for (auto& page : QPDFPageDocumentHelper(m_pdf).getAllPages()) {
        OH po = page.getObjectHandle();
        OH annots = po.getKey("/Annots");
        if (!annots.isArray()) continue;
        OH kept = OH::newArray();
        for (int i = 0; i < annots.getArrayNItems(); ++i) {
            OH a = annots.getArrayItem(i);
            if (!a.isDictionary()) continue;
            const QString sub = nameOf(a.getKey("/Subtype"));
            if (banned.contains(sub)) {
                change(tr("Media, 3D and attachment comments removed"));
                continue;
            }
            const bool needsAp = sub != QLatin1String("Popup") && sub != QLatin1String("Link");
            OH ap = a.getKey("/AP");
            if (needsAp && !(ap.isDictionary() && (ap.getKey("/N").isStream() || ap.getKey("/N").isDictionary()))) {
                // without an appearance it cannot be shown the same way everywhere
                change(tr("Comments that have no drawing of their own removed"));
                continue;
            }
            if (ap.isDictionary()) {  // only the normal appearance
                if (ap.hasKey("/R")) ap.removeKey("/R");
                if (ap.hasKey("/D")) ap.removeKey("/D");
            }
            if (sub != QLatin1String("Popup")) {
                long long f = a.getKey("/F").isInteger() ? a.getKey("/F").getIntValue() : 0;
                const long long fixed = (f | 4) & ~(1LL | 2LL | 32LL | 256LL);
                if (fixed != f) a.replaceKey("/F", OH::newInteger(fixed));
            }
            kept.appendItem(a);
        }
        po.replaceKey("/Annots", kept);
    }
}

void Converter::scanContent(const QByteArray& content) {
    if (m_cmyk || content.isEmpty()) return;
    // the k/K operators (CMYK fill and stroke) and named DeviceCMYK
    static const QRegularExpression re(QStringLiteral("(?:^|\\s)(?:-?[\\d.]+\\s+){4}[kK](?=\\s|$)|/DeviceCMYK\\b|/CMYK\\b"));
    if (re.match(QString::fromLatin1(content)).hasMatch()) m_cmyk = true;
}

void Converter::visitResources(OH res, const QByteArray& content) {
    scanContent(content);
    if (!res.isDictionary()) return;
    const QString k = key(res);
    if (!k.isEmpty()) {
        if (m_seen.contains(k)) return;
        m_seen.insert(k);
    }
    m_resources << res;
    OH fonts = res.getKey("/Font");
    if (fonts.isDictionary())
        for (auto& fk : fonts.getKeys()) fixFont(fonts.getKey(fk));
    OH xo = res.getKey("/XObject");
    if (xo.isDictionary())
        for (auto& xk : xo.getKeys()) {
            OH x = xo.getKey(xk);
            if (!x.isStream()) continue;
            const QString xkey = key(x);
            if (!xkey.isEmpty() && m_seen.contains(xkey)) continue;
            if (!xkey.isEmpty()) m_seen.insert(xkey);
            OH d = x.getDict();
            const QString sub = nameOf(d.getKey("/Subtype"));
            if (d.hasKey("/OPI")) d.removeKey("/OPI");
            if (sub == QLatin1String("Image")) {
                if (d.getKey("/Interpolate").isBool() && d.getKey("/Interpolate").getBoolValue()) d.replaceKey("/Interpolate", OH::newBool(false));
                if (d.hasKey("/Alternates")) d.removeKey("/Alternates");
                OH cs = d.getKey("/ColorSpace");
                if (isCmyk(cs)) m_cmyk = true;
            } else if (sub == QLatin1String("Form")) {
                if (d.hasKey("/Subtype2")) d.removeKey("/Subtype2");
                OH fr = d.getKey("/Resources");
                if (!fr.isDictionary()) {
                    fr = OH::newDictionary();
                    d.replaceKey("/Resources", fr);
                }
                OH group = d.getKey("/Group");
                if (group.isDictionary() && nameOf(group.getKey("/CS")) == QLatin1String("DeviceCMYK")) m_cmyk = true;
                visitResources(fr, streamData(x));
            }
        }
    OH pat = res.getKey("/Pattern");
    if (pat.isDictionary())
        for (auto& pk : pat.getKeys()) {
            OH p = pat.getKey(pk);
            if (p.isStream() && p.getDict().getKey("/Resources").isDictionary()) visitResources(p.getDict().getKey("/Resources"), streamData(p));
            OH pd = p.isStream() ? p.getDict() : p;
            OH psh = pd.isDictionary() ? pd.getKey("/Shading") : OH();
            OH pshd = psh.isStream() ? psh.getDict() : psh;
            if (pshd.isDictionary() && isCmyk(pshd.getKey("/ColorSpace"))) {
                m_cmyk = true;
                m_cmykShadings << pshd;
            }
        }
    OH sh = res.getKey("/Shading");
    if (sh.isDictionary())
        for (auto& sk : sh.getKeys()) {
            OH s = sh.getKey(sk);
            OH sd = s.isStream() ? s.getDict() : s;
            if (sd.isDictionary() && isCmyk(sd.getKey("/ColorSpace"))) {
                m_cmyk = true;
                m_cmykShadings << sd;
            }
        }
    OH gs = res.getKey("/ExtGState");
    if (gs.isDictionary())
        for (auto& gk : gs.getKeys()) {
            OH g = gs.getKey(gk);
            if (!g.isDictionary()) continue;
            if (g.hasKey("/TR")) g.removeKey("/TR");
            if (g.hasKey("/TR2") && nameOf(g.getKey("/TR2")) != QLatin1String("Default")) g.replaceKey("/TR2", name(QStringLiteral("Default")));
            if (g.hasKey("/HTP")) g.removeKey("/HTP");
            if (g.hasKey("/HTO")) g.removeKey("/HTO");
            // overprint mode 1 is not allowed with the CMYK profile the archive copy gets
            if (g.getKey("/OPM").isInteger() && g.getKey("/OPM").getIntValue() == 1) g.replaceKey("/OPM", OH::newInteger(0));
        }
    OH cs = res.getKey("/ColorSpace");
    if (cs.isDictionary())
        for (auto& ck : cs.getKeys()) {
            OH c = cs.getKey(ck);
            // only when the content really paints with it (Qt names a CMYK space in every file)
            // (an inline image names it too: /CS /name)
            const QString esc = QRegularExpression::escape(QString::fromStdString(ck).mid(1));
            const QString used = QStringLiteral("/%1\\s+(?:cs|CS)\\b|/(?:CS|ColorSpace)\\s*/%1\\b").arg(esc);
            if (!QRegularExpression(used).match(QString::fromLatin1(content)).hasMatch()) continue;
            if (isCmyk(c)) m_cmyk = true;
        }
}

OH Converter::fontFileStream(const QByteArray& data) {
    OH s = OH::newStream(&m_pdf, data.toStdString());
    s.getDict().replaceKey("/Length1", OH::newInteger(data.size()));
    return s;
}

OH Converter::descriptor(OH existing, const ttf::Font& f, const QString& fontName, bool symbolic, bool italic, OH file) {
    OH d = existing.isDictionary() ? existing : m_pdf.makeIndirectObject(OH::newDictionary());
    const double s = 1000.0 / f.unitsPerEm;
    d.replaceKey("/Type", name(QStringLiteral("FontDescriptor")));
    d.replaceKey("/FontName", name(fontName));
    int flags = symbolic ? 4 : 32;
    if (f.fixedPitch) flags |= 1;
    if (italic || f.italicAngle != 0) flags |= 64;
    d.replaceKey("/Flags", OH::newInteger(flags));
    OH bbox = OH::newArray();
    for (int v : {f.xMin, f.yMin, f.xMax, f.yMax}) bbox.appendItem(OH::newInteger(qRound(v * s)));
    d.replaceKey("/FontBBox", bbox);
    d.replaceKey("/ItalicAngle", OH::newReal(f.italicAngle, 2));
    d.replaceKey("/Ascent", OH::newInteger(qRound(f.ascent * s)));
    d.replaceKey("/Descent", OH::newInteger(qRound(f.descent * s)));
    d.replaceKey("/CapHeight", OH::newInteger(qRound(f.capHeight * s)));
    if (!d.hasKey("/StemV")) d.replaceKey("/StemV", OH::newInteger(80));
    for (const char* k : {"/FontFile", "/FontFile3", "/CharSet", "/CIDSet"})
        if (d.hasKey(k)) d.removeKey(k);
    d.replaceKey("/FontFile2", file);
    return d;
}

// ZapfDingbats code -> Unicode (the Adobe list): mostly U+2701.., with a few exceptions
uint dingbat(int c) {
    switch (c) {
    case 0x20: return 0x20;
    case 0x25: return 0x260E;
    case 0x2A: return 0x261B;
    case 0x2B: return 0x261E;
    case 0x48: return 0x2605;
    case 0x6C: return 0x25CF;
    case 0x6E: return 0x25A0;
    case 0x73: return 0x25B2;
    case 0x74: return 0x25BC;
    case 0x75: return 0x25C6;
    case 0x77: return 0x25D7;
    default: break;
    }
    if (c > 0x20 && c < 0x7F) return uint(c) + 0x26E0;
    if (c >= 0xA1 && c <= 0xFE) {  // circled numbers and arrows
        if (c <= 0xA7) return 0x2761 + uint(c - 0xA1);
        if (c >= 0xAC && c <= 0xB5) return 0x2460 + uint(c - 0xAC);
        if (c >= 0xB6 && c <= 0xFE) return 0x2776 + uint(c - 0xB6);
    }
    return 0;
}

// The check marks, crosses and bullets of check boxes and radio buttons are ZapfDingbats, which
// Windows does not have; Segoe UI Symbol has the same signs, so it is embedded with a code -> sign
// table (an Encoding with Differences), which every reader understands.
bool Converter::refused(const ttf::Font& font) {
    if (font.right != FontRight::Forbidden) return false;
    m_refusedFont = font.familyName;
    return true;
}

QString Converter::fontProblem(const QString& base) const {
    if (!m_refusedFont.isEmpty()) return tr("The maker of the font \"%1\" does not allow putting it inside files.").arg(m_refusedFont);
    return tr("The font \"%1\" is not in the file and could not be added from Windows.").arg(base);
}

bool Converter::embedDingbats(OH font) {
    const QString path = findFont(QStringLiteral("Segoe UI Symbol"), nullptr);
    QFile file(path);
    if (path.isEmpty() || !file.open(QIODevice::ReadOnly)) return false;
    const ttf::Font tf = ttf::parse(file.readAll());
    if (!tf.valid || refused(tf)) return false;
    const int first = 32, last = 254;
    OH widths = OH::newArray(), diffs = OH::newArray();
    QSet<int> keep;
    diffs.appendItem(OH::newInteger(first));
    for (int c = first; c <= last; ++c) {
        const uint u = dingbat(c);
        const int g = u ? tf.glyphFor(u) : 0;
        if (g) keep.insert(g);
        widths.appendItem(OH::newInteger(g ? tf.width1000(g) : 0));
        diffs.appendItem(name(g ? (u == 0x20 ? QStringLiteral("space") : QStringLiteral("uni%1").arg(u, 4, 16, QLatin1Char('0')).toUpper().replace(QLatin1String("UNI"), QLatin1String("uni")))
                                : QStringLiteral(".notdef")));
    }
    const QString fontName = subsetTag() + '+' + (tf.postScriptName.isEmpty() ? QStringLiteral("SegoeUISymbol") : tf.postScriptName);
    OH ff = fontFileStream(ttf::subset(tf, keep, tf.right == FontRight::Free));
    OH enc = OH::newDictionary();
    enc.replaceKey("/Type", name(QStringLiteral("Encoding")));
    enc.replaceKey("/Differences", diffs);
    font.replaceKey("/Subtype", name(QStringLiteral("TrueType")));
    font.replaceKey("/BaseFont", name(fontName));
    font.replaceKey("/FirstChar", OH::newInteger(first));
    font.replaceKey("/LastChar", OH::newInteger(last));
    font.replaceKey("/Widths", widths);
    font.replaceKey("/Encoding", enc);
    font.replaceKey("/FontDescriptor", descriptor(font.getKey("/FontDescriptor"), tf, fontName, false, false, ff));
    m_embedded << QStringLiteral("Segoe UI Symbol (ZapfDingbats)");
    return true;
}

bool Converter::embedSimple(OH font, const QString& base) {
    if (base.contains(QLatin1String("Dingbats"), Qt::CaseInsensitive)) return embedDingbats(font);
    bool exact = false;
    const QString path = findFont(base, &exact);
    QFile file(path);
    if (path.isEmpty() || !file.open(QIODevice::ReadOnly)) return false;
    const ttf::Font tf = ttf::parse(file.readAll());
    if (!tf.valid || refused(tf)) return false;
    const QString lower = base.toLower();
    const bool symbolFont = lower.contains(QLatin1String("symbol")) || lower.contains(QLatin1String("dingbat"));
    const bool symbolic = tf.symbolic || symbolFont;
    // code -> Unicode: the base encoding and the differences
    QHash<int, uint> diff;
    OH enc = font.getKey("/Encoding");
    if (enc.isDictionary()) {
        OH d = enc.getKey("/Differences");
        int code = 0;
        if (d.isArray())
            for (int i = 0; i < d.getArrayNItems(); ++i) {
                OH x = d.getArrayItem(i);
                if (x.isInteger()) code = int(x.getIntValue());
                else if (x.isName()) {
                    const uint u = glyphNameToUnicode(nameOf(x));
                    if (u) diff.insert(code, u);
                    ++code;
                }
            }
    }
    const int first = font.getKey("/FirstChar").isInteger() ? int(font.getKey("/FirstChar").getIntValue()) : 32;
    const int last = font.getKey("/LastChar").isInteger() ? int(font.getKey("/LastChar").getIntValue()) : 255;
    if (first < 0 || last > 255 || last < first) return false;
    OH widths = OH::newArray();
    QSet<int> keep;
    for (int c = first; c <= last; ++c) {
        int g;
        if (symbolic) g = tf.glyphFor(0xF000 + uint(c)) ? tf.glyphFor(0xF000 + uint(c)) : tf.glyphFor(uint(c));
        else g = tf.glyphFor(diff.value(c, winAnsi(c)));
        keep.insert(g);
        widths.appendItem(OH::newInteger(tf.width1000(g)));
    }
    const QString fontName = subsetTag() + '+' + (tf.postScriptName.isEmpty() ? QStringLiteral("Font") : tf.postScriptName);
    OH ff = fontFileStream(ttf::subset(tf, keep, tf.right == FontRight::Free));
    font.replaceKey("/Subtype", name(QStringLiteral("TrueType")));
    font.replaceKey("/BaseFont", name(fontName));
    font.replaceKey("/FirstChar", OH::newInteger(first));
    font.replaceKey("/LastChar", OH::newInteger(last));
    font.replaceKey("/Widths", widths);
    if (!symbolic) {
        if (enc.isDictionary()) enc.replaceKey("/BaseEncoding", name(QStringLiteral("WinAnsiEncoding")));
        else font.replaceKey("/Encoding", name(QStringLiteral("WinAnsiEncoding")));
    } else if (font.hasKey("/Encoding") && !enc.isDictionary()) {
        font.removeKey("/Encoding");  // a symbolic TrueType font uses its own codes
    }
    font.replaceKey("/FontDescriptor", descriptor(font.getKey("/FontDescriptor"), tf, fontName, symbolic, lower.contains(QLatin1String("italic")) || lower.contains(QLatin1String("oblique")), ff));
    m_embedded << (tf.familyName.isEmpty() ? QFileInfo(path).completeBaseName() : tf.familyName) + (exact ? QString() : QStringLiteral(" (") + base + ')');
    return true;
}

bool Converter::embedCid(OH font, OH desc, const QString& base) {
    if (nameOf(desc.getKey("/Subtype")) != QLatin1String("CIDFontType2")) return false;
    OH map = desc.getKey("/CIDToGIDMap");
    if (map.isInitialized() && !map.isNull() && nameOf(map) != QLatin1String("Identity")) return false;
    bool exact = false;
    const QString path = findFont(base, &exact);
    QFile file(path);
    if (path.isEmpty() || !file.open(QIODevice::ReadOnly)) return false;
    const ttf::Font tf = ttf::parse(file.readAll());
    if (!tf.valid || refused(tf)) return false;
    // the glyph numbers in the text must be this font's: compare with the text's Unicode
    OH tu = font.getKey("/ToUnicode");
    if (!tu.isStream()) return false;
    const QHash<uint, uint> uni = parseToUnicode(streamData(tu));
    int same = 0, total = 0;
    for (auto it = uni.cbegin(); it != uni.cend(); ++it) {
        const int g = tf.glyphFor(it.value());
        if (!g) continue;
        ++total;
        if (uint(g) == it.key()) ++same;
    }
    if (total < 2 || same * 10 < total * 9) return false;
    QSet<int> keep;
    for (auto it = uni.cbegin(); it != uni.cend(); ++it) keep.insert(int(it.key()));
    OH w = OH::newArray();
    QList<int> cids(keep.begin(), keep.end());
    std::sort(cids.begin(), cids.end());
    for (int c : cids) {
        if (c >= tf.numGlyphs) continue;
        w.appendItem(OH::newInteger(c));
        OH one = OH::newArray();
        one.appendItem(OH::newInteger(tf.width1000(c)));
        w.appendItem(one);
    }
    const QString fontName = subsetTag() + '+' + (tf.postScriptName.isEmpty() ? QStringLiteral("Font") : tf.postScriptName);
    OH ff = fontFileStream(ttf::subset(tf, keep));
    desc.replaceKey("/BaseFont", name(fontName));
    font.replaceKey("/BaseFont", name(fontName + QStringLiteral("-Identity-H")));
    desc.replaceKey("/W", w);
    desc.replaceKey("/CIDToGIDMap", name(QStringLiteral("Identity")));
    desc.replaceKey("/FontDescriptor", descriptor(desc.getKey("/FontDescriptor"), tf, fontName, true, false, ff));
    m_embedded << (tf.familyName.isEmpty() ? QFileInfo(path).completeBaseName() : tf.familyName) + (exact ? QString() : QStringLiteral(" (") + base + ')');
    return true;
}

void Converter::fixFont(OH font) {
    if (!font.isDictionary()) return;
    const QString k = key(font);
    if (!k.isEmpty()) {
        if (m_seen.contains(k)) return;
        m_seen.insert(k);
    }
    m_refusedFont.clear();
    const QString sub = nameOf(font.getKey("/Subtype"));
    const QString base = nameOf(font.getKey("/BaseFont"));
    auto embedded = [](OH fd) {
        return fd.isDictionary() && (fd.getKey("/FontFile").isStream() || fd.getKey("/FontFile2").isStream() || fd.getKey("/FontFile3").isStream());
    };
    if (sub == QLatin1String("Type3")) {
        OH res = font.getKey("/Resources");
        QByteArray procs;
        OH cp = font.getKey("/CharProcs");
        if (cp.isDictionary())
            for (auto& ck : cp.getKeys()) procs += streamData(cp.getKey(ck)) + '\n';
        if (res.isDictionary()) visitResources(res, procs);
        else scanContent(procs);
        return;
    }
    if (sub == QLatin1String("Type0")) {
        OH df = font.getKey("/DescendantFonts");
        OH desc = df.isArray() && df.getArrayNItems() > 0 ? df.getArrayItem(0) : OH();
        if (!desc.isDictionary()) return;
        if (embedded(desc.getKey("/FontDescriptor"))) {
            // a CIDSet must list every glyph of the font program; often it does not, and it is optional
            OH fd = desc.getKey("/FontDescriptor");
            if (fd.hasKey("/CIDSet")) fd.removeKey("/CIDSet");
            if (nameOf(desc.getKey("/Subtype")) == QLatin1String("CIDFontType2") && !desc.hasKey("/CIDToGIDMap"))
                desc.replaceKey("/CIDToGIDMap", name(QStringLiteral("Identity")));
            return;
        }
        if (!embedCid(font, desc, nameOf(desc.getKey("/BaseFont"))))
            problem(fontProblem(nameOf(desc.getKey("/BaseFont"))));
        return;
    }
    if (embedded(font.getKey("/FontDescriptor"))) {
        // a CharSet must name every glyph of the font program; often it does not, and it is optional
        OH fd = font.getKey("/FontDescriptor");
        if (fd.hasKey("/CharSet")) fd.removeKey("/CharSet");
        return;
    }
    if (!embedSimple(font, base)) problem(fontProblem(base));
}

void Converter::addOutputIntent() {
    QByteArray icc;
    QFile win(QDir(qEnvironmentVariable("WINDIR", QStringLiteral("C:/Windows"))).filePath(QStringLiteral("System32/spool/drivers/color/sRGB Color Space Profile.icm")));
    if (win.open(QIODevice::ReadOnly)) icc = win.readAll();
    if (icc.isEmpty()) icc = QColorSpace(QColorSpace::SRgb).iccProfile();
    OH profile = OH::newStream(&m_pdf, icc.toStdString());
    profile.getDict().replaceKey("/N", OH::newInteger(3));
    OH intent = OH::newDictionary();
    intent.replaceKey("/Type", name(QStringLiteral("OutputIntent")));
    intent.replaceKey("/S", name(QStringLiteral("GTS_PDFA1")));
    intent.replaceKey("/OutputConditionIdentifier", OH::newString("sRGB IEC61966-2.1"));
    intent.replaceKey("/RegistryName", OH::newString("http://www.color.org"));
    intent.replaceKey("/Info", OH::newString("sRGB IEC61966-2.1"));
    intent.replaceKey("/DestOutputProfile", profile);
    OH arr = OH::newArray();
    arr.appendItem(m_pdf.makeIndirectObject(intent));
    m_pdf.getRoot().replaceKey("/OutputIntents", arr);
    change(tr("Colour profile (sRGB) added"));
}

void Converter::addDefaultCmyk() {
    const QString dir = QDir(qEnvironmentVariable("WINDIR", QStringLiteral("C:/Windows"))).filePath(QStringLiteral("System32/spool/drivers/color"));
    // a CMYK profile the document already has (from the program that made it) costs nothing;
    // otherwise one of Windows' (RSWOP first: a third of the size of the FOGRA profiles)
    OH ind;
    for (OH o : m_pdf.getAllObjects()) {
        if (!o.isArray() || o.getArrayNItems() != 2 || nameOf(o.getArrayItem(0)) != QLatin1String("ICCBased")) continue;
        OH s = o.getArrayItem(1);
        if (s.isStream() && s.getDict().getKey("/N").isInteger() && s.getDict().getKey("/N").getIntValue() == 4) {
            ind = o;
            break;
        }
    }
    if (!ind.isInitialized()) {
        QByteArray icc;
        for (const char* n : {"RSWOP.icm", "USWebCoatedSWOP.icc", "CoatedFOGRA39.icc"}) {
            QFile f(QDir(dir).filePath(QLatin1String(n)));
            if (f.open(QIODevice::ReadOnly)) {
                icc = f.readAll();
                break;
            }
        }
        if (icc.isEmpty()) {
            problem(tr("The document uses CMYK (print) colours and no CMYK colour profile was found on this computer."));
            return;
        }
        OH profile = OH::newStream(&m_pdf, icc.toStdString());
        profile.getDict().replaceKey("/N", OH::newInteger(4));
        OH cs = OH::newArray();
        cs.appendItem(name(QStringLiteral("ICCBased")));
        cs.appendItem(m_pdf.makeIndirectObject(profile));
        ind = m_pdf.makeIndirectObject(cs);
    }
    for (OH res : std::as_const(m_resources)) {
        OH c = res.getKey("/ColorSpace");
        if (!c.isDictionary()) {
            c = OH::newDictionary();
            res.replaceKey("/ColorSpace", c);
        }
        c.replaceKey("/DefaultCMYK", ind);
    }
    // a shading names its colour space itself: DeviceCMYK there becomes the profile
    std::function<OH(OH, int)> withProfile = [&](OH c, int depth) -> OH {
        if (depth > 4) return c;
        if (nameOf(c) == QLatin1String("DeviceCMYK")) return ind;
        if (c.isArray() && c.getArrayNItems() >= 2) {
            const QString kind = nameOf(c.getArrayItem(0));
            const int at = kind == QLatin1String("Indexed") ? 1 : (kind == QLatin1String("Separation") || kind == QLatin1String("DeviceN")) ? 2 : -1;
            if (at > 0 && at < c.getArrayNItems()) {
                c.setArrayItem(at, withProfile(c.getArrayItem(at), depth + 1));  // shared spaces too: fine everywhere
            }
        }
        return c;
    };
    for (OH sh : std::as_const(m_cmykShadings)) sh.replaceKey("/ColorSpace", withProfile(sh.getKey("/ColorSpace"), 0));
    change(tr("Colour profile for the print (CMYK) colours added"));
}

QDateTime pdfDate(const QString& s) {
    static const QRegularExpression re(QStringLiteral("^D?:?(\\d{4})(\\d{2})?(\\d{2})?(\\d{2})?(\\d{2})?(\\d{2})?([Zz+\\-])?(\\d{2})?'?(\\d{2})?"));
    const auto m = re.match(s);
    if (!m.hasMatch()) return {};
    auto num = [&](int i, int def) { return m.captured(i).isEmpty() ? def : m.captured(i).toInt(); };
    QDateTime dt(QDate(num(1, 2000), num(2, 1), num(3, 1)), QTime(num(4, 0), num(5, 0), num(6, 0)));
    const QString sign = m.captured(7);
    int offset = 0;
    if (sign == QLatin1String("+") || sign == QLatin1String("-")) offset = (num(8, 0) * 3600 + num(9, 0) * 60) * (sign == QLatin1String("-") ? -1 : 1);
    dt.setTimeZone(QTimeZone::fromSecondsAheadOfUtc(offset));
    return dt.isValid() ? dt : QDateTime();
}

QString toPdfDate(const QDateTime& dt) {
    const int off = dt.offsetFromUtc();
    const QChar sign = off < 0 ? '-' : '+';
    return QStringLiteral("D:%1%2%3'%4'").arg(dt.toString(QStringLiteral("yyyyMMddHHmmss"))).arg(sign).arg(qAbs(off) / 3600, 2, 10, QChar('0')).arg((qAbs(off) % 3600) / 60, 2, 10, QChar('0'));
}

QString toXmpDate(const QDateTime& dt) {
    const int off = dt.offsetFromUtc();
    const QChar sign = off < 0 ? '-' : '+';
    return QStringLiteral("%1%2%3:%4").arg(dt.toString(QStringLiteral("yyyy-MM-ddTHH:mm:ss"))).arg(sign).arg(qAbs(off) / 3600, 2, 10, QChar('0')).arg((qAbs(off) % 3600) / 60, 2, 10, QChar('0'));
}

void Converter::writeMetadata() {
    OH trailer = m_pdf.getTrailer();
    OH info = trailer.getKey("/Info");
    if (!info.isDictionary()) {
        info = m_pdf.makeIndirectObject(OH::newDictionary());
        trailer.replaceKey("/Info", info);
    }
    const QString title = strOf(info.getKey("/Title")), author = strOf(info.getKey("/Author")), subject = strOf(info.getKey("/Subject")),
                  keywords = strOf(info.getKey("/Keywords")), creator = strOf(info.getKey("/Creator"));
    const QString producer = QStringLiteral("Yeria %1").arg(QCoreApplication::applicationVersion());
    QDateTime created = pdfDate(strOf(info.getKey("/CreationDate")));
    const QDateTime now = QDateTime::currentDateTime().toOffsetFromUtc(QDateTime::currentDateTime().offsetFromUtc());
    if (!created.isValid()) created = now;
    info.replaceKey("/Producer", ustr(producer));
    info.replaceKey("/CreationDate", OH::newString(toPdfDate(created).toStdString()));
    info.replaceKey("/ModDate", OH::newString(toPdfDate(now).toStdString()));
    auto esc = [](const QString& s) { return s.toHtmlEscaped(); };
    QString x;
    x += QStringLiteral("<?xpacket begin=\"\xEF\xBB\xBF\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>\n");
    x += QStringLiteral("<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">\n<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">\n");
    x += QStringLiteral("<rdf:Description rdf:about=\"\" xmlns:pdfaid=\"http://www.aiim.org/pdfa/ns/id/\">\n"
                        "<pdfaid:part>2</pdfaid:part>\n<pdfaid:conformance>B</pdfaid:conformance>\n</rdf:Description>\n");
    x += QStringLiteral("<rdf:Description rdf:about=\"\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\">\n<dc:format>application/pdf</dc:format>\n");
    if (!title.isEmpty()) x += QStringLiteral("<dc:title><rdf:Alt><rdf:li xml:lang=\"x-default\">%1</rdf:li></rdf:Alt></dc:title>\n").arg(esc(title));
    if (!author.isEmpty()) x += QStringLiteral("<dc:creator><rdf:Seq><rdf:li>%1</rdf:li></rdf:Seq></dc:creator>\n").arg(esc(author));
    if (!subject.isEmpty()) x += QStringLiteral("<dc:description><rdf:Alt><rdf:li xml:lang=\"x-default\">%1</rdf:li></rdf:Alt></dc:description>\n").arg(esc(subject));
    x += QStringLiteral("</rdf:Description>\n");
    x += QStringLiteral("<rdf:Description rdf:about=\"\" xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\">\n<xmp:CreateDate>%1</xmp:CreateDate>\n"
                        "<xmp:ModifyDate>%2</xmp:ModifyDate>\n<xmp:MetadataDate>%2</xmp:MetadataDate>\n")
             .arg(toXmpDate(created), toXmpDate(now));
    if (!creator.isEmpty()) x += QStringLiteral("<xmp:CreatorTool>%1</xmp:CreatorTool>\n").arg(esc(creator));
    x += QStringLiteral("</rdf:Description>\n");
    x += QStringLiteral("<rdf:Description rdf:about=\"\" xmlns:pdf=\"http://ns.adobe.com/pdf/1.3/\">\n<pdf:Producer>%1</pdf:Producer>\n").arg(esc(producer));
    if (!keywords.isEmpty()) x += QStringLiteral("<pdf:Keywords>%1</pdf:Keywords>\n").arg(esc(keywords));
    x += QStringLiteral("</rdf:Description>\n</rdf:RDF>\n</x:xmpmeta>\n");
    x += QString(20, ' ') + QStringLiteral("\n<?xpacket end=\"w\"?>");
    OH md = OH::newStream(&m_pdf, x.toUtf8().toStdString());
    md.getDict().replaceKey("/Type", name(QStringLiteral("Metadata")));
    md.getDict().replaceKey("/Subtype", name(QStringLiteral("XML")));
    m_pdf.getRoot().replaceKey("/Metadata", m_pdf.makeIndirectObject(md));
    // metadata of pictures and pages (from drawing programs) often has properties PDF/A does
    // not know; only the document's own metadata is needed
    const QPDFObjGen rootId = m_pdf.getRoot().getObjGen();
    for (OH o : m_pdf.getAllObjects()) {
        OH d = o.isStream() ? o.getDict() : o;
        if (!d.isDictionary() || o.getObjGen() == rootId || !d.hasKey("/Metadata")) continue;
        d.removeKey("/Metadata");
    }
}

}  // namespace

// ===================================================================== public
Result convert(PdfDocument& doc, Report* report) {
    Report local;
    Report& rep = report ? *report : local;
    Result r;
    // a copy in which PDFium draws every comment once, so each has its appearance in the file
    const QByteArray original = doc.saveToBytes(true);
    QByteArray prepared = original;
    {
        PdfDocument::OpenStatus st;
        auto copy = PdfDocument::fromData(original, {}, &st);
        if (copy) {
            for (int p = 0; p < copy->pageCount(); ++p) copy->render(p, 0.05, true);
            const QByteArray b = copy->saveToBytes(true);
            if (!b.isEmpty()) prepared = b;
        }
    }
    try {
        auto pdf = openPdf(prepared, {});
        if (doc.signatureCount() > 0) rep.changes << tr("The digital signatures are no longer valid in the PDF/A copy (sign the PDF/A file itself)");
        Converter c(*pdf, rep);
        c.run();
        QPDFWriter w(*pdf);
        w.setOutputMemory();
        w.setPreserveEncryption(false);
        w.setMinimumPDFVersion("1.7");
        w.setDecodeLevel(qpdf_dl_generalized);  // no LZW in an archive
        w.setCompressStreams(true);
        w.setNewlineBeforeEndstream(true);
        w.write();
        auto buf = w.getBufferSharedPointer();
        if (buf) r.data = QByteArray(reinterpret_cast<const char*>(buf->getBuffer()), qsizetype(buf->getSize()));
    } catch (const std::exception& e) {
        r.data.clear();
        r.error = QString::fromUtf8(e.what());
        return r;
    }
    for (const QString& p : verify(r.data))
        if (!rep.problems.contains(p)) rep.problems << p;
    return r;
}

QString claimedConformance(const QByteArray& in) {
    try {
        auto pdf = openPdf(in, {});
        OH md = pdf->getRoot().getKey("/Metadata");
        if (!md.isStream()) return {};
        const QString x = QString::fromUtf8(streamData(md));
        static const QRegularExpression part(QStringLiteral("pdfaid:part(?:>|=\")\\s*(\\d)"));
        static const QRegularExpression conf(QStringLiteral("pdfaid:conformance(?:>|=\")\\s*([ABUabu])"));
        const auto pm = part.match(x);
        if (!pm.hasMatch()) return {};
        const auto cm = conf.match(x);
        return pm.captured(1) + (cm.hasMatch() ? cm.captured(1).toUpper() : QString());
    } catch (const std::exception&) {
        return {};
    }
}

QStringList verify(const QByteArray& in) {
    QStringList out;
    std::unique_ptr<QPDF> pdf;
    try {
        pdf = openPdf(in, {});
    } catch (const std::exception& e) {
        return {QString::fromUtf8(e.what())};
    }
    if (pdf->isEncrypted()) out << tr("The file is encrypted.");
    OH root = pdf->getRoot();
    if (claimedConformance(in).isEmpty()) out << tr("The metadata does not say PDF/A.");
    OH md = root.getKey("/Metadata");
    if (md.isStream() && md.getDict().hasKey("/Filter")) out << tr("The metadata is compressed.");
    OH oi = root.getKey("/OutputIntents");
    bool intent = false;
    if (oi.isArray())
        for (int i = 0; i < oi.getArrayNItems(); ++i)
            if (oi.getArrayItem(i).getKey("/DestOutputProfile").isStream()) intent = true;
    if (!intent) out << tr("There is no colour profile (output intent).");
    if (root.hasKey("/AA")) out << tr("The document runs actions when it opens.");
    OH names = root.getKey("/Names");
    if (names.isDictionary() && names.hasKey("/JavaScript")) out << tr("The document has JavaScript.");
    if (names.isDictionary() && names.hasKey("/EmbeddedFiles")) out << tr("The document has attached files.");
    if (!pdf->getTrailer().getKey("/ID").isArray()) out << tr("The file has no identifier.");
    // fonts, annotations
    QSet<QString> seen;
    int notEmbedded = 0;
    std::function<void(OH)> res = [&](OH r) {
        if (!r.isDictionary()) return;
        const QString k = key(r);
        if (!k.isEmpty() && seen.contains(k)) return;
        if (!k.isEmpty()) seen.insert(k);
        OH fonts = r.getKey("/Font");
        if (fonts.isDictionary())
            for (auto& fk : fonts.getKeys()) {
                OH f = fonts.getKey(fk);
                const QString sub = nameOf(f.getKey("/Subtype"));
                if (sub == QLatin1String("Type3")) continue;
                OH fd = f.getKey("/FontDescriptor");
                if (sub == QLatin1String("Type0")) {
                    OH df = f.getKey("/DescendantFonts");
                    fd = df.isArray() && df.getArrayNItems() ? df.getArrayItem(0).getKey("/FontDescriptor") : OH();
                }
                if (!(fd.isDictionary() && (fd.getKey("/FontFile").isStream() || fd.getKey("/FontFile2").isStream() || fd.getKey("/FontFile3").isStream())))
                    ++notEmbedded;
            }
        OH xo = r.getKey("/XObject");
        if (xo.isDictionary())
            for (auto& xk : xo.getKeys()) {
                OH x = xo.getKey(xk);
                if (x.isStream() && nameOf(x.getDict().getKey("/Subtype")) == QLatin1String("Form")) res(x.getDict().getKey("/Resources"));
            }
    };
    int noAppearance = 0;
    for (auto& page : QPDFPageDocumentHelper(*pdf).getAllPages()) {
        res(page.getAttribute("/Resources", true));
        OH annots = page.getObjectHandle().getKey("/Annots");
        if (!annots.isArray()) continue;
        for (int i = 0; i < annots.getArrayNItems(); ++i) {
            OH a = annots.getArrayItem(i);
            const QString sub = nameOf(a.getKey("/Subtype"));
            if (sub == QLatin1String("Popup") || sub == QLatin1String("Link")) continue;
            OH ap = a.getKey("/AP");
            if (!ap.isDictionary()) ++noAppearance;
            else if (ap.getKey("/N").isStream()) res(ap.getKey("/N").getDict().getKey("/Resources"));
        }
    }
    if (notEmbedded) out << QCoreApplication::translate("yeria::pdfa", "%n font(s) are not embedded.", nullptr, notEmbedded);
    if (noAppearance) out << QCoreApplication::translate("yeria::pdfa", "%n comment(s) have no appearance.", nullptr, noAppearance);
    return out;
}

}  // namespace yeria::pdfa
