// Yeria - choosing the keyboard shortcuts of the commands (Edit > Keyboard shortcuts).
#pragma once

#include <QDialog>
#include <QHash>
#include <QKeySequence>

class QLabel;
class QLineEdit;
class QPushButton;
class QTreeWidget;
class QTreeWidgetItem;

namespace yeria {

class KeyBox;

class ShortcutsDialog : public QDialog {
    Q_OBJECT
public:
    explicit ShortcutsDialog(QWidget* parent = nullptr);
    void accept() override;

private:
    QTreeWidgetItem* currentCommand() const;
    void showCurrent();
    void filter(const QString& words);
    void setKeys(QTreeWidgetItem* it, const QKeySequence& k);  // in the list only, until OK
    void keysPressed(const QKeySequence& k);
    void restoreAll();
    void say(const QString& message, bool problem = false);

    QTreeWidget* m_list;
    QLineEdit* m_search;
    KeyBox* m_box;
    QLabel *m_for, *m_message;
    QPushButton *m_none, *m_usual;
    QHash<QString, QKeySequence> m_keys;
};

}  // namespace yeria
