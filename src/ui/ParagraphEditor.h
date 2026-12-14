// Yeria - editing text that is already on the page, like in a word processor: the words, and a bar
// to change the font, size, colour, bold / italic / underline, alignment and line spacing, to move
// the paragraph, or to delete it. Everything also from the keyboard:
//   Enter keeps the change (Shift+Enter: a new line), Esc cancels,
//   Ctrl+B / Ctrl+I / Ctrl+U, Ctrl+R / Ctrl+E / Ctrl+L (right, centre, left),
//   Ctrl+] / Ctrl+[ (bigger, smaller), Alt+arrows move the paragraph (with Shift: farther).
#pragma once

#include "core/TextEdit.h"

#include <QObject>
#include <QPointer>
#include <functional>

class QComboBox;
class QFontComboBox;
class QFrame;
class QPlainTextEdit;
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
    textedit::ParagraphFormat format() const { return m_format; }
    bool formatChanged() const;  // anything but the words
    const textedit::Paragraph& paragraph() const { return m_para; }
    QPlainTextEdit* editor() const;

signals:
    void finished(bool commit);  // the editor is done (the owner deletes it)

private:
    void applyFormat();
    void moveBy(QPointF d);
    void setAlign(Qt::Alignment a);
    void changeSize(int steps);
    void checkFocus();
    bool eventFilter(QObject* o, QEvent* e) override;

    textedit::Paragraph m_para;
    textedit::ParagraphFormat m_format, m_original;
    std::function<QRectF(const QRectF&)> m_toViewport;
    std::function<double()> m_pxPerPt;
    QPointer<QPlainTextEdit> m_edit;
    QPointer<QFrame> m_bar;
    QFontComboBox* m_font = nullptr;
    QComboBox* m_size = nullptr;
    QComboBox* m_spacing = nullptr;
    QToolButton *m_bold = nullptr, *m_italic = nullptr, *m_underline = nullptr, *m_color = nullptr;
    QToolButton *m_right = nullptr, *m_center = nullptr, *m_left = nullptr, *m_move = nullptr;
    QPoint m_dragFrom;
    bool m_done = false;
};

}  // namespace yeria
