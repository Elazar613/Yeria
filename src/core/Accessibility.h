// Yeria - checking a PDF for accessibility (people who use screen readers, magnifiers or the
// keyboard), the way Acrobat's "Accessibility check" does, and fixing what can be fixed
// automatically: title, language, tab order, form field descriptions, link descriptions,
// bookmarks and tags (structure).
#pragma once

#include <QRectF>
#include "core/PdfDocument.h"
#include "core/QpdfTools.h"

#include <QString>
#include <QVector>

#include <functional>

namespace yeria::access {

enum class Status { Passed, Failed, Manual, NotApplicable };

enum class Fix {
    None,
    Title,          // set a title and show it in the window title
    Language,       // set the document language
    TabOrder,       // tab order follows the document structure
    FieldTooltips,  // describe form fields from their labels
    LinkText,       // describe links
    Bookmarks,      // bookmarks from the headings
    Tags,           // add tags (structure) from the page layout
    Ocr,            // scanned pages: recognize text
    Security,       // the security settings block screen readers
};

struct Item {
    QString id;        // stable name, e.g. "title"
    QString category;  // Document, Page content, Forms, Alternate text, Tables, Lists, Headings
    QString name;
    QString detail;    // what was found, or how to check it by hand
    Status status = Status::Passed;
    Fix fix = Fix::None;
};

struct Report {
    QVector<Item> items;
    int passed = 0, failed = 0, manual = 0;
};

Report check(PdfDocument& doc);

// helpers for the fixes
QString guessLanguage(PdfDocument& doc);  // BCP 47 ("he-IL", "en-US", "ru-RU", "ar") or empty
QString suggestTitle(PdfDocument& doc);
QVector<OutlineNode> headingsOutline(PdfDocument& doc);  // bookmarks from the headings

// fixes on the saved document (bytes in, bytes out)
qpdftools::Result setTitle(const QByteArray& in, const QByteArray& password, const QString& title);
qpdftools::Result setLanguage(const QByteArray& in, const QByteArray& password, const QString& lang);
qpdftools::Result setTabOrder(const QByteArray& in, const QByteArray& password);
qpdftools::Result describeLinks(const QByteArray& in, const QByteArray& password);
qpdftools::Result setOutline(const QByteArray& in, const QByteArray& password, const QVector<OutlineNode>& outline);
// Form fields without a description get the text next to them (their label), else their name.
qpdftools::Result describeFields(PdfDocument& doc);
// Tags the document from its layout (headings, paragraphs, lists, tables, pictures; page
// decoration as artifacts), so screen readers know its structure and reading order. Also sets
// the language when missing and the tab order. For documents without tags.
// One structure element: a leaf holds content of its page, others hold kids.
struct Elem {
    QString type;  // P, H1, L, LI, LBody, Table, TR, TH, TD, Figure ...
    int page = -1;
    QRectF rect;  // view coordinates (leaves)
    QString alt;
    QVector<int> mcids;
    QVector<Elem> kids;
};
// `known`: the elements of each page, when it is known what they are (a document written in Yeria); else they are guessed
qpdftools::Result autoTag(PdfDocument& doc, const QVector<QVector<Elem>>* known = nullptr);
// Long documents take a while to tag: progress(done, total) is called along the way (on the
// calling thread); returning false cancels. Empty: no progress.
void setProgress(std::function<bool(int done, int total)> progress);

// One automatic fix (not OCR or security); `value` is the title or language (empty: the suggestion).
qpdftools::Result applyFix(PdfDocument& doc, Fix fix, const QString& value = {});
// Every automatic fix the report asks for, as one change. `title` empty: the suggestion.
qpdftools::Result fixAll(PdfDocument& doc, const Report& report, const QString& title = {});
bool isAutomatic(Fix fix);

}  // namespace yeria::access
