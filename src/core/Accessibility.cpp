#include "core/Accessibility.h"

#include "core/PageEdit.h"

#include "core/Layout.h"
#include "core/Pdfium.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>
#include <QSet>

#include <qpdf/Buffer.hh>
#include <qpdf/QPDF.hh>
#include <qpdf/QPDFAcroFormDocumentHelper.hh>
#include <qpdf/QPDFAnnotationObjectHelper.hh>
#include <qpdf/QPDFFormFieldObjectHelper.hh>
#include <qpdf/QPDFObjectHandle.hh>
#include <qpdf/QPDFPageDocumentHelper.hh>
#include <qpdf/QPDFPageObjectHelper.hh>
#include <qpdf/QPDFWriter.hh>

#include <fpdf_edit.h>

#include <algorithm>
#include <functional>
#include <memory>

namespace yeria::access {

static QString tr(const char* s) { return QCoreApplication::translate("yeria::access", s); }

namespace {

using qpdftools::Result;

std::unique_ptr<QPDF> openPdf(const QByteArray& in, const QByteArray& password) {
    auto pdf = std::make_unique<QPDF>();
    pdf->setSuppressWarnings(true);
    pdf->setAttemptRecovery(true);
    pdf->processMemoryFile("document.pdf", in.constData(), size_t(in.size()), password.isEmpty() ? nullptr : password.constData());
    return pdf;
}

Result run(const QByteArray& in, const QByteArray& password, const std::function<void(QPDF&)>& fn) {
    Result r;
    try {
        auto pdf = openPdf(in, password);
        fn(*pdf);
        QPDFWriter w(*pdf);
        w.setOutputMemory();
        w.write();
        auto buf = w.getBufferSharedPointer();
        if (buf) r.data = QByteArray(reinterpret_cast<const char*>(buf->getBuffer()), qsizetype(buf->getSize()));
    } catch (const std::exception& e) {
        r.data.clear();
        r.error = QString::fromUtf8(e.what());
    }
    return r;
}

QString str(QPDFObjectHandle o) {
    if (!o.isString()) return {};
    return QString::fromStdString(o.getUTF8Value()).trimmed();
}

QPDFObjectHandle ustr(const QString& s) { return QPDFObjectHandle::newUnicodeString(s.toUtf8().toStdString()); }

// what a structure tree holds
struct Tree {
    int figures = 0, figuresWithoutAlt = 0;
    int tables = 0, tablesWithoutHeaders = 0;
    int lists = 0, listsBad = 0;
    int headings = 0;
    int nodes = 0;
};

QString typeOf(QPDFObjectHandle e, QPDFObjectHandle roleMap) {
    if (!e.isDictionary() || !e.getKey("/S").isName()) return {};
    std::string s = e.getKey("/S").getName();
    // custom types map to standard ones
    for (int i = 0; i < 5 && roleMap.isDictionary() && roleMap.hasKey(s) && roleMap.getKey(s).isName(); ++i) s = roleMap.getKey(s).getName();
    return QString::fromStdString(s).mid(1);
}

void walk(QPDFObjectHandle e, QPDFObjectHandle roleMap, Tree& t, std::function<bool(QPDFObjectHandle)> anyKid, int depth) {
    if (depth > 200 || t.nodes > 300000 || !e.isDictionary()) return;
    ++t.nodes;
    const QString type = typeOf(e, roleMap);
    if (type == QLatin1String("Figure")) {
        ++t.figures;
        if (str(e.getKey("/Alt")).isEmpty() && str(e.getKey("/ActualText")).isEmpty()) ++t.figuresWithoutAlt;
    } else if (type == QLatin1String("Table")) {
        ++t.tables;
        if (!anyKid(e)) ++t.tablesWithoutHeaders;
    } else if (type == QLatin1String("L")) {
        ++t.lists;
    } else if (type.size() == 2 && type[0] == 'H' && type[1].isDigit()) {
        ++t.headings;
    } else if (type == QLatin1String("H")) {
        ++t.headings;
    }
    QPDFObjectHandle k = e.getKey("/K");
    if (k.isArray()) {
        for (int i = 0; i < k.getArrayNItems(); ++i) walk(k.getArrayItem(i), roleMap, t, anyKid, depth + 1);
    } else if (k.isDictionary()) {
        walk(k, roleMap, t, anyKid, depth + 1);
    }
}

bool hasHeaderCell(QPDFObjectHandle e, QPDFObjectHandle roleMap, int depth) {
    if (depth > 50 || !e.isDictionary()) return false;
    if (typeOf(e, roleMap) == QLatin1String("TH")) return true;
    QPDFObjectHandle k = e.getKey("/K");
    if (k.isArray()) {
        for (int i = 0; i < k.getArrayNItems(); ++i)
            if (hasHeaderCell(k.getArrayItem(i), roleMap, depth + 1)) return true;
    } else if (k.isDictionary()) {
        return hasHeaderCell(k, roleMap, depth + 1);
    }
    return false;
}

void add(Report& r, const QString& id, const QString& cat, const QString& name, Status st, const QString& detail, Fix fix = Fix::None) {
    Item it;
    it.id = id;
    it.category = cat;
    it.name = name;
    it.status = st;
    it.detail = detail;
    it.fix = st == Status::Failed ? fix : Fix::None;
    r.items.push_back(it);
    switch (st) {
    case Status::Passed: ++r.passed; break;
    case Status::Failed: ++r.failed; break;
    case Status::Manual: ++r.manual; break;
    case Status::NotApplicable: break;
    }
}

QString pageList(const QVector<int>& pages) {
    QStringList s;
    for (int i = 0; i < pages.size() && i < 12; ++i) s << QString::number(pages[i] + 1);
    if (pages.size() > 12) s << QStringLiteral("...");
    return s.join(QStringLiteral(", "));
}

}  // namespace

// ===================================================================== check
Report check(PdfDocument& doc) {
    Report r;
    const QString catDoc = tr("Document"), catPage = tr("Page content"), catForms = tr("Forms"), catAlt = tr("Alternate text"),
                  catTables = tr("Tables"), catLists = tr("Lists"), catHead = tr("Headings");
    const QByteArray bytes = doc.saveToBytes();
    std::unique_ptr<QPDF> pdf;
    try {
        pdf = openPdf(bytes, doc.password());
    } catch (const std::exception& e) {
        add(r, "open", catDoc, tr("The document can be read"), Status::Failed, QString::fromUtf8(e.what()));
        return r;
    }
    QPDFObjectHandle root = pdf->getRoot();
    QPDFObjectHandle trailerInfo = pdf->getTrailer().getKey("/Info");
    auto pages = QPDFPageDocumentHelper(*pdf).getAllPages();

    // ---- security
    const bool encrypted = pdf->isEncrypted();
    const bool accessAllowed = !encrypted || pdf->allowAccessibility();
    add(r, "security", catDoc, tr("Screen readers are allowed to read the text"), accessAllowed ? Status::Passed : Status::Failed,
        accessAllowed ? QString() : tr("The security settings of this document stop screen readers. Remove the protection, or protect it again with \"accessibility\" allowed."),
        Fix::Security);

    // ---- scanned pages (pictures of text)
    QVector<int> scanned;
    {
        const int n = doc.pageCount();
        for (int p = 0; p < n && p < 2000; ++p) {
            if (doc.charCount(p) > 0) continue;
            bool picture = false;
            for (const auto& o : doc.pageObjects(p))
                if (o.type == FPDF_PAGEOBJ_IMAGE && o.rect.width() * o.rect.height() > 0.25 * doc.pageSize(p).width() * doc.pageSize(p).height()) picture = true;
            if (picture) scanned << p;
        }
    }
    add(r, "scanned", catDoc, tr("The text is real text, not a picture"), scanned.isEmpty() ? Status::Passed : Status::Failed,
        scanned.isEmpty() ? QString() : tr("Pages that are only a picture (a scan): %1. A screen reader cannot read them. Recognize the text (OCR).").arg(pageList(scanned)),
        Fix::Ocr);

    // ---- tags
    QPDFObjectHandle structRoot = root.getKey("/StructTreeRoot");
    QPDFObjectHandle markInfo = root.getKey("/MarkInfo");
    const bool tagged = structRoot.isDictionary() && markInfo.isDictionary() && markInfo.getKey("/Marked").isBool() && markInfo.getKey("/Marked").getBoolValue();
    add(r, "tagged", catDoc, tr("The document has tags (structure for screen readers)"), tagged ? Status::Passed : Status::Failed,
        tagged ? QString() : tr("Without tags a screen reader does not know what is a heading, a paragraph, a list or a table, or in what order to read."),
        Fix::Tags);

    // ---- title
    QString title = trailerInfo.isDictionary() ? str(trailerInfo.getKey("/Title")) : QString();
    QPDFObjectHandle vp = root.getKey("/ViewerPreferences");
    const bool displayTitle = vp.isDictionary() && vp.getKey("/DisplayDocTitle").isBool() && vp.getKey("/DisplayDocTitle").getBoolValue();
    add(r, "title", catDoc, tr("The document has a title, shown in the window title"),
        !title.isEmpty() && displayTitle ? Status::Passed : Status::Failed,
        title.isEmpty() ? tr("There is no title; the file name is read out instead.")
                        : (displayTitle ? tr("Title: %1").arg(title) : tr("The title \"%1\" is not shown in the window title.").arg(title)),
        Fix::Title);

    // ---- language
    const QString lang = str(root.getKey("/Lang"));
    add(r, "language", catDoc, tr("The language of the text is set"), lang.isEmpty() ? Status::Failed : Status::Passed,
        lang.isEmpty() ? tr("Without it, a screen reader may read Hebrew with an English voice.") : tr("Language: %1").arg(lang), Fix::Language);

    // ---- bookmarks for long documents
    const bool hasOutline = root.getKey("/Outlines").isDictionary() && root.getKey("/Outlines").getKey("/First").isDictionary();
    if (pages.size() > 20)
        add(r, "bookmarks", catDoc, tr("A long document has bookmarks"), hasOutline ? Status::Passed : Status::Failed,
            hasOutline ? QString() : tr("Bookmarks let people go straight to a chapter instead of paging through %1 pages.").arg(pages.size()), Fix::Bookmarks);
    else
        add(r, "bookmarks", catDoc, tr("A long document has bookmarks"), Status::NotApplicable, QCoreApplication::translate("yeria::access", "Not needed for %n page(s).", nullptr, int(pages.size())));

    // ---- tab order and links
    QVector<int> badTabs;
    int links = 0, linksBare = 0;
    for (size_t p = 0; p < pages.size(); ++p) {
        QPDFObjectHandle po = pages[p].getObjectHandle();
        QPDFObjectHandle annots = po.getKey("/Annots");
        if (!annots.isArray() || annots.getArrayNItems() == 0) continue;
        QPDFObjectHandle tabs = po.getKey("/Tabs");
        if (!(tabs.isName() && tabs.getName() == "/S")) badTabs << int(p);
        for (int i = 0; i < annots.getArrayNItems(); ++i) {
            QPDFObjectHandle a = annots.getArrayItem(i);
            if (a.isDictionary() && a.getKey("/Subtype").isName() && a.getKey("/Subtype").getName() == "/Link") {
                ++links;
                if (str(a.getKey("/Contents")).isEmpty()) ++linksBare;
            }
        }
    }
    add(r, "taborder", catPage, tr("The Tab key moves through links and fields in reading order"), badTabs.isEmpty() ? Status::Passed : Status::Failed,
        badTabs.isEmpty() ? QString() : tr("Pages: %1").arg(pageList(badTabs)), Fix::TabOrder);
    if (links > 0)
        add(r, "links", catAlt, tr("Links have a description"), linksBare == 0 ? Status::Passed : Status::Failed,
            linksBare == 0 ? QString() : QCoreApplication::translate("yeria::access", "%n link(s) without a description.", nullptr, linksBare), Fix::LinkText);
    else
        add(r, "links", catAlt, tr("Links have a description"), Status::NotApplicable, tr("There are no links."));

    // ---- forms
    int fields = 0, fieldsBare = 0;
    {
        QPDFAcroFormDocumentHelper afdh(*pdf);
        if (afdh.hasAcroForm())
            for (auto& f : afdh.getFormFields()) {
                ++fields;
                if (str(f.getObjectHandle().getKey("/TU")).isEmpty() && str(f.getInheritableFieldValue("/TU")).isEmpty()) ++fieldsBare;
            }
    }
    if (fields > 0)
        add(r, "fields", catForms, tr("Form fields have a description"), fieldsBare == 0 ? Status::Passed : Status::Failed,
            fieldsBare == 0 ? QString() : QCoreApplication::translate("yeria::access", "%n field(s) without a description: a screen reader says only \"edit box\".", nullptr, fieldsBare), Fix::FieldTooltips);
    else
        add(r, "fields", catForms, tr("Form fields have a description"), Status::NotApplicable, tr("There are no form fields."));

    // ---- what the tags hold
    if (tagged) {
        Tree t;
        QPDFObjectHandle roleMap = structRoot.getKey("/RoleMap");
        walk(structRoot, roleMap, t, [&](QPDFObjectHandle e) { return hasHeaderCell(e, roleMap, 0); }, 0);
        if (t.figures > 0)
            add(r, "figures", catAlt, tr("Pictures have alternate text"), t.figuresWithoutAlt == 0 ? Status::Passed : Status::Failed,
                t.figuresWithoutAlt == 0 ? QString() : QCoreApplication::translate("yeria::access", "%n picture(s) without a description of what they show.", nullptr, t.figuresWithoutAlt));
        else
            add(r, "figures", catAlt, tr("Pictures have alternate text"), Status::NotApplicable, tr("There are no tagged pictures."));
        if (t.tables > 0)
            add(r, "tableheaders", catTables, tr("Tables have header cells"), t.tablesWithoutHeaders == 0 ? Status::Passed : Status::Failed,
                t.tablesWithoutHeaders == 0 ? QString() : QCoreApplication::translate("yeria::access", "%n table(s) without header cells.", nullptr, t.tablesWithoutHeaders));
        else
            add(r, "tableheaders", catTables, tr("Tables have header cells"), Status::NotApplicable, tr("There are no tagged tables."));
        add(r, "headings", catHead, tr("Headings are tagged"), t.headings > 0 ? Status::Passed : Status::Manual,
            t.headings > 0 ? QCoreApplication::translate("yeria::access", "%n heading(s).", nullptr, t.headings) : tr("No headings were tagged. If the document has headings, tag them so people can jump between them."));
        add(r, "lists", catLists, tr("Lists are tagged as lists"), Status::Manual, t.lists > 0 ? QCoreApplication::translate("yeria::access", "%n list(s).", nullptr, t.lists) : tr("Check that lists in the text are tagged as lists."));
    } else {
        add(r, "figures", catAlt, tr("Pictures have alternate text"), Status::NotApplicable, tr("Needs tags first."));
        add(r, "tableheaders", catTables, tr("Tables have header cells"), Status::NotApplicable, tr("Needs tags first."));
        add(r, "headings", catHead, tr("Headings are tagged"), Status::NotApplicable, tr("Needs tags first."));
    }

    // ---- by eye
    add(r, "order", catPage, tr("Reading order"), Status::Manual, tr("Check that the text is read in the right order (for example with the reading view)."));
    add(r, "contrast", catPage, tr("Colour contrast"), Status::Manual,
        tr("Check that text stands out clearly from its background, and that colour is not the only way something is shown."));
    return r;
}

// ===================================================================== helpers
QString guessLanguage(PdfDocument& doc) {
    int he = 0, ar = 0, ru = 0, latin = 0;
    for (int p = 0; p < doc.pageCount() && p < 5; ++p)
        for (QChar c : doc.pageText(p)) {
            const ushort u = c.unicode();
            if (u >= 0x0590 && u <= 0x05FF) ++he;
            else if (u >= 0x0600 && u <= 0x06FF) ++ar;
            else if (u >= 0x0400 && u <= 0x04FF) ++ru;
            else if ((u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z')) ++latin;
        }
    const int best = std::max({he, ar, ru, latin});
    if (best == 0) return {};
    if (best == he) return QStringLiteral("he-IL");
    if (best == ar) return QStringLiteral("ar");
    if (best == ru) return QStringLiteral("ru-RU");
    return QStringLiteral("en-US");
}

QString suggestTitle(PdfDocument& doc) {
    const QString meta = doc.metadata(QStringLiteral("Title")).trimmed();
    if (!meta.isEmpty()) return meta;
    if (doc.pageCount() > 0) {
        layout::Options opt;
        opt.images = false;
        opt.tables = false;
        const auto laid = layout::analyze(doc, {0}, opt);
        const layout::Block* best = nullptr;
        for (const auto& b : laid.value(0).blocks)
            if (b.kind == layout::Block::Kind::Heading && b.text.size() >= 3 && b.text.size() < 150 && (!best || b.level < best->level)) best = &b;
        if (best) return best->text;
    }
    return QFileInfo(doc.filePath()).completeBaseName();
}

namespace {
std::function<bool(int, int)> g_progress;
bool g_cancelled = false;

// the layout of every page, reporting progress page by page (the first half of the work)
QVector<layout::Page> analyzeAll(PdfDocument& doc, const layout::Options& opt, int phases) {
    QVector<layout::Page> out;
    const int n = doc.pageCount();
    if (!g_progress) return layout::analyze(doc, {}, opt);
    for (int p = 0; p < n; ++p) {
        if (!g_progress(p, n * phases)) {
            g_cancelled = true;
            return {};
        }
        out += layout::analyze(doc, {p}, opt);
    }
    return out;
}
}  // namespace

void setProgress(std::function<bool(int, int)> progress) {
    g_progress = std::move(progress);
    g_cancelled = false;
}

QVector<OutlineNode> headingsOutline(PdfDocument& doc) {
    layout::Options opt;
    opt.images = false;
    opt.tables = false;
    const auto laid = analyzeAll(doc, opt, 1);
    QVector<OutlineNode> top;
    // the current chain of open levels
    for (int p = 0; p < laid.size(); ++p)
        for (const auto& b : laid[p].blocks) {
            if (b.kind != layout::Block::Kind::Heading || b.text.size() < 2 || b.text.size() > 160) continue;
            OutlineNode n;
            n.title = b.text;
            n.page = p;
            n.top = doc.pageGeom(p).toPdf(QPointF(b.rect.left(), std::max(0.0, b.rect.top() - 6))).y();
            QVector<OutlineNode>* list = &top;
            for (int lvl = 1; lvl < b.level && !list->isEmpty(); ++lvl) list = &list->last().children;
            list->push_back(n);
        }
    return top;
}

// ===================================================================== fixes
Result setTitle(const QByteArray& in, const QByteArray& password, const QString& title) {
    return run(in, password, [&](QPDF& pdf) {
        QPDFObjectHandle trailer = pdf.getTrailer();
        QPDFObjectHandle info = trailer.getKey("/Info");
        if (!info.isDictionary()) {
            info = pdf.makeIndirectObject(QPDFObjectHandle::newDictionary());
            trailer.replaceKey("/Info", info);
        }
        info.replaceKey("/Title", ustr(title));
        QPDFObjectHandle root = pdf.getRoot();
        QPDFObjectHandle vp = root.getKey("/ViewerPreferences");
        if (!vp.isDictionary()) {
            vp = QPDFObjectHandle::newDictionary();
            root.replaceKey("/ViewerPreferences", vp);
        }
        vp.replaceKey("/DisplayDocTitle", QPDFObjectHandle::newBool(true));
        // the XMP metadata, when there is any, says the same
        QPDFObjectHandle md = root.getKey("/Metadata");
        if (md.isStream()) {
            auto data = md.getStreamData(qpdf_dl_generalized);
            QString xmp = QString::fromUtf8(reinterpret_cast<const char*>(data->getBuffer()), qsizetype(data->getSize()));
            static const QRegularExpression re(QStringLiteral("<dc:title>.*?</dc:title>"), QRegularExpression::DotMatchesEverythingOption);
            const QString repl = QStringLiteral("<dc:title><rdf:Alt><rdf:li xml:lang=\"x-default\">%1</rdf:li></rdf:Alt></dc:title>").arg(title.toHtmlEscaped());
            if (re.match(xmp).hasMatch()) {
                xmp.replace(re, repl);
                md.replaceStreamData(xmp.toUtf8().toStdString(), QPDFObjectHandle::newNull(), QPDFObjectHandle::newNull());
            }
        }
    });
}

Result setLanguage(const QByteArray& in, const QByteArray& password, const QString& lang) {
    return run(in, password, [&](QPDF& pdf) { pdf.getRoot().replaceKey("/Lang", ustr(lang)); });
}

Result setTabOrder(const QByteArray& in, const QByteArray& password) {
    return run(in, password, [&](QPDF& pdf) {
        for (auto& p : QPDFPageDocumentHelper(pdf).getAllPages()) p.getObjectHandle().replaceKey("/Tabs", QPDFObjectHandle::newName("/S"));
    });
}

Result describeLinks(const QByteArray& in, const QByteArray& password) {
    return run(in, password, [&](QPDF& pdf) {
        auto pages = QPDFPageDocumentHelper(pdf).getAllPages();
        // page objects -> page numbers, for links inside the document
        QHash<QString, int> pageNo;
        for (size_t i = 0; i < pages.size(); ++i) pageNo.insert(QString::fromStdString(pages[i].getObjectHandle().getObjGen().unparse()), int(i));
        for (auto& p : pages) {
            QPDFObjectHandle annots = p.getObjectHandle().getKey("/Annots");
            if (!annots.isArray()) continue;
            for (int i = 0; i < annots.getArrayNItems(); ++i) {
                QPDFObjectHandle a = annots.getArrayItem(i);
                if (!a.isDictionary() || !a.getKey("/Subtype").isName() || a.getKey("/Subtype").getName() != "/Link") continue;
                if (!str(a.getKey("/Contents")).isEmpty()) continue;
                QString text;
                QPDFObjectHandle act = a.getKey("/A");
                if (act.isDictionary() && act.getKey("/URI").isString()) {
                    QString uri = QString::fromStdString(act.getKey("/URI").getStringValue());
                    if (uri.startsWith(QLatin1String("mailto:"))) text = tr("Email %1").arg(uri.mid(7));
                    else text = tr("Link to %1").arg(uri);
                } else {
                    QPDFObjectHandle dest = a.getKey("/Dest");
                    if (!dest.isInitialized() || dest.isNull()) dest = act.isDictionary() ? act.getKey("/D") : QPDFObjectHandle::newNull();
                    if (dest.isArray() && dest.getArrayNItems() > 0 && dest.getArrayItem(0).isIndirect()) {
                        const int n = pageNo.value(QString::fromStdString(dest.getArrayItem(0).getObjGen().unparse()), -1);
                        if (n >= 0) text = tr("Go to page %1").arg(n + 1);
                    }
                    if (text.isEmpty()) text = tr("Link");
                }
                a.replaceKey("/Contents", ustr(text));
            }
        }
    });
}

Result setOutline(const QByteArray& in, const QByteArray& password, const QVector<OutlineNode>& outline) {
    return run(in, password, [&](QPDF& pdf) {
        auto pages = QPDFPageDocumentHelper(pdf).getAllPages();
        std::function<int(QPDFObjectHandle, const QVector<OutlineNode>&)> build = [&](QPDFObjectHandle parent, const QVector<OutlineNode>& nodes) {
            QPDFObjectHandle prev;
            int count = 0;
            for (const OutlineNode& n : nodes) {
                if (n.page < 0 || n.page >= int(pages.size())) continue;
                QPDFObjectHandle item = pdf.makeIndirectObject(QPDFObjectHandle::newDictionary());
                item.replaceKey("/Title", ustr(n.title));
                item.replaceKey("/Parent", parent);
                QPDFObjectHandle dest = QPDFObjectHandle::newArray();
                dest.appendItem(pages[size_t(n.page)].getObjectHandle());
                if (n.top >= 0) {
                    dest.appendItem(QPDFObjectHandle::newName("/XYZ"));
                    dest.appendItem(QPDFObjectHandle::newNull());
                    dest.appendItem(QPDFObjectHandle::newReal(n.top, 2));
                    dest.appendItem(QPDFObjectHandle::newNull());
                } else {
                    dest.appendItem(QPDFObjectHandle::newName("/Fit"));
                }
                item.replaceKey("/Dest", dest);
                if (prev.isInitialized()) {
                    prev.replaceKey("/Next", item);
                    item.replaceKey("/Prev", prev);
                } else {
                    parent.replaceKey("/First", item);
                }
                parent.replaceKey("/Last", item);
                const int kids = build(item, n.children);
                if (kids > 0) item.replaceKey("/Count", QPDFObjectHandle::newInteger(-kids));  // closed
                prev = item;
                ++count;
            }
            return count;
        };
        QPDFObjectHandle outlines = pdf.makeIndirectObject(QPDFObjectHandle::newDictionary());
        outlines.replaceKey("/Type", QPDFObjectHandle::newName("/Outlines"));
        const int n = build(outlines, outline);
        outlines.replaceKey("/Count", QPDFObjectHandle::newInteger(n));
        pdf.getRoot().replaceKey("/Outlines", outlines);
        pdf.getRoot().replaceKey("/PageMode", QPDFObjectHandle::newName("/UseOutlines"));
    });
}

Result describeFields(PdfDocument& doc) {
    const QByteArray in = doc.saveToBytes();
    // the label of each field: the text beside it in reading order (before it), or above it
    QHash<QString, QString> labels;
    {
        QHash<int, QVector<layout::Line>> lines;
        for (const auto& f : qpdftools::listFields(in, doc.password())) {
            if (labels.contains(f.name) || f.page < 0) continue;
            if (!lines.contains(f.page)) lines.insert(f.page, layout::pageLines(doc, f.page));
            const QRectF box = doc.pageGeom(f.page).toView(f.rect);
            const layout::Line* best = nullptr;
            double bestDist = 1e9;
            for (const auto& l : lines[f.page]) {
                if (l.rect.intersects(box)) continue;
                const double cy = l.rect.center().y();
                double d = 1e9;
                if (cy > box.top() - 2 && cy < box.bottom() + 2) {  // same row: before the field
                    const double gap = l.rtl ? l.rect.left() - box.right() : box.left() - l.rect.right();
                    if (gap >= -2 && gap < 220) d = gap;
                } else if (l.rect.bottom() <= box.top() + 2 && box.top() - l.rect.bottom() < 30 && l.rect.right() > box.left() - 20 &&
                           l.rect.left() < box.right() + 20) {  // just above
                    d = 40 + (box.top() - l.rect.bottom());
                }
                if (d < bestDist) {
                    bestDist = d;
                    best = &l;
                }
            }
            QString label = best ? best->text : QString();
            label.remove(QRegularExpression(QStringLiteral("[_.:\\s]+$")));
            label.remove(QRegularExpression(QStringLiteral("^[_.:\\s]+")));
            if (label.size() > 120) label = label.left(120);
            if (label.isEmpty()) {
                label = f.name.section('.', -1);
                label.replace('_', ' ');
            }
            labels.insert(f.name, label);
        }
    }
    return run(in, doc.password(), [&](QPDF& pdf) {
        QPDFAcroFormDocumentHelper afdh(pdf);
        for (auto& f : afdh.getFormFields()) {
            if (!str(f.getObjectHandle().getKey("/TU")).isEmpty()) continue;
            const QString name = QString::fromStdString(f.getFullyQualifiedName());
            const QString label = labels.value(name);
            if (!label.isEmpty()) f.getObjectHandle().replaceKey("/TU", ustr(label));
        }
    });
}

// ===================================================================== tags
namespace {

// Elements of one page from its layout, in reading order; `leaves` points at the elements that
// receive content.
QVector<Elem> pageElements(const layout::Page& page, int p) {
    QVector<Elem> out;
    for (int i = 0; i < page.blocks.size(); ++i) {
        const layout::Block& b = page.blocks[i];
        Elem e;
        e.page = p;
        e.rect = b.rect;
        switch (b.kind) {
        case layout::Block::Kind::Heading: e.type = QStringLiteral("H%1").arg(std::clamp(b.level, 1, 6)); break;
        case layout::Block::Kind::Image: e.type = QStringLiteral("Figure"); break;
        case layout::Block::Kind::ListItem: {
            // consecutive items make one list
            if (out.isEmpty() || out.last().type != QLatin1String("L") || i == 0 || page.blocks[i - 1].kind != layout::Block::Kind::ListItem) {
                Elem l;
                l.type = QStringLiteral("L");
                l.page = p;
                out.push_back(l);
            }
            Elem li;
            li.type = QStringLiteral("LI");
            li.page = p;
            Elem body;
            body.type = QStringLiteral("LBody");
            body.page = p;
            body.rect = b.rect;
            li.kids.push_back(body);
            out.last().kids.push_back(li);
            continue;
        }
        case layout::Block::Kind::Table: {
            e.type = QStringLiteral("Table");
            // the column positions of the table: the cells' rectangles are not kept by the
            // layout, so they are rebuilt from the column widths and an even row height
            QVector<double> xs{b.rect.left()};
            QVector<double> widths = b.colWidths;
            if (b.rtl) std::reverse(widths.begin(), widths.end());  // visual order, left to right
            for (double w : widths) xs << xs.last() + w;
            const double rowH = b.rows > 0 ? b.rect.height() / b.rows : b.rect.height();
            for (int r = 0; r < b.rows; ++r) {
                Elem tr;
                tr.type = QStringLiteral("TR");
                tr.page = p;
                for (const layout::TableCell& c : b.cells) {
                    if (c.row != r) continue;
                    Elem cell;
                    cell.type = r == 0 ? QStringLiteral("TH") : QStringLiteral("TD");
                    cell.page = p;
                    const int v0 = b.rtl ? b.cols - c.col - c.colSpan : c.col;  // visual column
                    const double x0 = xs.value(v0, b.rect.left()), x1 = xs.value(v0 + c.colSpan, b.rect.right());
                    cell.rect = QRectF(QPointF(x0, b.rect.top() + r * rowH), QPointF(x1, b.rect.top() + (r + c.rowSpan) * rowH));
                    tr.kids.push_back(cell);
                }
                e.kids.push_back(tr);
            }
            break;
        }
        default: e.type = QStringLiteral("P"); break;
        }
        out.push_back(e);
    }
    return out;
}

void leavesOf(QVector<Elem>& elems, QVector<Elem*>& out) {
    for (Elem& e : elems) {
        if (e.kids.isEmpty()) {
            if (e.type != QLatin1String("L") && e.type != QLatin1String("Table") && e.type != QLatin1String("TR")) out.push_back(&e);
        } else {
            leavesOf(e.kids, out);
        }
    }
}

bool hasContent(const Elem& e) {
    if (!e.mcids.isEmpty()) return true;
    for (const Elem& k : e.kids)
        if (hasContent(k)) return true;
    return false;
}

}  // namespace

Result autoTag(PdfDocument& doc, const QVector<QVector<Elem>>* known) {
    Result r;
    const QByteArray original = doc.saveToBytes();
    PdfDocument::OpenStatus st;
    auto copy = PdfDocument::fromData(original, doc.password(), &st);
    if (!copy) {
        r.error = tr("The document could not be read.");
        return r;
    }
    layout::Options opt;
    opt.images = true;
    opt.tables = true;
    const QVector<layout::Page> laid = known ? QVector<layout::Page>(copy->pageCount()) : analyzeAll(*copy, opt, 2);
    if (g_cancelled) {
        r.error = tr("Cancelled.");
        return r;
    }
    QVector<QVector<Elem>> pagesElems(laid.size());
    QVector<int> mcidCount(laid.size(), 0);
    {
        YERIA_PDFIUM_LOCK;
        for (int p = 0; p < laid.size(); ++p) {
            if (g_progress && !g_progress(int(laid.size()) + p, int(laid.size()) * 2)) {
                r.error = tr("Cancelled.");
                return r;
            }
            pagesElems[p] = known ? known->value(p) : pageElements(laid[p], p);
            QVector<Elem*> leaves;
            leavesOf(pagesElems[p], leaves);
            PageEdit edit(*copy, p);
            auto core = copy->core();
            FPDF_PAGE page = edit.page();
            if (!page) continue;
            const PageGeom geom = core->geom(p);
            const QSizeF ps = geom.viewSize();
            const int n = FPDFPage_CountObjects(page);
            int mcid = 0;
            for (int i = 0; i < n; ++i) {
                FPDF_PAGEOBJECT o = FPDFPage_GetObject(page, i);
                float l, b, rr, t;
                if (!FPDFPageObj_GetBounds(o, &l, &b, &rr, &t)) continue;
                const QRectF vr = geom.toView(QRectF(QPointF(l, b), QPointF(rr, t)).normalized());
                const QPointF c = vr.center();
                const int type = FPDFPageObj_GetType(o);
                Elem* best = nullptr;
                if (known) {  // everything inside a drawing or a formula is a part of it, also its lines
                    for (Elem* e : leaves) {
                        const bool drawing = e->type == QLatin1String("Figure") || e->type == QLatin1String("Formula");
                        if (!drawing && type != FPDF_PAGEOBJ_TEXT && type != FPDF_PAGEOBJ_IMAGE) continue;
                        if (e->rect.adjusted(-0.5, -0.5, 0.5, 0.5).contains(c) && (!best || e->rect.width() * e->rect.height() < best->rect.width() * best->rect.height())) best = e;
                    }
                }
                const bool content = !known && (type == FPDF_PAGEOBJ_TEXT || type == FPDF_PAGEOBJ_IMAGE ||
                                     (type == FPDF_PAGEOBJ_FORM && vr.width() * vr.height() < 0.5 * ps.width() * ps.height()));
                if (content) {
                    double bestArea = 1e18, bestDist = 1e18;
                    for (Elem* e : leaves) {
                        const bool figure = e->type == QLatin1String("Figure");
                        if ((type == FPDF_PAGEOBJ_IMAGE) != figure && type != FPDF_PAGEOBJ_FORM) continue;
                        const QRectF er = e->rect.adjusted(-2, -2, 2, 2);
                        if (er.contains(c)) {
                            const double area = er.width() * er.height();
                            if (area < bestArea) {
                                bestArea = area;
                                best = e;
                            }
                        } else if (bestArea == 1e18 && type == FPDF_PAGEOBJ_TEXT) {
                            const double dx = std::max({er.left() - c.x(), 0.0, c.x() - er.right()});
                            const double dy = std::max({er.top() - c.y(), 0.0, c.y() - er.bottom()});
                            const double d = dx + dy;
                            if (d < 30 && d < bestDist) {
                                bestDist = d;
                                best = e;
                            }
                        }
                    }
                }
                if (best) {
                    FPDF_PAGEOBJECTMARK m = FPDFPageObj_AddMark(o, best->type.toLatin1().constData());
                    if (m && FPDFPageObjMark_SetIntParam(core->doc, o, m, "MCID", mcid)) {
                        edit.mark(o, best->type.toLatin1(), mcid);
                        best->mcids.push_back(mcid++);
                    }
                } else {
                    // lines, frames, backgrounds, watermarks: not read out
                    FPDFPageObj_AddMark(o, "Artifact");
                    edit.mark(o, "Artifact", -1);
                }
            }
            mcidCount[p] = mcid;
            edit.commit();
        }
    }
    const QByteArray marked = copy->saveToBytes();
    copy.reset();
    const QString lang = guessLanguage(doc);
    return run(marked, doc.password(), [&](QPDF& pdf) {
        QPDFObjectHandle root = pdf.getRoot();
        auto pages = QPDFPageDocumentHelper(pdf).getAllPages();
        QPDFObjectHandle treeRoot = pdf.makeIndirectObject(QPDFObjectHandle::newDictionary());
        treeRoot.replaceKey("/Type", QPDFObjectHandle::newName("/StructTreeRoot"));
        QPDFObjectHandle document = pdf.makeIndirectObject(QPDFObjectHandle::newDictionary());
        document.replaceKey("/Type", QPDFObjectHandle::newName("/StructElem"));
        document.replaceKey("/S", QPDFObjectHandle::newName("/Document"));
        document.replaceKey("/P", treeRoot);
        QPDFObjectHandle docKids = QPDFObjectHandle::newArray();
        QPDFObjectHandle nums = QPDFObjectHandle::newArray();
        for (int p = 0; p < pagesElems.size() && p < int(pages.size()); ++p) {
            QPDFObjectHandle pageObj = pages[size_t(p)].getObjectHandle();
            QVector<QPDFObjectHandle> owner(mcidCount[p]);
            std::function<void(const Elem&, QPDFObjectHandle, QPDFObjectHandle)> make = [&](const Elem& e, QPDFObjectHandle parent, QPDFObjectHandle kidsOut) {
                if (!hasContent(e)) return;
                QPDFObjectHandle d = pdf.makeIndirectObject(QPDFObjectHandle::newDictionary());
                d.replaceKey("/Type", QPDFObjectHandle::newName("/StructElem"));
                d.replaceKey("/S", QPDFObjectHandle::newName(("/" + e.type).toStdString()));
                d.replaceKey("/P", parent);
                d.replaceKey("/Pg", pageObj);
                if (e.type == QLatin1String("TH")) {
                    QPDFObjectHandle a = QPDFObjectHandle::newDictionary();
                    a.replaceKey("/O", QPDFObjectHandle::newName("/Table"));
                    a.replaceKey("/Scope", QPDFObjectHandle::newName("/Column"));
                    d.replaceKey("/A", a);
                }
                if (!e.alt.isEmpty()) d.replaceKey("/Alt", ustr(e.alt));
                QPDFObjectHandle k = QPDFObjectHandle::newArray();
                for (int id : e.mcids) {
                    k.appendItem(QPDFObjectHandle::newInteger(id));
                    if (id < owner.size()) owner[id] = d;
                }
                for (const Elem& kid : e.kids) make(kid, d, k);
                d.replaceKey("/K", k);
                kidsOut.appendItem(d);
            };
            for (const Elem& e : pagesElems[p]) make(e, document, docKids);
            QPDFObjectHandle arr = QPDFObjectHandle::newArray();
            for (const QPDFObjectHandle& o : owner) arr.appendItem(o.isInitialized() ? o : QPDFObjectHandle::newNull());
            nums.appendItem(QPDFObjectHandle::newInteger(p));
            nums.appendItem(pdf.makeIndirectObject(arr));
            pageObj.replaceKey("/StructParents", QPDFObjectHandle::newInteger(p));
            pageObj.replaceKey("/Tabs", QPDFObjectHandle::newName("/S"));
        }
        document.replaceKey("/K", docKids);
        treeRoot.replaceKey("/K", document);
        QPDFObjectHandle parentTree = pdf.makeIndirectObject(QPDFObjectHandle::newDictionary());
        parentTree.replaceKey("/Nums", nums);
        treeRoot.replaceKey("/ParentTree", parentTree);
        treeRoot.replaceKey("/ParentTreeNextKey", QPDFObjectHandle::newInteger(pagesElems.size()));
        root.replaceKey("/StructTreeRoot", treeRoot);
        QPDFObjectHandle mi = QPDFObjectHandle::newDictionary();
        mi.replaceKey("/Marked", QPDFObjectHandle::newBool(true));
        root.replaceKey("/MarkInfo", mi);
        if (str(root.getKey("/Lang")).isEmpty() && !lang.isEmpty()) root.replaceKey("/Lang", ustr(lang));
    });
}


bool isAutomatic(Fix fix) { return fix != Fix::None && fix != Fix::Ocr && fix != Fix::Security; }

Result applyFix(PdfDocument& doc, Fix fix, const QString& value) {
    const QByteArray in = doc.saveToBytes();
    switch (fix) {
    case Fix::Title: return setTitle(in, doc.password(), value.isEmpty() ? suggestTitle(doc) : value);
    case Fix::Language: {
        const QString lang = value.isEmpty() ? guessLanguage(doc) : value;
        return setLanguage(in, doc.password(), lang.isEmpty() ? QStringLiteral("en-US") : lang);
    }
    case Fix::TabOrder: return setTabOrder(in, doc.password());
    case Fix::FieldTooltips: return describeFields(doc);
    case Fix::LinkText: return describeLinks(in, doc.password());
    case Fix::Bookmarks: {
        const QVector<OutlineNode> outline = headingsOutline(doc);
        if (outline.isEmpty()) {
            Result r;
            r.error = tr("No headings were found to make bookmarks from.");
            return r;
        }
        return setOutline(in, doc.password(), outline);
    }
    case Fix::Tags: return autoTag(doc);
    default: break;
    }
    Result r;
    r.error = tr("This cannot be fixed automatically.");
    return r;
}

Result fixAll(PdfDocument& doc, const Report& report, const QString& title) {
    // tags first: they also set the language and the tab order
    QVector<Fix> order{Fix::Tags, Fix::Title, Fix::Language, Fix::TabOrder, Fix::FieldTooltips, Fix::LinkText, Fix::Bookmarks};
    QSet<int> wanted;
    for (const Item& it : report.items)
        if (it.status == Status::Failed && isAutomatic(it.fix)) wanted.insert(int(it.fix));
    Result r;
    QByteArray bytes = doc.saveToBytes();
    std::unique_ptr<PdfDocument> cur;
    PdfDocument* d = &doc;
    for (Fix f : order) {
        if (!wanted.contains(int(f))) continue;
        Result step = applyFix(*d, f, f == Fix::Title ? title : QString());
        if (!step.ok()) {
            r.warnings << step.error;
            continue;
        }
        bytes = step.data;
        PdfDocument::OpenStatus st;
        auto next = PdfDocument::fromData(bytes, doc.password(), &st);
        if (!next) {
            r.error = tr("The document could not be read.");
            return r;
        }
        next->setFilePath(doc.filePath());
        cur = std::move(next);
        d = cur.get();
    }
    r.data = bytes;
    return r;
}

}  // namespace yeria::access
