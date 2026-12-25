// Yeria - the page that a document is written on (ui/WriterWindow.h): white paper with its margins, on which headings, lists,
// tables, pictures, notes and formulas look as they will in the PDF. Everything is done as in a word processor: Enter after
// "1. words" makes "2.", Backspace takes the number away, Tab goes to the next cell, a corner of a picture is dragged.
#pragma once

#include "core/ComposeDoc.h"

#include <QImage>
#include <QPointer>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextEdit>
#include <QTimer>

#include <functional>

class QTextTable;

namespace yeria {

class Things;

class WritingPage : public QTextEdit {
    Q_OBJECT
public:
    explicit WritingPage(QWidget* parent = nullptr);
    ~WritingPage() override;

    void load(const compose::Parts& parts, const QString& pictures);  // (what could be undone is forgotten)
    compose::page::Text text() const { return compose::page::read(document(), m_sheet); }
    const compose::page::Sheet& sheet() const { return m_sheet; }
    const compose::page::Numbers& numbers() const { return m_numbers; }

    double zoom() const { return m_zoom; }  // 1: the size of the paper
    void setZoom(double z);
    void fitWidth();
    void setLetterMode(bool on) { m_oneParagraph = on; }  // a footnote: small, without the paper around it
    void setPageStarts(const QVector<QPair<int, int>>& at);  // place in the document, number of the page that begins there

    // what is at the cursor, for the buttons
    struct State {
        int heading = 0;  // 0: ordinary words
        QString family, list;
        double size = 0;
        bool bold = false, italic = false, underline = false, table = false, headRow = false;
        char align = 's';
    };
    State state() const;

    // ---- words
    void setBold(bool on);
    void setItalic(bool on);
    void setUnderlined(bool on);
    void setFamily(const QString& f);
    void setSize(double points);
    void setInk(const QColor& c);
    void clearLook();
    // ---- paragraphs
    void setHeading(int level);
    void toggleList(const QString& marker);
    void moveItem(int inside);  // 1: into the one above, -1: out again
    void setSide(char align);
    // ---- things
    void insertWords(const QString& s);
    void insertThing(const QString& code);   // in the line
    void insertPart(const QString& markup);  // by itself: a picture, a box, a new page ...
    void setCode(int position, const QString& code);
    void nameUnder(int position);  // a line for words under a picture
    QString codeAt(int position) const;
    int thingAt(const QPoint& viewportPos) const;  // its place in the document; -1: none
    void setLink(const QString& address, const QString& words);
    QString nameOfClause(int blockPosition, const QStringList& firstWords);  // gives it one, if it has none
    void removeLines(QTextCursor c);
    // done for a look, while the mouse is over it in a menu, and taken back by the next one or by an empty one
    void tryOut(const std::function<void()>& change);
    void previewTable(int columns, int rows);  // 0: taken away again
    void insertTable(int columns, int rows, bool heads, const QString& caption);
    // ---- the table that the cursor is in
    QTextTable* table() const;
    void addRow(bool below);
    void addColumn(bool after);
    void removeRow();
    void removeColumn();
    void removeTable();
    void joinCells();
    void divideCell();
    void setHeadRow(bool on);
    void setBorders(const QString& kind);  // all rows outer none
    void setCellColour(const QColor& c);   // (invalid: none)
    enum Design { Plain, BoldHead, GreyHead, Coloured, RowLines, NoLines, kDesigns };  // most tables are plain
    void setDesign(int design);
    static compose::tree::Opts designOpts(int design);

    QVector<QTextBlock> chosen() const;  // the paragraphs that are selected

    std::function<QString(const QImage&)> onImage;       // keeps a picture, returns its name
    std::function<QString(const QString&)> onImageFile;
    std::function<int(const QString&)> widthOf;          // of a picture on the page, mm
    std::function<void(QMenu*, int)> onThingMenu;        // more for the menu of a picture, a note ...
    std::function<void(QMenu*)> onWordsMenu;             // font, size and colour, at the top of the menu of words

signals:
    void thingActivated(int position);
    void zoomChanged(double zoom);
    void looked();  // the cursor or what is under it changed

protected:
    void paintEvent(QPaintEvent* e) override;
    void resizeEvent(QResizeEvent* e) override;
    void changeEvent(QEvent* e) override;
    void keyPressEvent(QKeyEvent* e) override;
    void inputMethodEvent(QInputMethodEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void mouseDoubleClickEvent(QMouseEvent* e) override;
    void contextMenuEvent(QContextMenuEvent* e) override;
    void wheelEvent(QWheelEvent* e) override;
    QMimeData* createMimeDataFromSelection() const override;
    bool canInsertFromMimeData(const QMimeData* m) const override;
    void insertFromMimeData(const QMimeData* m) override;

private:
    friend class Things;
    double k() const;       // pixels for a point
    void dressDesk();
    static QString deskColour();
    void place();           // the paper in the middle of the window
    void recount();         // numbers of items, notes, clauses
    double roomAt(int position) const;  // the width of the lines there, pixels
    QPointF offset() const;
    QRectF lineEdges(const QTextBlock& b, int line) const;  // in the document
    void cleanTyping();     // new words do not take what belongs to a link or a picture
    void typed();           // after the document was changed by a key: directions
    void direct(QTextBlock b, QTextCursor& c);

    QTextBlockFormat plain(const QTextBlock& b) const;
    bool headedAt(int position) const;
    void shape(QTextCursor& c, QTextBlock b, QTextBlockFormat f);
    void restyle(QTextCursor& c, QTextBlock b, const compose::page::Face& was, const compose::page::Face& now);
    void setLetters(QTextCursor& c, const QTextBlock& b, const QTextCharFormat& f);
    void lineHeights(QTextCursor& c);
    void keepCounting(QTextCursor& c, const QTextBlock& after);
    void mergeLook(const QTextCharFormat& f);
    bool autoItem(bool enter);
    bool enter();
    bool backspace();
    bool forwardDelete();
    bool tab(bool back);
    void afterPart(QTextCursor& c);
    void freshCell(QTextCursor& c, QTextTable* t, int row, int column, int likeRow, int likeColumn);
    void setTableOpts(QTextTable* t, const compose::tree::Opts& o);
    void headRow(QTextCursor& c, QTextTable* t, bool on, const std::function<void()>& also);
    QVector<double> shares(const QTextTable* t) const;
    void putMarkup(const QString& body);
    QString markupOf(const QTextCursor& selection) const;
    QString fromElsewhere(const QString& html) const;

    struct Edge {  // between two columns, under the mouse
        QPointer<QTextTable> table;
        int column = -1;  // the one on its left, as in the QTextDocument
        QRectF rect;      // of the table
        double x = 0;
    };
    Edge edgeAt(const QPoint& p) const;

    compose::page::Sheet m_sheet;
    compose::page::Numbers m_numbers;
    QString m_pictures;
    QImage m_device;  // its dots to the inch are the zoom
    Things* m_things = nullptr;
    double m_zoom = 1;
    bool m_placing = false, m_oneParagraph = false, m_fit = false, m_preview = false, m_busy = false;
    QPair<int, int> m_before;  // the cursor, before something was tried
    QVector<QPair<int, int>> m_starts;
    int m_words = 0;
    int m_counted = -1;  // the revision that the numbers are of
    int m_resizing = -1;  // a picture whose corner is dragged
    QRectF m_resizeFrom;
    double m_resizeWidth = 0;
    Edge m_edge;
    bool m_draggingEdge = false;
};

}  // namespace yeria
