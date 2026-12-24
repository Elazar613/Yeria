// Yeria - local AI assistant (Ollama). Document text never leaves the computer
// unless the user points the server address elsewhere.
#pragma once

#include <QPointer>
#include <QWidget>

class QComboBox;
class QLineEdit;
class QNetworkAccessManager;
class QNetworkReply;
class QPushButton;
class QTextBrowser;

namespace yeria {
class PdfDocument;

class AiAssistant : public QWidget {
    Q_OBJECT
public:
    explicit AiAssistant(QWidget* parent = nullptr);

protected:
    void showEvent(QShowEvent* e) override;

public:
    void setDocument(PdfDocument* doc);
    void setSelectionProvider(std::function<QString()> fn) { m_selection = std::move(fn); }

private:
    void refreshModels();
    void ask(const QString& question, bool includeDocument);
    void appendMessage(const QString& who, const QString& text);
    QString documentText(int maxChars) const;

    QPointer<PdfDocument> m_doc;
    QNetworkAccessManager* m_net;
    bool m_looked = false;
    QPointer<QNetworkReply> m_reply;
    QComboBox* m_model;
    QTextBrowser* m_chat;
    QLineEdit* m_input;
    QPushButton *m_send, *m_stop;
    QString m_answer;
    QString m_history;
    std::function<QString()> m_selection;
    QByteArray m_buffer;
    // Ollama is started when it is not running, and a question asked meanwhile waits for it
    bool startOllama();
    int m_startTries = 0;
    QString m_pending;
    bool m_pendingDoc = false;
};

}  // namespace yeria
