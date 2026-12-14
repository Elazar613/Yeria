// Yeria - sidebar panels.
#pragma once

#include "core/PdfDocument.h"
#include "core/Signer.h"

#include <QListWidget>
#include <functional>
#include <QPointer>
#include <QTimer>
#include <QTreeWidget>
#include <QWidget>

class QLabel;
class QPushButton;

namespace yeria {

class ThumbnailPanel : public QListWidget {
    Q_OBJECT
public:
    explicit ThumbnailPanel(QWidget* parent = nullptr);
    ~ThumbnailPanel() override;
    void setDocument(PdfDocument* doc);
    void setCurrentPage(int page);
    QList<int> selectedPages() const;

signals:
    void pageActivated(int page);
    void requestRotate(const QList<int>& pages, int quarterTurns);
    void requestDelete(const QList<int>& pages);
    void requestExtract(const QList<int>& pages);
    void requestInsertBlank(int at);
    void requestInsertFile(int at);
    void requestMove(const QList<int>& pages, int dest);
    void requestInsertFiles(const QStringList& files, int at);
    void requestPrint(const QList<int>& pages);

protected:
    void dropEvent(QDropEvent* e) override;
    void dragEnterEvent(QDragEnterEvent* e) override;
    void dragMoveEvent(QDragMoveEvent* e) override;
    void contextMenuEvent(QContextMenuEvent* e) override;
    void resizeEvent(QResizeEvent* e) override;
    void scrollContentsBy(int dx, int dy) override;
    void keyPressEvent(QKeyEvent* e) override;

private slots:
    void rebuild();
    void onRendered(quintptr client, const void* core, int page, double scale, const QImage& img, const QRect& clip);
    void requestVisible();
    void onPageChanged(int page);

private:
    QPointer<PdfDocument> m_doc;
    QTimer m_timer;
    int m_thumbWidth = 110;
    QHash<int, bool> m_have;
};

// The bookmarks: click to go there; add (the current page), rename, delete, move and indent
// them like in Acrobat. Changes are sent as a whole new outline (one undo step each).
class OutlinePanel : public QTreeWidget {
    Q_OBJECT
public:
    explicit OutlinePanel(QWidget* parent = nullptr);
    void setDocument(PdfDocument* doc);
    bool isEmpty() const { return topLevelItemCount() == 0; }
    // where a new bookmark points: page, PDF y (-1: whole page), and its suggested name
    void setPlaceProvider(std::function<void(int* page, double* top, QString* name)> f) { m_place = std::move(f); }
    void addBookmark();  // after the selected one, named and ready to rename
signals:
    void pageActivated(int page, double top);
    void outlineEdited(const QVector<OutlineNode>& outline, const QString& undoLabel);
protected:
    void contextMenuEvent(QContextMenuEvent* e) override;
    void keyPressEvent(QKeyEvent* e) override;
    void dropEvent(QDropEvent* e) override;
private slots:
    void rebuild();
private:
    QVector<OutlineNode> collect() const;
    void commit(const QString& label);
    void moveSelected(int delta);
    void indentSelected(bool in);
    void removeSelected();
    void setSelectedHere();
    QPointer<PdfDocument> m_doc;
    std::function<void(int*, double*, QString*)> m_place;
    bool m_building = false;
    QString m_renameFrom;
    QVector<int> m_selectPath;
    const void* m_lastDoc = nullptr;  // to select after the outline comes back from the document
};

class AnnotationPanel : public QTreeWidget {
    Q_OBJECT
public:
    explicit AnnotationPanel(QWidget* parent = nullptr);
    void setDocument(PdfDocument* doc);
signals:
    void annotationActivated(int page, int index);
    void pageActivated(int page);
public slots:
    void rebuild();
protected:
    void contextMenuEvent(QContextMenuEvent* e) override;
    void keyPressEvent(QKeyEvent* e) override;
private:
    QPointer<PdfDocument> m_doc;
    QTimer m_timer;
};

class AttachmentPanel : public QWidget {
    Q_OBJECT
public:
    explicit AttachmentPanel(QWidget* parent = nullptr);
    void setDocument(PdfDocument* doc);
    int count() const;
public slots:
    void rebuild();
private:
    void saveSelected();
    void addFile();
    void removeSelected();
    QPointer<PdfDocument> m_doc;
    QTreeWidget* m_list;
};

class SignaturePanel : public QWidget {
    Q_OBJECT
public:
    explicit SignaturePanel(QWidget* parent = nullptr);
    void setDocument(PdfDocument* doc);
    const QVector<SignatureStatus>& results() const { return m_results; }
signals:
    void pageActivated(int page);
    void openSignedRevision(const QByteArray& data, const QString& title);
    void verified(const QVector<SignatureStatus>& results);
public slots:
    void verify();
private:
    void showDetails(int index);
    QPointer<PdfDocument> m_doc;
    QTreeWidget* m_list;
    QLabel* m_summary;
    QVector<SignatureStatus> m_results;
};

}  // namespace yeria
