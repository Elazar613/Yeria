// Yeria - reading view: the document's text in large type that wraps to the window, so even
// very large text never needs sideways scrolling (like "Liquid Mode"). Built from the page
// structure (core/Layout.h): headings, paragraphs, lists and pictures, right-to-left aware.
#pragma once

#include <QFutureWatcher>
#include <QPointer>
#include <QTextBrowser>
#include <QWidget>

#include "core/Layout.h"

class QLabel;
class QToolButton;

namespace yeria {

class PdfDocument;

class ReaderBrowser : public QTextBrowser {
    Q_OBJECT
public:
    using QTextBrowser::QTextBrowser;
signals:
    void fontStep(int step);  // Ctrl+wheel / Ctrl+plus / Ctrl+minus
protected:
    void wheelEvent(QWheelEvent* e) override;
    void keyPressEvent(QKeyEvent* e) override;
    void resizeEvent(QResizeEvent* e) override;
};

class ReaderView : public QWidget {
    Q_OBJECT
public:
    explicit ReaderView(QWidget* parent = nullptr);
    // (Re)builds the text of `doc` and shows `page` (0-based).
    void load(PdfDocument* doc, int page);
    void setPageColors(int mode);  // PageColors (core/RenderWorker.h)
    int currentPage() const;
    void stop() { m_watcher.waitForFinished(); }  // before the document is closed

signals:
    void closeRequested();

private:
    void build(const QVector<layout::Page>& pages);
    void applyFont();
    void applyColors();
    void changeFont(int step);

    ReaderBrowser* m_text;
    QLabel* m_status;
    QToolButton *m_smaller, *m_larger, *m_close;
    QFutureWatcher<QVector<layout::Page>> m_watcher;
    QPointer<PdfDocument> m_doc;
    int m_startPage = 0;
    int m_colors = 0;
    double m_pt = 16;
};

}  // namespace yeria
