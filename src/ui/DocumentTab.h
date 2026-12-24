// Yeria - one open document (view + sidebar + search).
#pragma once

#include "core/PdfDocument.h"
#include "ui/PdfView.h"

#include <QDateTime>
#include <QFutureWatcher>
#include <QImage>
#include <QWidget>

#include <memory>

class QCheckBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSplitter;
class QTabWidget;
class QToolButton;

class QFileSystemWatcher;
class QTimer;

namespace yeria {

class ThumbnailPanel;
class OutlinePanel;
class CommentsPanel;
class AttachmentPanel;
class SignaturePanel;
class AiAssistant;

class DocumentTab : public QWidget {
    Q_OBJECT
public:
    // Opens a file, asking for a password if needed. Returns null on failure/cancel.
    static DocumentTab* openFile(const QString& path, QWidget* parent, QString* error);
    static std::unique_ptr<PdfDocument> openDocument(const QString& path, QWidget* parent, QString* error);
    DocumentTab(std::unique_ptr<PdfDocument> doc, QWidget* parent = nullptr);
    ~DocumentTab() override;

    PdfDocument* doc() const { return m_doc.get(); }
    PdfView* view() const { return m_view; }
    QString title() const;
    bool maybeSave();
    bool save();
    bool saveAs();
    bool saveCopy();
    void saveAsPdfA();
    static int lastViewedPage(const QString& path);  // -1 when not known
    void rememberViewedPage();  // an archive copy (PDF/A-2b), like Acrobat's "Save as Other > Archivable PDF"
    void reloadFromDisk();
    // Another program may write the same file while it is open here (comments added in Acrobat): it is read
    // again, or, when there are changes here too, the person is asked.
    void checkDisk();
    CommentsPanel* comments() const { return m_annots; }

    bool mayCopyOut();  // does the author allow taking the content out? (says so when not)
    void setSidebarVisible(bool on);  // (the person's choice: the next documents open the same way)
    // one page under another, or two pages as in an open book
    enum class PageView { Continuous, Book, BookWithCover };
    PageView pageView() const;
    void setPageView(PageView v);
    void setBookRtl(bool rtl);
    bool sidebarVisible() const;
    void showSidebarPage(int index);

public slots:
    // search
    void showSearch();
    void setReadingView(bool on);
    bool readingView() const;
    void setPageColors(int mode);
    void searchFor(const QString& text);  // open the search bar and run the query
    void findNext();
    void findPrev();
    // file
    void print(const QList<int>& pages = {});
    void exportImages();
    void exportText();
    void exportHtml();
    void extractImagesAction();
    void properties();
    // pages
    void rotateCurrent(int quarterTurns);
    void rotatePagesDialog();
    void deletePagesDialog();
    void insertBlank(int at = -1);
    void insertFromFile(int at = -1);
    void insertFiles(const QStringList& files, int at);
    void extractPagesDialog(const QList<int>& pages = {});
    void splitDialog();
    void cropDialog();
    void nUp();
    void makeBooklet();  // a new document to print on both sides and fold
    void flatten();
    void reversePages();
    // edit / content
    void addWatermark();
    void headerFooter();
    void batesNumbering();
    void compress();
    void ocr();
    void accessibilityCheck();
    void addBookmark();  // at the current page, named from the selected text (Ctrl+B)
    // protect
    void encrypt();
    void decrypt();
    void sanitize();
    void applyRedactions();
    void searchAndRedact();
    void signInvisible();
    void startSignature();
    void placeMySignature();
    void placeStamp();
    void checkBeforeSending();
    void fillMyDetails();  // name, ID number, address: kept once, put into the form
    void sendByMail();  // a new e-mail with this document attached
    void toggleReadAloud();  // reads the selection, or the document from this page on
    bool isReadingAloud() const { return m_readPage >= -1 && m_readTimer; }        // "Received", "Approved" ... with the date
    void prepareForm();
    void findReplace();  // change words everywhere in the document
    void scannedPageEdit(int page);  // Edit text clicked a scan: explain, offer to recognize its text  // fields from the lines and boxes of a printed form  // handwritten signature, no digital ID (Fill & Sign)
    void verifySignatures();

signals:
    void titleChanged();
    void statusMessage(const QString& msg);
    void pageInfoChanged(int page, int count);
    void zoomInfoChanged(double zoom);
    void openDataRequested(const QByteArray& data, const QString& title);
    void openFileRequested(const QString& path);
    void writeRequested();  // to go on writing a document that was written in Yeria
    void stateChanged();  // undo/redo/selection availability

private slots:
    void onRequestTextBox(int page, QRectF rect);
    void onRequestImage(int page, QRectF rect);
    void onRequestNote(int page, QPointF pos);
    void onProof(const yeria::proof::Mark& mark, const QString& markedText);
    void onRequestSignature(int page, QRectF rect);
    void onRequestCrop(int page, QRectF rect);
    void onRequestSnapshot(int page, QRectF rect);
    void onRequestFormField(int page, QRectF rect);
    void onFormFieldClicked(int page, QPointF pos, QPoint globalPos);
    bool confirmFormEditOnSigned();
    void onAnnotationActivated(int page, int index);
    void onAnnotationGeometry(int page, int index, QRectF rect);
    void onTextBoxCommitted(int page, int replaceIndex, QRectF rect, QString text, QString style);
    void textBoxFormatting(int page, int index);  // the full text box dialog
    void onContextMenu(int page, QPointF pos, QPoint global);
    void runSearch();
    void updateInfoBar();

private:
    bool ensureSavedForSigning();
    bool applyBytes(const QByteArray& bytes, const QString& label, const QByteArray& newPassword = {});
    bool checkPermission(unsigned long bit, const QString& what);
    void sign(int page, const QRectF& rect);

    struct DiskState {
        QDateTime when;
        qint64 size = -1;
        bool operator==(const DiskState&) const = default;
    };
    DiskState diskNow() const;
    void rememberDisk();
    bool readAgain();
    bool mayOverwrite();
    DiskState m_disk;  // the file as it was read or saved here
    QFileSystemWatcher* m_watch = nullptr;
    QTimer* m_diskTimer = nullptr;
    int m_diskTries = 0;
    bool m_diskNewer = false;  // the file has changes of another program, and so has the document here
    bool m_hideWritten = false;  // the bar about a document written in Yeria

    std::unique_ptr<PdfDocument> m_doc;
    PdfView* m_view;
    class ReaderView* m_reader = nullptr;
    QSplitter* m_splitter;
    QTabWidget* m_sidebar;
    QToolButton *m_hidePanel, *m_showPanel;
    bool m_bookKnown = false;  // the side of the binding was read or chosen
    void openAsBook();         // as this document was shown last time, or as it asks to be
    void rememberBook();
    void panelButtons();
    ThumbnailPanel* m_thumbs;
    OutlinePanel* m_outline;
    CommentsPanel* m_annots;
    AttachmentPanel* m_attachments;
    SignaturePanel* m_signatures;
    AiAssistant* m_ai;

    QWidget* m_searchBar;
    QLineEdit* m_searchEdit;
    QCheckBox *m_matchCase, *m_wholeWord;
    QLabel* m_searchStatus;
    QFutureWatcher<QVector<SearchHit>> m_searchWatcher;
    QVector<SearchHit> m_hits;
    int m_hitIndex = -1;
    QString m_lastQuery;

    QWidget* m_infoBar;
    QLabel* m_infoText;
    QPushButton *m_infoAction1, *m_infoAction2;
    QImage m_pendingSignature;  // "my signature" or a stamp, waiting for a click on the page
    QString m_pendingText;      // what it says (for screen readers)
    bool m_pendingStamp = false;
    bool m_signedAsked = false;  // the warning about changing a signed document was shown
    bool m_repeatNext = false;  // the next text box is a header or footer (on every page)
public:
    void headerFooterOnPage();
private:
    QTimer* m_readTimer = nullptr;  // reading aloud: checks when a page is done
    int m_readPage = -2;            // the page being read (-1: the selection), -2: not reading
    QWidget* m_readBar = nullptr;   // while reading: pause, stop, sound and speed
    void showReadBar(bool on);
    void readPage(int page);
    void stopReading(const QString& why = {});
};

}  // namespace yeria
