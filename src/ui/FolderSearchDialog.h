// Yeria - finding a word in every document of a folder, without opening them.
#pragma once

#include "core/FolderSearch.h"

#include <QFuture>
#include <QWidget>

#include <atomic>
#include <memory>

class QCheckBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTreeWidget;
class QTreeWidgetItem;

namespace yeria {

class FolderSearchDialog : public QWidget {
    Q_OBJECT
public:
    explicit FolderSearchDialog(QWidget* parent = nullptr);
    ~FolderSearchDialog() override;
    void setFolder(const QString& folder);
    void search(const QString& query);  // fills in the words and starts

signals:
    // a result was chosen: open the file at the page (-1: no pages) and find the words there
    void openRequested(const QString& path, int page, const QString& query);

private:
    void start();
    void stop();
    void finished(bool cancelled);
    void addResult(const foldersearch::FileResult& r, int done, int total);
    void activate(QTreeWidgetItem* item);
    void updateStatus();

    QLineEdit* m_folder;
    QLineEdit* m_query;
    QCheckBox* m_sub;
    QCheckBox* m_case;
    QCheckBox* m_whole;
    QCheckBox* m_office;
    QPushButton* m_go;
    QLabel* m_status;
    QTreeWidget* m_tree;
    QFuture<void> m_future;
    std::shared_ptr<std::atomic<bool>> m_cancel;
    bool m_running = false;
    QString m_runQuery;
    int m_done = 0, m_total = 0, m_files = 0, m_hits = 0, m_skipped = 0;
};

}  // namespace yeria
