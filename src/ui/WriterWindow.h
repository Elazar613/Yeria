// Yeria - writing a document from its first word: the text on one side, and on the other the pages as they will be,
// typeset again after every change (core/Compose.h). Headings, lists, tables, pictures, notes and fields are put in
// with buttons; the signs that they leave in the text are coloured, so that the words stand out.
// The PDF that is saved carries its text, and can be opened here and written on.
#pragma once

#include "core/Compose.h"
#include "core/Proof.h"

#include <QFutureWatcher>
#include <QMainWindow>
#include <QTextCursor>
#include <QTimer>

#include <memory>

class QLabel;
class QListWidget;
class QLockFile;
class QMenu;
class QPlainTextEdit;
class QSplitter;
class QToolBar;
class QPushButton;

namespace yeria {

class PdfDocument;
class PdfView;
class WriterEdit;
class WriterColours;

class WriterWindow : public QMainWindow {
    Q_OBJECT
public:
    // asks what is to be written and opens the window (null: nothing was chosen)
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
    QPlainTextEdit* editor() const;
    PdfView* pages() const { return m_view; }

signals:
    void showPdf(const QString& path);  // in Yeria's main window

protected:
    void closeEvent(QCloseEvent* e) override;

private:
    WriterWindow(const QString& source, const QString& dir);
    static QString newFolder();
    void createBar();
    QAction* add(QToolBar* bar, const QString& icon, const QString& text, const QString& tip, const QKeySequence& key, std::function<void()> run);

    void changed();
    void typeset();
    void typesetDone();
    void keepCopy();
    void showPlaceOfCursor();
    void goTo(int page, QPointF pt);
    void setPath(const QString& path);
    bool save(bool askWhere);
    int bodyLine() const { return m_parts.bodyLine; }
    QString source() const;
    bool isRtl() const;  // the document
    void setDirection();

    // what the buttons do to the text
    void surround(const QString& open, const QString& close);
    void heading(int level);
    void list(QChar kind);  // '-', '1', or the letter alef
    void align(const QString& how);
    void insertBlock(const QString& text, int cursorBack = 0);
    void insertInline(const QString& text, int cursorBack = 0);
    void insertTable();
    void insertPicture();
    QString takePicture(const QString& file);  // a copy of it, beside the text; returns its name
    void insertSymbol();
    void insertField(const QString& kind);
    void insertLink();
    void pageSettings();
    void showSigns();
    void find();
    void review();
    void insertClause();
    // corrections that somebody marked on the PDF
    void showMarks();
    void placeMarks();
    void takeMark(int k);
    void leaveMark(int k);
    void nextMark();

    WriterEdit* m_edit = nullptr;
    WriterColours* m_colours = nullptr;
    PdfView* m_view = nullptr;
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
    QSplitter* m_split = nullptr;
    QTimer m_later, m_keep, m_follow;
    QFutureWatcher<compose::Result> m_work;
    compose::Parts m_parts;            // the settings; the body is in the editor
    QVector<compose::Place> m_places;  // of what is shown now
    QVector<compose::Clause> m_clauses;
    int m_shownBodyLine = 1, m_workBodyLine = 1;
    QString m_last;                    // the text as it was at the last change
    QString m_dir, m_path;             // the folder of the text's pictures (and of its copy, until it is saved)
    std::unique_ptr<QLockFile> m_lock;
    QString m_found;
    bool m_dirty = false, m_again = false, m_warnOverwrite = false, m_firstShown = false;
};

}  // namespace yeria
