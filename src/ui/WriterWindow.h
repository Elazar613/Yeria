// Yeria - writing a document from its first word, on the page itself (ui/WritingPage.h), in a tab of Yeria's window beside the
// open PDF files. Headings, lists, tables, pictures, notes and fields are put in with buttons and look as they will look; the
// exact pages, as they will be printed, are shown by a button. The document is typeset after every change (core/Compose.h).
// The PDF that is saved carries its text, and can be opened here and written on.
#pragma once

#include "core/Compose.h"
#include "core/ComposeDoc.h"
#include "core/Proof.h"

#include <QFutureWatcher>
#include <QMainWindow>
#include <QTextCursor>
#include <QTimer>

#include <functional>
#include <memory>

class QActionGroup;
class QComboBox;
class QLabel;
class QListWidget;
class QLockFile;
class QMenu;
class QPushButton;
class QStackedWidget;
class QToolBar;
class QToolButton;

namespace yeria {

class PdfDocument;
class PdfView;
class WritingPage;

class WriterWindow : public QMainWindow {
    Q_OBJECT
public:
    // asks what is to be written (null: nothing was chosen). It is not shown yet: Yeria's window takes it into a tab
    static WriterWindow* start(QWidget* asker);
    // the text of a PDF that was written in Yeria (null: it has none)
    static WriterWindow* continueDocument(const PdfDocument& doc, const QString& path);
    // a text that comes from somewhere else (a PDF turned into words)
    static WriterWindow* fromText(const QString& source, const QString& name);
    // what was not saved when Yeria closed unexpectedly
    static QList<WriterWindow*> bringBack(QWidget* asker);

    ~WriterWindow() override;
    bool isDirty() const { return m_dirty; }
    QString path() const { return m_path; }
    QString name() const;  // for its tab
    WritingPage* page() const { return m_edit; }
    PdfView* pages() const { return m_view; }
    QString source() const;

signals:
    void showPdf(const QString& path);  // in a tab of its own
    void nameChanged();

protected:
    void closeEvent(QCloseEvent* e) override;

private:
    WriterWindow(const QString& source, const QString& dir);
    static QString newFolder();
    void createBar();
    QAction* add(QToolBar* bar, const QString& icon, const QString& text, const QString& tip, const QKeySequence& key, std::function<void()> run);

    void changed();
    void setDirty(bool on);
    void typeset();
    void typesetDone();
    void keepCopy();
    void showPages(bool on);  // as they will be printed
    void showPlaceOfCursor();
    void goTo(int page, QPointF pt);
    int documentPlace(int line) const;  // of a line of the source that was typeset last
    void select(int from, int to);
    void setPath(const QString& path);
    bool save(bool askWhere);
    bool isRtl() const { return m_edit_rtl(); }
    bool m_edit_rtl() const;
    void showState();  // of the cursor, on the buttons

    void insertTable();
    void insertPicture();
    QString takePicture(const QString& file);  // a copy of it, beside the text; returns its name
    void insertSymbol(int tab = 0);
    void insertNote();
    void insertField(const QString& kind);
    void insertLink();
    void editThing(int position);
    QString askNote(const QString& now, bool* ok);
    QString askFormula(const QString& now, bool* ok);
    void thingMenu(QMenu* m, int position);
    void wordsMenu(QMenu* m);
    void pageSettings();
    void find();
    void review();
    void insertClause();
    // corrections that somebody marked on the PDF
    void showMarks();
    void placeMarks();
    void takeMark(int k);
    void leaveMark(int k);
    void nextMark();

    WritingPage* m_edit = nullptr;
    PdfView* m_view = nullptr;
    QStackedWidget* m_stack = nullptr;
    QAction* m_exact = nullptr;
    std::unique_ptr<PdfDocument> m_doc;
    QListWidget* m_problems = nullptr;
    QWidget* m_reviewBox = nullptr;     // what the check found
    QLabel* m_reviewSays = nullptr;
    QListWidget* m_review = nullptr;
    QVector<QTextCursor> m_reviewAt;
    struct Marked {
        proof::Comment comment;
        QTextCursor at;
        QString put;
        bool change = false, sure = false, done = false;
    };
    QVector<Marked> m_marks;
    bool m_marksPlaced = false;
    QWidget* m_marksBox = nullptr;
    QLabel* m_marksSay = nullptr;
    QListWidget* m_marksList = nullptr;
    QPushButton *m_take = nullptr, *m_leave = nullptr, *m_takeAll = nullptr;
    QLabel* m_count = nullptr;
    QComboBox *m_family = nullptr, *m_size = nullptr;
    QToolButton* m_heads = nullptr;
    QAction *m_bold = nullptr, *m_italic = nullptr, *m_under = nullptr, *m_bullets = nullptr, *m_numbers = nullptr, *m_letters = nullptr, *m_headRow = nullptr;
    QHash<char, QAction*> m_sides;
    QToolBar* m_tableBar = nullptr;
    QTimer m_later, m_keep;
    QFutureWatcher<compose::Result> m_work;
    compose::Parts m_parts;            // the settings; the body is on the page
    compose::page::Text m_workText, m_shownText;  // what is typeset now, and what the pages were made of
    QVector<compose::Place> m_places;
    QVector<compose::Clause> m_clauses;
    int m_shownBodyLine = 1, m_workBodyLine = 1;
    QString m_dir, m_path;             // the folder of the text's pictures (and of its copy, until it is saved)
    std::unique_ptr<QLockFile> m_lock;
    QString m_found;
    bool m_dirty = false, m_again = false, m_warnOverwrite = false, m_firstShown = false, m_otherChange = false, m_showing = false;
    int m_revision = -1;
};

}  // namespace yeria
