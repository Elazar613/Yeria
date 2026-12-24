// Yeria - the comments of the document: a list that can be sorted and filtered, and the box in which
// the text of a comment or a correction is written.
#pragma once

#include "core/PdfDocument.h"
#include "core/Proof.h"

#include <QElapsedTimer>
#include <QMap>
#include <QPointer>
#include <QTextEdit>
#include <QTimer>
#include <QTreeWidget>
#include <QWidget>

#include <functional>
#include <memory>

class QComboBox;
class QFontComboBox;
class QFrame;
class QLabel;
class QToolButton;

namespace yeria {

// Enter finishes, Shift+Enter starts a new line, Esc gives up
class CommentEdit : public QTextEdit {
    Q_OBJECT
public:
    using QTextEdit::QTextEdit;
signals:
    void accepted();
    void cancelled();

protected:
    void keyPressEvent(QKeyEvent* e) override;
    bool event(QEvent* e) override;
};

class CommentsPanel : public QWidget {
    Q_OBJECT
public:
    explicit CommentsPanel(QWidget* parent = nullptr);
    ~CommentsPanel() override;
    void setDocument(PdfDocument* doc);
    // asked before every change; false: the document does not allow it (and the person was told)
    void setMayChange(std::function<bool()> f) { m_mayChange = std::move(f); }

    // a new mark, whose text is written now; it is put on the page when the text is finished
    void begin(const proof::Mark& mark, const QString& markedText);
    void edit(int page, int index);    // the text of a comment that is there
    void select(int page, int index);  // shows it in the list
    void commit();                     // what is being written is kept
    void step(int direction);          // the next (1) or the previous (-1) comment of the list
    int count() const { return m_shown; }

signals:
    void placeRequested(int page, const QRectF& rect, int index);
    void layerActivated(int page, int index);  // a text box or a picture of Yeria: edited on the page
    void pendingChanged(const yeria::proof::Mark* mark);
    void finished();  // writing ended: the page gets the keyboard back
    void message(const QString& text);

protected:
    void changeEvent(QEvent* e) override;

private:
    enum Sort { ByPlace, ByDate, ByAuthor, ByKind };
    enum Show { All, Open, Done };
    using Key = QPair<int, int>;  // page, annotation

    void pageDirty(int page);
    void readAll();
    void readSome();
    void rebuild();
    void updateBar();
    const proof::Comment* find(Key k) const;
    Key keyOf(const QTreeWidgetItem* it) const;
    void menuFor(const QPoint& at);
    void setDone(Key k, bool done);
    void openEditor(const QString& title, const QString& text, const QString& rich);
    void closeEditor();
    void cancel();
    void buildFormatting();
    void format(const std::function<void(QTextCharFormat&)>& set);
    void textChanged();
    bool eventFilter(QObject* o, QEvent* e) override;

    QPointer<PdfDocument> m_doc;
    std::function<bool()> m_mayChange;
    QMap<int, QVector<proof::Comment>> m_comments;
    QList<int> m_todo;  // pages to read
    QTimer m_reader;
    QElapsedTimer m_sinceShown;
    int m_shown = 0;

    QComboBox* m_sort;
    QToolButton *m_filter, *m_prev, *m_next;
    QTreeWidget* m_list;
    QLabel* m_empty;
    Show m_show = All;
    QString m_author;  // only this one's
    bool m_building = false;
    Key m_wanted{-1, -1};  // to be chosen once it is read

    QFrame* m_box;
    QLabel *m_title, *m_hint;
    CommentEdit* m_edit;
    QToolButton *m_formatBtn, *m_spaces, *m_save, *m_cancel;
    QWidget* m_format;
    QFontComboBox* m_font = nullptr;
    QComboBox* m_size = nullptr;
    std::unique_ptr<proof::Mark> m_new;
    Key m_editing{-1, -1};
    bool m_replying = false;
    QString m_wasText, m_wasRich;
};

// The formatted text of a comment as other programs keep it (XHTML, the /RC entry) from and to a document of Qt
namespace richcomment {
QString write(const QTextDocument& d);  // empty: nothing is formatted
void read(QTextDocument* d, const QString& rich, const QString& plain);
}  // namespace richcomment

}  // namespace yeria
