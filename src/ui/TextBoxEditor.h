// Yeria - typing straight into a text box on the page, with a small formatting bar above it
// (font, size, bold, italic, colour), the way Acrobat's "Add text" works.
#pragma once

#include "core/Tools.h"

#include <QObject>
#include <QPointF>
#include <QPointer>
#include <QRectF>
#include <QSizeF>

#include <functional>

class QComboBox;
class QFontComboBox;
class QFrame;
class QPlainTextEdit;
class QToolButton;
class QWidget;

namespace yeria {

class ColorButton;

class TextBoxEditor : public QObject {
    Q_OBJECT
public:
    // `box`: an existing text box (its place and width stay), or for a new one the point that
    // was clicked (box.size() empty: the box grows with the text) or the box that was drawn.
    TextBoxEditor(QWidget* viewport, int page, int replaceIndex, const QRectF& box, bool newBox, const QString& text, const tools::TextStyle& style,
                  const QSizeF& pageSize, QObject* parent, int growLeft = -1);
    ~TextBoxEditor() override;

    int page() const { return m_page; }
    int replaceIndex() const { return m_replace; }
    QString text() const;
    tools::TextStyle style() const { return m_style; }
    QRectF originalRect() const { return m_original; }  // the box being edited (empty for a new one)
    QRectF boxRect() const;                             // points, where the box is now
    // Places the editor and its bar; `toViewport` maps a page rectangle (points) to the viewport.
    void place(const std::function<QRectF(const QRectF&)>& toViewport, double pxPerPt);
    QPlainTextEdit* editor() const;
    void focus();

signals:
    void finished();  // typing is done (Esc, Ctrl+Enter or clicking elsewhere)
    void changed();   // the text or its look changed: place again

private:
    void applyStyle();
    void checkFocus();
    bool focusInside() const;

    int m_page, m_replace;
    QRectF m_original;
    QPointF m_anchor;      // top-left, or top-right for right-to-left text
    double m_width = 0;    // fixed width (points), or 0: grows with the text
    bool m_rtlAnchor = false;
    bool m_fixedSide = false;  // grows to one side whatever is typed
    tools::TextStyle m_style;
    QSizeF m_pageSize;
    double m_pxPerPt = 1;
    QPointer<QPlainTextEdit> m_edit;
    QPointer<QFrame> m_bar;
    QFontComboBox* m_font = nullptr;
    QComboBox* m_size = nullptr;
    QToolButton* m_bold = nullptr;
    QToolButton* m_italic = nullptr;
    ColorButton* m_color = nullptr;
    bool m_done = false;
};

}  // namespace yeria
