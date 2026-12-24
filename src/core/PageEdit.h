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

#include <fpdf_edit.h>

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
    int page = 0;
    QVector<Object> before;           // the page's objects, in drawing order
    QSet<int> removed;                // indices in `before`
    QMap<int, QTransform> moved;      // the change, in page space
    QMap<int, QByteArray> marks;      // "/P <</MCID 3>> BDC", put around the object
    QMap<int, int> images;            // a picture with new pixels: its index among the objects now
    bool dropSpelledText = false;     // remove ActualText, Alt and E written inside the content
    bool mustApply = false;           // never refused (redaction)
    bool reordered = false;
    int newStreams = 0;               // streams PDFium added after the page's own
    QVector<QRectF> touched;          // where a difference is expected (PDF coordinates)
    QImage picture;                   // how the page looked
};

class PageEdit {
public:
    // insertOnly: nothing that is on the page is removed or changed
    PageEdit(PdfDocument& doc, int page, bool insertOnly = false);
    ~PageEdit();
    PageEdit(const PageEdit&) = delete;
    PageEdit& operator=(const PageEdit&) = delete;
    FPDF_PAGE page() const { return m_page; }
    // Takes an object off the page. (Always this way: an object that is destroyed at once may leave its
    // address to a new one, which would then be taken for it.)
    bool remove(FPDF_PAGEOBJECT o);
    void imageChanged(FPDF_PAGEOBJECT o) { m_images << o; }
    void mark(FPDF_PAGEOBJECT o, const QByteArray& tag, int mcid);  // mcid -1: none
    void dropSpelledText() { m_dropSpelled = true; }
    void mustApply() { m_must = true; }
    bool commit();

private:
    PdfDocument& m_doc;
    int m_index;
    FPDF_PAGE m_page = nullptr;
    bool m_insertOnly, m_dropSpelled = false, m_must = false;
    QVector<PageChange::Object> m_before;
    QHash<FPDF_PAGEOBJECT, int> m_at;
    QHash<FPDF_PAGEOBJECT, QByteArray> m_marks;
    QSet<FPDF_PAGEOBJECT> m_images;
    QImage m_picture;
    QVector<FPDF_PAGEOBJECT> m_gone;
};

namespace pagecontent {

enum class How { Exact, AsPdfium, Unchanged };

// Puts the pages together: `before` is the document before PDFium wrote the changed pages, `after`
// the same document with them written by PDFium. `how` says it for each page; a page whose content
// could not be followed is changed there to AsPdfium. Empty: failed.
QByteArray merge(const QByteArray& before, const QByteArray& after, const QByteArray& password, const QMap<int, PageChange>& changes,
                 QMap<int, How>* how);

// Can the objects PDFium sees on every page be found in its content? (for tests) Returns the pages where not.
QStringList unmatchedPages(PdfDocument& doc);

}  // namespace pagecontent

}  // namespace yeria
