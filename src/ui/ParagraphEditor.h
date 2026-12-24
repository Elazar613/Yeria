// Yeria - editing text that is already on the page, like in a word processor: the words, and a bar
// to change the font, size, colour, bold / italic / underline, alignment (also justified), line
// spacing, letter spacing and width, the paragraph's width, to move the paragraph, or to delete it.
// With words selected, the bar changes only them; with nothing selected, the whole paragraph.
// Everything also from the keyboard:
//   Enter keeps the change (Shift+Enter: a new line, or the next item of a list), Esc cancels,
//   Ctrl+B / Ctrl+I / Ctrl+U, Ctrl+R / Ctrl+E / Ctrl+L / Ctrl+J (right, centre, left, justified),
//   Ctrl+] / Ctrl+[ (bigger, smaller), Alt+arrows move the paragraph (with Shift: farther).
#pragma once

#include "core/TextEdit.h"

#include <QObject>
#include <QPointer>
#include <functional>

class QComboBox;
class QFontComboBox;
class QFrame;
class QTextCharFormat;
class QTextEdit;
class QToolButton;
class QWidget;

namespace yeria {

class ParagraphEditor : public QObject {
    Q_OBJECT
public:
    // `toViewport` maps view coordinates (points on the page) to the viewport; `pxPerPt` is the zoom
    ParagraphEditor(QWidget* viewport, const textedit::Paragraph& para, std::function<QRectF(const QRectF&)> toViewport,
                    std::function<double()> pxPerPt, QObject* parent = nullptr);
    ~ParagraphEditor() override;

    void place();  // after zooming or scrolling
    QString text() const;
    textedit::ParagraphFormat format() const;  // with the words that look different
    bool formatChanged() const;                // anything but the words
    const textedit::Paragraph& paragraph() const { return m_para; }
    QTextEdit* editor() const;

signals:
    void finished(bool commit);  // the editor is done (the owner deletes it)
    void boxRequested();         // the paragraph as a box: moved, stretched, turned
    void painterRequested();     // format painter: its look goes to the text clicked next

private:
    // changes the selected words, or (nothing selected) the whole paragraph
    void applyChars(const std::function<void(QTextCharFormat&)>& set, const std::function<void()>& whole);
    void applyParagraph();  // what is the same for the whole paragraph: alignment, spacing, width
    void showCharFormat();  // the bar follows the words at the cursor
    void showOwnFont();     // the name of the document's font, when another one stands in for it
    void moveBy(QPointF d);
    void setAlign(Qt::Alignment a);
    void changeSize(int steps);
    void setSize(double pt);
    void setColor(const QColor& c);
    void changeWidth(double byPt);
    void newLine();  // Shift+Enter: a new line, in a list the next item
    void rescale();  // font sizes follow the zoom
    void checkFocus();
    bool eventFilter(QObject* o, QEvent* e) override;

    textedit::Paragraph m_para;
    textedit::ParagraphFormat m_format, m_original;
    std::function<QRectF(const QRectF&)> m_toViewport;
    std::function<double()> m_pxPerPt;
    QPointer<QTextEdit> m_edit;
    QPointer<QFrame> m_bar;
    QPointer<QFrame> m_widthGrip;
    QFontComboBox* m_font = nullptr;
    QComboBox* m_size = nullptr;
    QComboBox* m_spacing = nullptr;
    QToolButton *m_bold = nullptr, *m_italic = nullptr, *m_underline = nullptr, *m_color = nullptr;
    QToolButton *m_right = nullptr, *m_center = nullptr, *m_left = nullptr, *m_justify = nullptr, *m_move = nullptr, *m_more = nullptr;
    QPoint m_dragFrom;
    double m_scale = 0;  // the zoom the font sizes are at
    bool m_syncing = false;
    bool m_done = false;
};

}  // namespace yeria
