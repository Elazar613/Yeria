// Yeria - the start screen: large task tiles ("Edit a PDF", "Remove a password" ...) and the
// recent files, at a size the user chooses. Made for people who find small text and small
// buttons hard: big targets, strong focus frame, full keyboard use, screen reader names.
#pragma once

#include <QAbstractButton>
#include <QColor>
#include <QIcon>
#include <QWidget>

#include <functional>

class QGridLayout;
class QLabel;
class QListWidget;
class QToolButton;
class QVBoxLayout;

namespace yeria {

// One large task button: a coloured circle with an icon, a title and a short description.
class TaskTile : public QAbstractButton {
    Q_OBJECT
public:
    TaskTile(const QString& icon, const QColor& color, const QString& title, const QString& description, QWidget* parent = nullptr);
    QSize sizeHint() const override;
    void setScale(double s);

protected:
    void paintEvent(QPaintEvent*) override;
    void keyPressEvent(QKeyEvent* e) override;
    void enterEvent(QEnterEvent*) override;
    void leaveEvent(QEvent*) override;

private:
    QString m_icon, m_title, m_desc;
    QColor m_color;
    double m_scale = 1.0;
    bool m_hover = false;
};

class HomePage : public QWidget {
    Q_OBJECT
public:
    struct Task {
        QString icon;
        QColor color;
        QString title;
        QString description;
        std::function<void()> run;
    };

    explicit HomePage(QWidget* parent = nullptr);
    void setTasks(const QVector<Task>& tasks);
    void setRecentFiles(const QStringList& files);
    void setScale(int percent);  // 100 .. 250

signals:
    void openRecent(const QString& path);
    void scaleRequested(int percent);

protected:
    void showEvent(QShowEvent* e) override;
    void resizeEvent(QResizeEvent* e) override;
    bool eventFilter(QObject* o, QEvent* e) override;
    void changeEvent(QEvent* e) override;

private:
    void relayout();
    int columns() const;

    QWidget* m_content;
    QWidget* m_column;  // everything, centred, as wide as the tiles
    QGridLayout* m_grid;
    QVector<TaskTile*> m_tiles;
    QVector<Task> m_tasks;
    QListWidget* m_recent;
    QWidget* m_margin;
    QWidget* m_side;     // the recent files: beside the tiles on a wide window, under them on a narrow one
    bool m_sideMode = false;
    QLabel* m_hint;
    QLabel *m_title, *m_question, *m_recentTitle, *m_sizeLabel, *m_sizeValue, *m_logo;
    QToolButton *m_smaller, *m_larger;
    int m_scale = 100;
    int m_columns = 0;
};

// Interface size for the whole application (menus, toolbars, dialogs): 100 = normal.
void applyUiScale(int percent);
QList<int> uiScaleSteps();

}  // namespace yeria
