// Yeria - one action on many files at once (compress a folder, make archive copies, convert
// to Word ...). The originals are never changed: the results go to a folder of their own.
#pragma once

#include <QDialog>
#include <QFutureWatcher>
#include <QStringList>
#include <atomic>

class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QStackedWidget;

namespace yeria {

class BatchDialog : public QDialog {
    Q_OBJECT
public:
    explicit BatchDialog(QWidget* parent = nullptr);
    void addFiles(const QStringList& files);

protected:
    void dragEnterEvent(QDragEnterEvent* e) override;
    void dropEvent(QDropEvent* e) override;
    void reject() override;

private:
    struct Action {
        QString tool;     // the tool that does the work (see McpServer)
        QString suffix;   // added to the file name
        QString ext;      // of the result
        bool office = false;  // works on Word/Excel/PowerPoint files, not PDF
    };
    void updateState();
    void start();
    void finished();
    QString resultPath(const QString& file, const Action& a) const;

    QListWidget* m_list;
    QLabel* m_count;
    QComboBox* m_action;
    QStackedWidget* m_options;
    QLineEdit *m_watermark, *m_password, *m_password2, *m_folder;
    QComboBox* m_numbersAt;
    QProgressBar* m_progress;
    QLabel* m_status;
    QPlainTextEdit* m_report;
    QPushButton *m_start, *m_openFolder, *m_close;
    QList<Action> m_actions;
    QFutureWatcher<void> m_watcher;
    std::atomic_bool m_cancel{false};
    int m_ok = 0;
    QStringList m_failed;
};

}  // namespace yeria
