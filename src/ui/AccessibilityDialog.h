// Yeria - the accessibility check: what was found, by category, with a button to fix each
// problem that can be fixed automatically, and one to fix them all.
#pragma once

#include "core/Accessibility.h"

#include <QDialog>

#include <functional>

class QLabel;
class QPushButton;
class QTreeWidget;
class QTreeWidgetItem;

namespace yeria {

class AccessibilityDialog : public QDialog {
    Q_OBJECT
public:
    // `runCheck` checks the document; `fix` fixes one item, `fixAll` everything automatic; both
    // return true when the document changed (then it is checked again).
    AccessibilityDialog(std::function<access::Report()> runCheck, std::function<bool(const access::Item&)> fix,
                        std::function<bool(const access::Report&)> fixAll, QWidget* parent = nullptr);

    void refresh();

private:
    void showDetail(QTreeWidgetItem* item);

    std::function<access::Report()> m_check;
    std::function<bool(const access::Item&)> m_fix;
    std::function<bool(const access::Report&)> m_fixAll;
    access::Report m_report;
    QLabel* m_summary;
    QLabel* m_detail;
    QTreeWidget* m_tree;
    QPushButton* m_fixAllBtn;
};

}  // namespace yeria
