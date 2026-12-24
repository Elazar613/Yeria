// Yeria - changing something on a page without touching the rest of it.
//
// PDFium writes a page's whole content anew when one object on it changes, and loses things on the
// way: letter spacing, colours of some colour spaces, characters of some fonts. So its result is
// used only for the new objects; in the page's own content just the changed objects are cut out,
// moved or marked, and every other byte stays as it was. The page is then drawn and compared with
// how it looked before: if something far from the change looks different, the change is refused.
//
//   doc.checkpoint(...);
//   PageEdit e(doc, page);          // before the change (then use doc.core(), not an older one)
//   ... e.remove() / FPDFPage_InsertObject / FPDFPageObj_Transform on e.page() ...
//   e.commit();                     // instead of FPDFPage_GenerateContent + closePage
//   doc.notifyPageChanged(page);    // puts the page together (so does saving the document)
#pragma once

#include <QByteArray>
#include <QHash>
#include <QImage>
#include <QMap>
#include <QRectF>
#include <QSet>
#include <QTransform>
#include <QVector>

#include <map>
#include <memory>

#include <fpdf_edit.h>

class QPDF;

namespace yeria {

class PdfDocument;

// What was done to a page since it was last put together
struct PageChange {
    struct Object {
        int type = 0;
        QTransform m;      // from the object to the page
        bool hasMatrix = false;
        QRectF box;        // PDF coordinates
    };
    struct Letters {                  // of a text object that is taken off in part
        QVector<bool> keep;           // in the order they are written
        QVector<QPointF> at;          // where each begins (PDF coordinates)
    };
    int page = 0;
    QVector<Object> before;           // the page's objects, in drawing order
    QSet<int> removed;                // indices in `before`
    QMap<int, Letters> cut;           // among the removed: letters of them that stay
    QMap<int, QTransform> moved;      // the change, in page space
    QMap<int, QByteArray> marks;      // "/P <</MCID 3>> BDC", put around the object
    QMap<int, int> images;            // a picture with new pixels: its index among the objects now
    bool dropSpelledText = false;     // remove ActualText, Alt and E written inside the content
    bool mustApply = false;           // never refused (redaction)
    bool reordered = false;
    int added = 0;                    // new objects
    QVector<int> like;                // of each new object: one in `before` with the same font (-1: none, or not text)
    int newStreams = 0;               // streams PDFium added after the page's own
    QVector<QRectF> touched;          // where a difference is expected (PDF coordinates)
    QImage picture;                   // how the page looked
};

// A page while it is being changed
struct OpenPage {
    FPDF_PAGE page = nullptr;
    bool insertOnly = false, dropSpelled = false, must = false;
    QVector<PageChange::Object> before;
    QHash<FPDF_PAGEOBJECT, int> at;
    QHash<FPDF_PAGEOBJECT, QByteArray> marks;
    QMap<int, PageChange::Letters> cut;
    QSet<FPDF_PAGEOBJECT> images;
    QImage picture;
    QVector<FPDF_PAGEOBJECT> gone;
    ~OpenPage();
};

// (While the document gathers changes - PdfDocument::setGathering - the page stays open after commit():
// the next PageEdit goes on with it, and it is written once, by flushPageEdits.)
class PageEdit {
public:
    // insertOnly: nothing that is on the page is removed or changed
    PageEdit(PdfDocument& doc, int page, bool insertOnly = false);
    PageEdit(const PageEdit&) = delete;
    PageEdit& operator=(const PageEdit&) = delete;
    FPDF_PAGE page() const { return m->page; }
    // Takes an object off the page. (Always this way: an object that is destroyed at once may leave its
    // address to a new one, which would then be taken for it.)
    bool remove(FPDF_PAGEOBJECT o);
    // Takes only some letters of a text off the page (see pagecontent::letterCounts: it must have as many)
    bool cut(FPDF_PAGEOBJECT text, const PageChange::Letters& letters);
    void imageChanged(FPDF_PAGEOBJECT o) { m->images << o; }
    void mark(FPDF_PAGEOBJECT o, const QByteArray& tag, int mcid);  // mcid -1: none
    void dropSpelledText() { m->dropSpelled = true; }
    void mustApply() { m->must = true; }
    bool commit();

private:
    friend class PdfDocument;
    PageEdit(PdfDocument& doc, int page, std::shared_ptr<OpenPage> open) : m_doc(doc), m_index(page), m(std::move(open)) {}
    bool write();
    PdfDocument& m_doc;
    int m_index;
    std::shared_ptr<OpenPage> m;
};

namespace pagecontent {

enum class How { Exact, AsPdfium, Unchanged };

// Puts the pages together: `before` is the document before PDFium wrote the changed pages, `after`
// the same document with them written by PDFium. `how` says it for each page; a page whose content
// could not be followed is changed there to AsPdfium. Empty: failed.
QByteArray merge(const QByteArray& before, const QByteArray& after, const QByteArray& password, const QMap<int, PageChange>& changes,
                 QMap<int, How>* how);

// `file` (which `pdf` was read from, not encrypted) with some objects written anew after its end, an incremental
// update: quick for a big document, and earlier signatures still cover their own version of it. Empty: failed.
QByteArray append(const QByteArray& file, QPDF& pdf, const std::map<int, QByteArray>& objects);

// How many letters each object of a page is written with (0: not text, or its writing is not known).
// Empty: the page's content cannot be followed. `bytes`: the document as saved now.
QVector<int> letterCounts(const QByteArray& bytes, const QByteArray& password, int page, FPDF_PAGE p);

// Can the objects PDFium sees on every page be found in its content? (for tests) Returns the pages where not.
QStringList unmatchedPages(PdfDocument& doc);

}  // namespace pagecontent

}  // namespace yeria
