// Yeria - "Report a problem": what happened, in the user's words, with the technical details
// (version, Windows, screen, recent crashes) - and a document only if the user chooses to attach it.
#pragma once

#include <QDialog>

class QCheckBox;
class QPlainTextEdit;

namespace yeria {

class PdfDocument;

class ReportDialog : public QDialog {
    Q_OBJECT
public:
    // `doc`: the open document, which may be attached (unticked at first: documents are private)
    explicit ReportDialog(PdfDocument* doc, QWidget* parent = nullptr);
    static QString technicalDetails();

private:
    void createMail();
    PdfDocument* m_doc;
    QPlainTextEdit* m_what;
    QPlainTextEdit* m_details;
    QCheckBox* m_attach;
};

}  // namespace yeria
