// Yeria - comparing two versions of a document: both side by side, the changes listed and
// marked on each (added in green, deleted in red, changed in orange).
#pragma once

#include "core/Compare.h"

#include <QWidget>

#include <memory>

class QLabel;
class QListWidget;
class QPushButton;

namespace yeria {

class PdfDocument;
class PdfView;

class CompareWindow : public QWidget {
    Q_OBJECT
public:
    // Asks for the two files (the older one suggested), compares them and shows the result.
    static void start(QWidget* parent, const QString& suggestedOld = {});
    // Compares the two files and shows the result (Word files are turned into PDF first).
    static void compareFiles(QWidget* parent, const QString& oldPath, const QString& newPath, const compare::Options& opt = {});

    CompareWindow(std::unique_ptr<PdfDocument> older, std::unique_ptr<PdfDocument> newer, const QString& oldName, const QString& newName,
                  compare::Result result, QWidget* parent = nullptr);
    ~CompareWindow() override;

private:
    void showChange(int index);
    void step(int delta);
    void markCopy();
    void saveReport();

    std::unique_ptr<PdfDocument> m_old, m_new;
    QString m_oldName, m_newName;
    compare::Result m_result;
    PdfView* m_oldView = nullptr;
    PdfView* m_newView = nullptr;
    QListWidget* m_list = nullptr;
    QLabel* m_summary = nullptr;
    QPushButton* m_prev = nullptr;
    QPushButton* m_next = nullptr;
};

}  // namespace yeria
