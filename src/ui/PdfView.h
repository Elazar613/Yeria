// Yeria - page view widget.
#pragma once

#include "core/PdfDocument.h"
#include "core/Proof.h"
#include "core/TextEdit.h"
#include "core/Tools.h"

#include <QAbstractScrollArea>
#include <QHash>
#include <QImage>
#include <QMap>
#include <QPointer>
#include <QTimer>

#include <memory>

class QVariantAnimation;

class QPlainTextEdit;

namespace yeria {

class PdfView : public QAbstractScrollArea {
    Q_OBJECT
    friend class UiScript;  // tests without a screen
public:
    enum class Tool {
        Hand, Select, Highlight, Underline, Strikeout, Note, TextBox, Ink, Rect, Ellipse, Line, Arrow,
        Image, Signature, Redact, EditObjects, Crop, Snapshot, FormField, EditText,
        Whiteout,  // covers with white, like correction fluid (a box that can be moved or deleted)
        ReplaceText, InsertText, CommentText  // proof-reading (core/Proof.h)
    };
    Q_ENUM(Tool)
    enum class ZoomMode { Custom, FitWidth, FitPage };
    enum class LayoutMode { Continuous, Facing, Single };

    explicit PdfView(QWidget* parent = nullptr);
    ~PdfView() override;

    void setDocument(PdfDocument* doc);
    PdfDocument* document() const { return m_doc; }
    // the same document, written again: the place and the zoom stay, and the old pages are seen until the new ones are drawn
    void replaceDocument(PdfDocument* doc);

    int currentPage() const { return m_currentPage; }
    double viewTopPt() const;  // points from the top of the current page to the top of the window
    void goToPage(int page, double yPt = -1);
    void nextPage();
    void prevPage();

    double zoom() const { return m_zoom; }
    void setZoom(double z, QPoint anchor = QPoint(-1, -1));
    ZoomMode zoomMode() const { return m_zoomMode; }
    void setZoomMode(ZoomMode m);
    void zoomIn();
    void zoomOut();
    void setPageColors(int mode);  // PageColors (core/RenderWorker.h)
    int pageColors() const { return m_pageColors; }
    LayoutMode layoutMode() const { return m_layout; }
    void setLayoutMode(LayoutMode m);
    // Two pages as in an open book: bound on the right (Hebrew: odd pages on the left) or on the left;
    // the first page may stand alone (a cover)
    bool bookRtl() const { return m_bookRtl; }
    bool coverAlone() const { return m_cover; }
    void setBook(bool rtl, bool coverAlone);
    // Proof-reading, as in Acrobat: with words selected, typing replaces them, Delete strikes them out, and
    // Insert adds after them; a click between two letters and typing adds there. A double click selects a word.
    bool proofing() const { return m_proofing; }
    void setProofing(bool on);
    // the tool does its work on what is selected now (false: nothing is selected, or the tool needs no selection)
    bool applyToSelection(Tool t);
    // a mark that is still being written (its text is typed in the comments panel); null: none
    void setPendingMark(const proof::Mark* mark);
    void showPlace(int page, const QRectF& rect);  // scrolls only if it is not in view

    Tool tool() const { return m_tool; }
    void setTool(Tool t);
    QColor color() const { return m_color; }
    void setColor(const QColor& c) { m_color = c; }
    double strokeWidth() const { return m_strokeWidth; }
    void setStrokeWidth(double w) { m_strokeWidth = w; }

    void setSearchHits(const QVector<SearchHit>& hits, int current);
    void setCurrentHit(int index);
    // coloured marks (document comparison); the marks of the current group are outlined
    struct Mark {
        int page = 0;
        QRectF rect;  // view coordinates (points)
        QColor color;
        int group = -1;
    };
    void setMarks(const QVector<Mark>& marks);
    void setCurrentMarkGroup(int group);

    bool hasSelection() const { return m_selPage >= 0 && (m_selEnd != m_selStart || m_selOne); }
    QString selectedText() const;
    int selectionPage() const { return m_selPage; }
    QVector<QRectF> selectionRects() const;
    void clearSelection();
    void selectAllOnPage();
    void copySelection();

    QMap<int, QVector<QRectF>> redactionMarks() const { return m_redactions; }
    void addRedactionMarks(const QMap<int, QVector<QRectF>>& marks);
    void clearRedactionMarks();

    int selectedAnnotation(int* page) const;
    // typing straight into a text box on the page (see TextBoxEditor); `box` is the clicked point
    // (empty size), the drawn box, or an existing box (newBox false, replaceIndex its annotation)
    void beginTextBox(int page, const QRectF& box, bool newBox, int replaceIndex, const QString& text, const tools::TextStyle& style,
                      int growLeft = -1);
    void finishTextBox();
    bool textBoxOpen() const { return !m_boxEditor.isNull(); }
    void selectAnnotation(int page, int index);
    void deleteSelected();
    void refresh();  // drop cache and repaint

signals:
    void pageClicked(int page, QPointF pos);  // with the hand: a click that did not drag (view coordinates)
    void currentPageChanged(int page);
    void zoomChanged(double zoom);
    void selectionChanged();
    void toolChanged(Tool t);
    void requestNote(int page, QPointF pos);
    void proofRequested(const yeria::proof::Mark& mark, const QString& markedText);
    void annotationPicked(int page, int index);  // clicked once
    void requestTextBox(int page, QRectF rect);
    void scannedPageEdit(int page);  // Edit text on a page without text (a scan)
    void requestImage(int page, QRectF rect);
    void requestSignature(int page, QRectF rect);
    void requestCrop(int page, QRectF rect);
    void requestSnapshot(int page, QRectF rect);
    void requestFormField(int page, QRectF rect);                 // a box was drawn with the form tool
    void formFieldClicked(int page, QPointF pos, QPoint globalPos);  // a click with the form tool
    void annotationActivated(int page, int index);
    // typing in a text box ended: add it (replaceIndex -1) or replace that box; empty text removes it
    void textBoxCommitted(int page, int replaceIndex, QRectF rect, QString text, QString style);
    // a text box, shape or note was moved or resized (view coordinates of its new place)
    void annotationGeometryRequested(int page, int index, QRectF rect);
    void annotationTurnRequested(int page, int index, double degrees);
    void redactionMarksChanged();
    void statusMessage(const QString& msg);
    void contextMenuRequestedAt(int page, QPointF pos, QPoint globalPos);

protected:
    void paintEvent(QPaintEvent* e) override;
    void resizeEvent(QResizeEvent* e) override;
    void scrollContentsBy(int dx, int dy) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void mouseDoubleClickEvent(QMouseEvent* e) override;
    void wheelEvent(QWheelEvent* e) override;
    void keyPressEvent(QKeyEvent* e) override;
    void keyReleaseEvent(QKeyEvent* e) override;
    void contextMenuEvent(QContextMenuEvent* e) override;
    bool focusNextPrevChild(bool next) override;
    bool event(QEvent* e) override;
    void changeEvent(QEvent* e) override;
    bool viewportEvent(QEvent* e) override;

private slots:
    void onRendered(quintptr client, const void* core, int page, double scale, const QImage& img, const QRect& clip);
    void onStructureChanged();
    void onPageChanged(int page);

private:
    struct CacheEntry {
        QImage image;
        double scale = 0;
    };
    struct DetailEntry {  // sharp render of the visible part of a page at high zoom
        QImage image;
        double scale = 0;
        QRect clip;  // device pixels at `scale`
        bool stale = false;  // page changed: still drawn until the new render arrives
    };
    bool isTiled(int page, double scale) const;
    double baseScale(int page) const;
    QRect neededClip(int page, double scale, double margin) const;
    void relayout(bool keepPosition = true);
    double pxPerPt() const;
    double renderScale() const;
    int scrollX() const;
    int scrollY() const;
    QRectF pageRectViewport(int page) const;      // in viewport pixels
    int pageAtViewport(QPoint p, QPointF* ptOut = nullptr, bool clamp = false) const;
    QPointF toViewport(int page, QPointF pt) const;
    QRectF toViewport(int page, const QRectF& ptRect) const;
    QList<int> visiblePages() const;
    void requestRenders();
    void evictCache();
    void updateCurrentPage();
    void updateCursor(QPoint pos);
    void fitZoom();
    const QVector<LinkInfo>& linksFor(int page);
    int formModifiers(Qt::KeyboardModifiers m) const;
    void finishRubberBand(QPoint endPos);

    QPointer<PdfDocument> m_doc;
    QVector<QSizeF> m_pageSizes;  // points
    QVector<QRectF> m_pageRects;  // content coordinates (px) at current zoom
    // "Fit page": each page (or pair) fills the window from edge to edge, and is scrolled to as a whole
    bool wholePages() const { return m_zoomMode == ZoomMode::FitPage; }
    QVector<int> m_slotTop;       // where the row of each page begins then
    void turnPages(int rows);
    int m_wheelTurn = 0;          // what the wheel has turned since the last page
    qint64 m_lastTurn = 0;
    QSize m_contentSize;
    double m_zoom = 1.0;
    ZoomMode m_zoomMode = ZoomMode::FitWidth;
    LayoutMode m_layout = LayoutMode::Continuous;
    bool m_bookRtl = false, m_cover = false;
    int firstOfRow(int page) const;  // the first page of the two that `page` is shown with
    bool onRightSide(int page) const { return ((page + (m_cover ? 1 : 0)) % 2 == 0) == m_bookRtl; }
    int m_currentPage = 0;
    QHash<int, CacheEntry> m_cache;
    QHash<int, DetailEntry> m_detail;
    QHash<int, QVector<LinkInfo>> m_links;
    QTimer m_renderTimer;

    Tool m_tool = Tool::Select;  // an arrow, and a text cursor over text (as in Acrobat)
    QColor m_color = QColor(255, 220, 0);
    double m_strokeWidth = 2.0;

    // interaction state
    bool m_dragging = false;
    QPoint m_pressPos, m_lastPos;
    int m_pressPage = -1;
    QPointF m_pressPt;
    bool m_formCapture = false;
    int m_formPage = -1;
    QRect m_rubber;
    QVector<QPointF> m_inkStroke;  // page points
    int m_inkPage = -1;

    // text selection
    int m_selPage = -1;
    int m_selStart = -1, m_selEnd = -1;  // the first and the last letter
    bool m_selOne = false;               // they are the same letter, and it is selected
    int m_selFrom = -1;                  // the gap where the mouse was pressed: before the letter with this index
    int gapAt(int page, int letter, QPointF pt) const;
    int m_selFromLetter = -1;            // the letter that was pressed on
    QPair<int, int> foreignRun(int page, int letter) const;

    // proof-reading
    bool m_proofing = false;
    struct Caret {  // between two letters
        int page = -1;
        QPointF at;  // in the middle of the line's height (view coordinates)
        double height = 0;
    };
    Caret m_caret;
    Caret caretAt(int page, QPointF pt) const;
    Caret caretAfterSelection() const;
    void selectWholeWords();
    bool markSelection(proof::Kind kind, const QString& firstLetters = {});
    void insertAt(const Caret& c, const QString& firstLetters = {});
    std::unique_ptr<proof::Mark> m_pending;

    // search
    QVector<SearchHit> m_hits;
    QVector<Mark> m_marks;
    int m_currentMarkGroup = -1;
    int m_currentHit = -1;

    // annotation / object selection
    int m_selAnnotPage = -1, m_selAnnot = -1;
    // moving / resizing the selected annotation: 0 none, 1 move, 2..5 a corner (top-left, top-right, bottom-right, bottom-left)
    int m_annotGrab = 0;  // 1 move, 2-5 corners, 6-7 the ends of a line
    QRectF m_annotStart, m_annotRect;  // view coordinates (points)
    QPointF m_lineA, m_lineB;          // a line's ends while they are dragged (view coordinates)
    double m_annotAngle = 0;           // degrees, while a layer is turned (grab 9; 10-13: a side)
    bool selectedLine(QPointF* a, QPointF* b, const QRectF& rect = QRectF()) const;
    bool annotMovable(int page, int index, QRectF* rect = nullptr, bool* resizable = nullptr) const;
    int annotHandleAt(QPoint viewportPos) const;  // 1 inside, 2..5 corner, 0 elsewhere
    int m_selObjPage = -1, m_selObj = -1;
    QRectF m_selObjRect;
    int m_selObjType = 0;     // FPDF_PAGEOBJ_* of the selected object
    QVector<int> m_selGroup;  // the objects selected together (a line of text: its words or letters)
    int m_objGrab = 0;        // 0 none, 1 moving, 2..5 a corner (top-left, top-right, bottom-right, bottom-left),
                              // 9 turning, 10..13 a side (top, right, bottom, left)
    double m_objAngle = 0;    // degrees, while the object is turned
    textedit::Paragraph m_selPara;  // the selected text, as a paragraph (its sides re-wrap it)
    int objHandleAt(QPoint viewportPos) const;
public:
    // Word's format painter: copies the look of the text being edited (or of the text clicked next)
    void formatPainter();
    // the paragraph as a box: moved, stretched, turned (Edit objects)
    void selectParagraphAsBox(const textedit::Paragraph& para);
private:
    QRectF m_objResize;       // the box while a corner is dragged
    class QTimer* m_nudgeTimer = nullptr;  // arrow keys: the move is kept once they stop
    void selectObject(int page, int index);
    void commitObjectMove();
    void objectMenu(int page, QPoint globalPos);
    QPointF m_objDrag;

    QMap<int, QVector<QRectF>> m_redactions;

    // in-place text editing (Tool::EditText)
    // smooth scrolling
    void smoothScrollBy(int dy);
    QVariantAnimation* m_scrollAnim = nullptr;
    int m_scrollTarget = 0;
    void colourEditors();  // what is typed on the page looks as the page does
    int m_pageColors = 0;

    void beginTextEdit(const textedit::Paragraph& para);
    void endTextEdit(bool commit);
    void placeTextEditor();
    QPointer<class ParagraphEditor> m_textEditor;
    QPointer<class TextBoxEditor> m_boxEditor;
    int m_formHoverPage = -1;  // the page whose form field the mouse is over
    textedit::Paragraph m_editPara;
    // the format painter: the next click picks the look (PickSource) or gives it (Apply)
    enum class Painter { Off, PickSource, Apply };
    Painter m_painter = Painter::Off;
    int m_painterPage = -1;
    QPointF m_painterAt;  // a point on the paragraph whose look is copied (view coordinates)
    void startPainter(int page, QPointF at);
    void stopPainter();
    void paintAt(int page, QPointF pt, bool keepOn);
};

}  // namespace yeria
