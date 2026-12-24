// Yeria - PDF document model (wraps PDFium).
#pragma once

#include <QColor>
#include <QHash>
#include <QMap>
#include <QSet>
#include <QImage>
#include <QObject>
#include <QPointF>
#include <QRectF>
#include <QSizeF>
#include <QStringList>
#include <QTransform>
#include <QVector>

#include <functional>
#include <memory>

#include <fpdf_formfill.h>
#include <fpdf_text.h>
#include <fpdfview.h>

namespace yeria {

// Geometry of a page. "View" coordinates are PDF points with a top-left
// origin in the page's displayed orientation (after /Rotate).
struct PageGeom {
    QRectF box;    // effective crop box in PDF user space
    int rot = 0;   // quarter turns clockwise (0..3)

    QSizeF viewSize() const;
    QPointF toView(QPointF pdf) const;
    QPointF toPdf(QPointF view) const;
    QRectF toView(const QRectF& pdfRect) const;
    QRectF toPdf(const QRectF& viewRect) const;
    // Affine matrix mapping a "stamp" coordinate system (origin bottom-left of
    // viewRect, y up, upright in display) into PDF user space.
    void stampMatrix(const QRectF& viewRect, double m[6]) const;
};

struct OutlineNode {
    QString title;
    int page = -1;
    double top = -1;  // where on the page it points to: PDF user space y, -1 for the whole page
    QVector<OutlineNode> children;
};

struct SearchHit {
    int page = -1;
    int charIndex = 0;
    int charCount = 0;
    QVector<QRectF> rects;  // view coordinates
    QString line;           // found in the line as it is read (charIndex -1): that line
};

struct AnnotInfo {
    int index = -1;
    int subtype = 0;
    QRectF rect;  // view coordinates
    QString contents;
    QString author;
    QString modified;
    QColor color;
    QString layer;  // a text box added by Yeria: its style (see tools::addTextBox); empty for other annotations
    int replyTo = -1;           // the annotation it answers or is a part of
    bool group = false;         // ... a part of it (the strike-out of a replacement)
    QString state, stateModel;  // not a reply in words but a tick ("Marked", "Completed" ...)
    QString name, created;
};

struct FormFieldInfo {
    int page = -1;
    int annotIndex = -1;  // the widget on its page
    QString name;         // full field name
    QString label;        // the description (tooltip, what a screen reader says); may be empty
    int type = 0;         // FPDF_FORMFIELD_* (text, check box, radio button, combo box ...)
    QString value;
    bool checked = false;  // check box / radio button
    QRectF rect;           // view coordinates
};

struct LinkInfo {
    QRectF rect;  // view coordinates
    int destPage = -1;
    QString uri;
};

struct PageObjectInfo {
    int index = -1;
    int type = 0;  // FPDF_PAGEOBJ_*
    QRectF rect;   // view coordinates
};

struct AttachmentInfo {
    int index = -1;
    QString name;
    qint64 size = -1;
};

struct FormInfo;
struct PageChange;
struct OpenPage;

// Owns the PDFium handles. Shared with the render thread so that rendering
// can safely finish even if the document is closed or reloaded meanwhile.
class PdfCore {
public:
    ~PdfCore();
    FPDF_DOCUMENT doc = nullptr;
    FPDF_FORMHANDLE form = nullptr;
    QByteArray data;  // must outlive doc
    std::unique_ptr<FormInfo> formInfo;
    QHash<int, FPDF_PAGE> pages;
    QHash<int, FPDF_TEXTPAGE> textPages;
    std::function<void(int)> onInvalidate;  // form repaint request (page index)
    std::function<void()> onFormChange;

    FPDF_PAGE page(int index);
    FPDF_TEXTPAGE textPage(int index);
    int indexOfPage(FPDF_PAGE p) const;
    void closePage(int index);
    void closeText(int index);  // only its text (the page was changed)
    void closeAllPages();
    PageGeom geom(int index);
    // clip: a sub-rectangle of the page in device pixels at `scale` (empty = whole page),
    // used for sharp rendering of just the visible part at high zoom.
    QImage render(int index, double scale, bool annots = true, bool forms = true, bool grayscale = false,
                  const QRect& clip = QRect());
    void setupForms();
};

class PdfDocument : public QObject {
    Q_OBJECT
public:
    enum class OpenStatus { Ok, FileError, FormatError, PasswordRequired, SecurityError, Unknown };

    static std::unique_ptr<PdfDocument> open(const QString& path, const QByteArray& password, OpenStatus* status);
    static std::unique_ptr<PdfDocument> fromData(const QByteArray& data, const QByteArray& password, OpenStatus* status);
    static std::unique_ptr<PdfDocument> createEmpty();
    ~PdfDocument() override;

    std::shared_ptr<PdfCore> core() const { return m_core; }
    FPDF_DOCUMENT handle() const { return m_core->doc; }

    QString filePath() const { return m_path; }
    void setFilePath(const QString& p);
    // name shown (and offered when saving) for a document that has no file yet, e.g. a converted one
    void setSuggestedName(const QString& n) { m_suggestedName = n; }
    QString displayName() const;
    QByteArray password() const { return m_password; }

    // ---- information
    int pageCount() const;
    PageGeom pageGeom(int page) const;
    QSizeF pageSize(int page) const { return pageGeom(page).viewSize(); }
    QSizeF pageSizeQuick(int page) const;  // without loading the page (for layout)
    int pageRotation(int page) const;
    QString pageLabel(int page) const;
    QString metadata(const QString& key) const;  // Title, Author, Subject, Keywords, Creator, Producer, CreationDate, ModDate
    int fileVersion() const;
    bool isEncrypted() const;
    unsigned long permissions() const;
    int securityRevision() const;
    bool isTagged() const;
    bool hasForm() const;
    int formType() const;
    QVector<OutlineNode> outline() const;
    QVector<LinkInfo> links(int page) const;
    QVector<AttachmentInfo> attachments() const;
    QByteArray attachmentData(int index) const;
    int signatureCount() const;

    QImage render(int page, double scale, bool annots = true) const;

    // ---- text
    QString pageText(int page) const;  // as PDFium orders it (its indices are those of charIndexAt, textRange ...)
    // The text as a person reads it: in a Hebrew or Arabic line PDFium puts brackets, colons and numbers
    // on the wrong side. For copying, exporting and AI. `readableRange`: the words of a selection.
    QString readableText(int page) const;
    // As a book: is it bound on the right (Hebrew), and does the file ask to be shown as two pages, with
    // the first one alone (a cover)? `rtl` when nothing in the document tells: `usual`.
    struct Book {
        bool rtl = false, twoPages = false, cover = false;
    };
    Book book(bool usual) const;
    QString readableRange(int page, int start, int count) const;
    int charCount(int page) const;
    int charIndexAt(int page, QPointF viewPos, double tolerance = 4.0) const;
    QVector<QRectF> textRects(int page, int start, int count) const;
    QString textInRects(int page, const QVector<QRectF>& rects, const QRectF& within) const;  // the letters of a word that are in `rects`
    QString textRange(int page, int start, int count) const;
    QVector<SearchHit> search(const QString& query, bool matchCase, bool wholeWord, int onlyPage = -1) const;

    // ---- forms (view forwards input)
    bool formMouseDown(int page, QPointF viewPos, int modifiers);
    bool formMouseUp(int page, QPointF viewPos, int modifiers);
    bool formMouseMove(int page, QPointF viewPos, int modifiers);
    bool formDoubleClick(int page, QPointF viewPos, int modifiers);
    bool formKeyDown(int page, int vkey, int modifiers);
    bool formKeyUp(int page, int vkey, int modifiers);
    bool formChar(int page, uint ch, int modifiers);
    // Tab in a form: the next (or previous) field in reading order, on this page or the next ones.
    // Returns the page of the field that has the focus now (-1: there are no fields); `rect` gets it.
    int focusNextField(bool forward, QRectF* rect = nullptr);
    bool formHasFocus() const;
    void formKillFocus();
    // ---- filling forms without a window (tools, automation)
    QVector<FormFieldInfo> formFields() const;
    // types `value` into a text field or chooses it in a list; for a check box or radio button
    // "yes"/"on"/"1"/"true"/"x"/"v" (or the button's own value) checks it, anything else unchecks it
    bool setFormFieldValue(int page, int annotIndex, const QString& value);
    int formFieldTypeAt(int page, QPointF viewPos) const;  // -1 none
    void setFormHighlight(bool on);

    // ---- annotations
    QVector<AnnotInfo> annotations(int page) const;
    int annotationAt(int page, QPointF viewPos) const;
    bool addMarkup(int page, int subtype, const QVector<QRectF>& viewRects, const QColor& color, const QString& contents = {});
    bool addInk(int page, const QVector<QVector<QPointF>>& strokes, const QColor& color, double width);
    bool addShape(int page, int subtype, const QRectF& viewRect, const QColor& stroke, const QColor& fill, double width);
    bool addNote(int page, QPointF viewPos, const QString& text, const QColor& color);
    bool removeAnnotation(int page, int index);
    bool setAnnotationContents(int page, int index, const QString& text);
    bool setAnnotationColor(int page, int index, const QColor& color);
    // Moves (or resizes) an annotation; its appearance is stretched to the new place.
    bool setAnnotationRect(int page, int index, const QRectF& viewRect);
    // A text box as a layer above the page: a stamp annotation whose appearance is page 0 of
    // `appearancePdf`, keeping the text and its style so it can be edited, moved and resized.
    // Replaces annotation `replace` when it is not -1. Returns the new annotation's index.
    int addTextLayer(int page, const QRectF& viewRect, const QByteArray& appearancePdf, const QString& text, const QString& style, int replace,
                     const QString& undoLabel);
    void setAuthor(const QString& a) { m_author = a; }
    QString author() const { return m_author; }

    // ---- page objects
    QVector<PageObjectInfo> pageObjects(int page) const;
    int pageObjectAt(int page, QPointF viewPos) const;
    bool removePageObject(int page, int index);
    bool translatePageObject(int page, int index, QPointF viewDelta);
    // put the object in `viewRect` (moved and stretched to fill it)
    bool placePageObject(int page, int index, const QRectF& viewRect);
    // turn by quarter turns (positive: clockwise on the screen) and/or mirror, about its middle
    bool turnPageObject(int page, int index, int quarterTurns, bool flipHorizontal = false, bool flipVertical = false);
    // to the front of the page (drawn last) or to the back; returns the object's new index
    int restackPageObject(int page, int index, bool toFront);
    // several objects at once (a line of text is often one object per word or letter), as one
    // undo step: `view` is a change in view coordinates (move, stretch, turn, mirror ...)
    bool transformPageObjects(int page, const QVector<int>& indices, const QTransform& view, const QString& undoLabel);
    bool removePageObjects(int page, QVector<int> indices);
    // to the front or the back, keeping their order among themselves; returns their new indices
    QVector<int> restackPageObjects(int page, const QVector<int>& indices, bool toFront);
    // a picture on the page: its pixels, and putting another picture in its place (same box)
    QImage pageObjectImage(int page, int index) const;
    // the picture of a picture layer (an annotation drawn with a picture), or a null image
    QImage annotationImage(int page, int index) const;
    bool replacePageObjectImage(int page, int index, const QImage& image);

    // ---- structure (implemented in PageOps.cpp)
    bool rotatePages(const QList<int>& pages, int quarterTurns);
    bool deletePages(QList<int> pages);
    bool insertBlankPage(int at, QSizeF sizePt);
    bool importPages(const PdfDocument& src, const QList<int>& srcPages, int at);
    bool movePages(QList<int> pages, int dest);
    bool setCropBox(const QList<int>& pages, const QRectF& viewRect);
    bool flattenPages(const QList<int>& pages);
    bool addAttachment(const QString& name, const QByteArray& data);
    bool removeAttachment(int index);
    bool nUp(int cols, int rows, QSizeF sheetPt);
    std::unique_ptr<PdfDocument> extractPages(const QList<int>& pages) const;
    // A booklet to print on both sides and fold in the middle: two pages on each side of a
    // sheet in folding order, blank pages added to a multiple of four. rightToLeft: bound on
    // the right (Hebrew), page 1 on the right half of the cover.
    std::unique_ptr<PdfDocument> booklet(bool rightToLeft, QSizeF sheetPt) const;
    // The order of the pages on the sheet sides (-1: a blank page), for a document of n pages
    static QList<int> bookletOrder(int n, bool rightToLeft);

    // ---- persistence and history
    QByteArray saveToBytes(bool removeSecurity = false) const;
    // the same for a copy kept in the background: a form field being typed in keeps the cursor (what
    // was typed in it so far may be missing from the copy)
    QByteArray bytesWhileTyping();
    bool save(QString* error = nullptr);
    bool saveAs(const QString& path, QString* error = nullptr);
    bool isModified() const { return m_modified; }
    void setModified(bool m);
    bool reloadFromBytes(const QByteArray& data, const QByteArray& password = {});

    void checkpoint(const QString& label);  // call before any modification
    QByteArray checkpointBytes(const QString& label);  // the same; returns the document as it is now
    // other bytes for the same pages (say notifyPageChanged for each page that is different)
    bool replaceBytes(const QByteArray& data) { return reloadQuietly(data); }
    // the document is now exactly these bytes, until the next change (the next step back is taken from them at once)
    void bytesAre(const QByteArray& data) { m_fresh = data; }
    void forgetHistory();  // the file was read again: older states are not those of this file
    // many changes as one undo step: one checkpoint now, none more until endUndoGroup
    void beginUndoGroup(const QString& label) {
        if (m_undoGroup == 0) checkpoint(label);
        ++m_undoGroup;
    }
    void endUndoGroup() {
        if (m_undoGroup > 0) --m_undoGroup;
    }
    bool canUndo() const { return !m_undo.isEmpty(); }
    bool canRedo() const { return !m_redo.isEmpty(); }
    QString undoLabel() const { return m_undoLabels.isEmpty() ? QString() : m_undoLabels.last(); }
    QString redoLabel() const { return m_redoLabels.isEmpty() ? QString() : m_redoLabels.last(); }
    bool undo();
    bool redo();

    void notifyPageChanged(int page);  // content of one page changed
    // puts pages changed through PageEdit together (saving and notifyPageChanged do it by themselves);
    // false: a change was refused, because it would have spoiled the rest of the page
    bool flushPageEdits();
    // While on (inside an undo group), changed pages wait to be put together until flushPageEdits: many pages
    //    // in one go, each written once however many changes it has.
    void setGathering(bool on) {
        flushPageEdits();
        m_gathering = on;
    }
    bool isOpen(int page) const { return m_openPages.contains(page); }  // has changes that are not written yet
    QSet<int> refusedPages() const { return m_refused; }  // of the last flushPageEdits
    void notifyStructureChanged();     // page count/order/sizes changed

signals:
    void pageChanged(int page);
    void structureChanged();
    void modifiedChanged(bool modified);
    void historyChanged();
    void editRefused();  // the page was left as it was
    void formInvalidated(int page);

private:
    friend class PageEdit;
    PdfDocument();
    QByteArray rawBytes(bool removeSecurity = false) const;
    bool reloadQuietly(const QByteArray& data);
    bool load(const QByteArray& data, const QByteArray& password, OpenStatus* status);
    static OpenStatus statusFromError(unsigned long err);

    std::shared_ptr<PdfCore> m_core;
    QString m_path;
    QString m_suggestedName;
    QByteArray m_password;
    QString m_author;
    bool m_modified = false;
    bool m_keepFocus = false;
    QSet<QPair<int, int>> m_turnBrackets;  // form fields with Hebrew and brackets, as PDFium drew them
    void noteTyped(int page, int annotIndex);
    void showTurnedBrackets();
    QPair<int, int> m_typed{-1, -1};       // the field being typed in: page, annotation
    bool m_formTyping = false;  // an undo step was taken for the typing in the focused field
    int m_formRtl = -1;         // the fields are read right to left (-1: not known yet)
    int m_undoGroup = 0;
    QByteArray m_fresh;  // see bytesAre
    QMap<int, PageChange> m_pageChanges;  // pages waiting to be put together
    QByteArray m_beforeEdits;             // the document before them
    bool m_flushing = false, m_gathering = false;
    QSet<int> m_refused;
    QMap<int, std::shared_ptr<OpenPage>> m_openPages;  // while gathering
    QVector<QByteArray> m_undo, m_redo;
    int m_cleanUndo = 0;  // how many undo steps there were when the file was opened or saved (-1: that state is gone)
    QStringList m_undoLabels, m_redoLabels;
};

QString annotSubtypeName(int subtype);

}  // namespace yeria
