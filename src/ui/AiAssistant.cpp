#include "ui/AiAssistant.h"

#include "app/Icons.h"
#include "app/Settings.h"
#include "core/Translate.h"
#include "core/PdfDocument.h"

#include <QMessageBox>
#include <QComboBox>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QTimer>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPushButton>
#include <QScrollBar>
#include <QTextBrowser>
#include <QToolButton>
#include <QUrl>
#include <QShowEvent>
#include <QVBoxLayout>

namespace yeria {

AiAssistant::AiAssistant(QWidget* parent) : QWidget(parent), m_net(new QNetworkAccessManager(this)) {
    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(4, 4, 4, 4);
    auto* top = new QHBoxLayout;
    m_model = new QComboBox(this);
    m_model->setToolTip(tr("Ollama model"));
    auto* refresh = new QToolButton(this);
    refresh->setIcon(Icons::get("refresh"));
    refresh->setToolTip(tr("Reload model list"));
    top->addWidget(m_model, 1);
    top->addWidget(refresh);
    lay->addLayout(top);
    auto* quick = new QHBoxLayout;
    auto* summarize = new QPushButton(tr("Summarize"), this);
    auto* more = new QToolButton(this);
    more->setText(tr("More"));
    more->setPopupMode(QToolButton::InstantPopup);
    auto* menu = new QMenu(more);
    menu->addAction(tr("Key points as a list"), this, [this] { ask(tr("List the key points of this document as short bullet points."), true); });
    menu->addAction(tr("Explain in simple words"), this, [this] { ask(tr("Explain this document in simple words."), true); });
    menu->addAction(tr("What do I need to fill or do?"), this, [this] {
        ask(tr("This is probably a form or official letter. What does the reader need to fill in, attach or do, and by when?"), true);
    });
    menu->addAction(tr("Translate selection to English"), this, [this] {
        QString sel = m_selection ? m_selection() : QString();
        if (sel.isEmpty()) appendMessage(tr("Assistant"), tr("Select text in the document first."));
        else ask(tr("Translate to English:\n\n%1").arg(sel), false);
    });
    menu->addAction(tr("Translate selection to Hebrew"), this, [this] {
        QString sel = m_selection ? m_selection() : QString();
        if (sel.isEmpty()) appendMessage(tr("Assistant"), tr("Select text in the document first."));
        else ask(tr("Translate to Hebrew:\n\n%1").arg(sel), false);
    });
    more->setMenu(menu);
    quick->addWidget(summarize);
    quick->addWidget(more);
    quick->addStretch();
    lay->addLayout(quick);
    m_chat = new QTextBrowser(this);
    m_chat->setOpenExternalLinks(false);
    lay->addWidget(m_chat, 1);
    auto* bottom = new QHBoxLayout;
    m_input = new QLineEdit(this);
    m_input->setPlaceholderText(tr("Ask about the document..."));
    m_send = new QPushButton(Icons::get("chevron-left"), QString(), this);
    m_send->setToolTip(tr("Send"));
    m_stop = new QPushButton(Icons::get("x"), QString(), this);
    m_stop->setToolTip(tr("Stop"));
    m_stop->setEnabled(false);
    bottom->addWidget(m_input, 1);
    bottom->addWidget(m_send);
    bottom->addWidget(m_stop);
    lay->addLayout(bottom);
    auto* note = new QLabel(tr("Runs locally with Ollama - your document stays on this computer."), this);
    note->setWordWrap(true);
    note->setStyleSheet("color: gray; font-size: 8pt");
    lay->addWidget(note);

    connect(refresh, &QToolButton::clicked, this, &AiAssistant::refreshModels);
    connect(summarize, &QPushButton::clicked, this, [this] { ask(tr("Summarize this document in a few short paragraphs."), true); });
    auto send = [this] {
        QString q = m_input->text().trimmed();
        if (q.isEmpty()) return;
        m_input->clear();
        ask(q, true);
    };
    connect(m_send, &QPushButton::clicked, this, send);
    connect(m_input, &QLineEdit::returnPressed, this, send);
    connect(m_stop, &QPushButton::clicked, this, [this] {
        if (m_reply) m_reply->abort();
    });
}

// Ollama is looked for (and started) only when a person opens the assistant, not with every document.
void AiAssistant::showEvent(QShowEvent* e) {
    QWidget::showEvent(e);
    if (e->spontaneous() || m_looked) return;
    m_looked = true;
    refreshModels();
}

void AiAssistant::setDocument(PdfDocument* doc) {
    m_doc = doc;
    m_history.clear();
}

void AiAssistant::refreshModels() {
    QUrl url(Settings::instance().ollamaUrl() + "/api/tags");
    QNetworkRequest req(url);
    req.setTransferTimeout(4000);
    QNetworkReply* r = m_net->get(req);
    connect(r, &QNetworkReply::finished, this, [this, r] {
        r->deleteLater();
        QString keep = m_model->currentText();
        m_model->clear();
        if (r->error() != QNetworkReply::NoError) {
            m_model->setEnabled(false);
            // not running: start it (it takes some seconds), and look again
            if (m_startTries < 8 && (m_startTries > 0 || startOllama())) {
                ++m_startTries;
                m_model->addItem(tr("Starting Ollama..."));
                QTimer::singleShot(2500, this, &AiAssistant::refreshModels);
                return;
            }
            m_model->addItem(tr("Ollama is not running"));
            if (!m_pending.isEmpty()) {
                appendMessage(tr("Assistant"),
                              tr("The assistant works with Ollama, a free program that runs AI on this computer (nothing is sent out). "
                                 "Install it from ollama.com, then a model, for example: ollama pull gemma3. "
                                 "Or connect Claude or another AI program: Tools > Connect AI programs."));
                m_pending.clear();
            }
            m_startTries = 0;
            return;
        }
        m_startTries = 0;
        m_model->setEnabled(true);
        const auto models = QJsonDocument::fromJson(r->readAll()).object().value("models").toArray();
        for (const auto& m : models) {
            QString name = m.toObject().value("name").toString();
            if (!name.contains("embed", Qt::CaseInsensitive)) m_model->addItem(name);
        }
        if (m_model->count() == 0) {
            m_model->addItem(tr("No models - run: ollama pull qwen2.5"));
            m_model->setEnabled(false);
            return;
        }
        QString preferred = Settings::instance().ollamaModel();
        int idx = m_model->findText(preferred.isEmpty() ? keep : preferred);
        if (idx < 0) {  // prefer multilingual models that handle Hebrew well
            for (const char* p : {"qwen", "gemma", "llama3", "aya", "mistral"}) {
                for (int i = 0; i < m_model->count() && idx < 0; ++i)
                    if (m_model->itemText(i).startsWith(p) && !translate::runsElsewhere(m_model->itemText(i))) idx = i;
            }
        }
        for (int i = 0; i < m_model->count() && idx < 0; ++i)  // a model on this computer before one that is not
            if (!translate::runsElsewhere(m_model->itemText(i))) idx = i;
        if (idx >= 0) m_model->setCurrentIndex(idx);
        if (!m_pending.isEmpty()) {  // the question that waited for Ollama
            const QString q = m_pending;
            m_pending.clear();
            ask(q, m_pendingDoc);
        }
    });
}

bool AiAssistant::startOllama() {
    // Ollama's own tray program starts the server without a window
    const QString tray = QDir(qEnvironmentVariable("LOCALAPPDATA")).filePath(QStringLiteral("Programs/Ollama/ollama app.exe"));
    if (QFileInfo::exists(tray) && QProcess::startDetached(tray, {})) return true;
    QString exe = QStandardPaths::findExecutable(QStringLiteral("ollama"));
    if (exe.isEmpty()) {
        const QString local = QDir(qEnvironmentVariable("LOCALAPPDATA")).filePath(QStringLiteral("Programs/Ollama/ollama.exe"));
        if (QFileInfo::exists(local)) exe = local;
    }
    if (exe.isEmpty()) return false;
    QProcess p;
    p.setProgram(exe);
    p.setArguments({QStringLiteral("serve")});
#ifdef Q_OS_WIN
    p.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* a) { a->flags |= 0x08000000; });  // CREATE_NO_WINDOW
#endif
    return p.startDetached();
}

QString AiAssistant::documentText(int maxChars) const {
    if (!m_doc) return {};
    QString out;
    for (int p = 0; p < m_doc->pageCount() && out.size() < maxChars; ++p)
        out += QStringLiteral("[page %1]\n").arg(p + 1) + m_doc->readableText(p) + "\n";
    if (out.size() > maxChars) out = out.left(maxChars) + "\n[...]";
    return out;
}

void AiAssistant::appendMessage(const QString& who, const QString& text) {
    QString html = text.toHtmlEscaped().replace('\n', "<br>");
    m_chat->append(QStringLiteral("<p dir=\"auto\"><b>%1:</b><br>%2</p>").arg(who.toHtmlEscaped(), html));
}

void AiAssistant::ask(const QString& question, bool includeDocument) {
    if (!m_model->isEnabled() || m_model->currentText().isEmpty()) {
        // the answer comes once Ollama is up (it is started if needed)
        if (m_pending.isEmpty()) appendMessage(tr("Assistant"), tr("One moment, getting the assistant ready..."));
        m_pending = question;
        m_pendingDoc = includeDocument;
        refreshModels();
        return;
    }
    if (m_reply) m_reply->abort();
    QUrl url(Settings::instance().ollamaUrl() + "/api/chat");
    QString host = url.host();
    if (host != "127.0.0.1" && host != "localhost" && host != "::1") {
        appendMessage(tr("Assistant"), tr("Note: the server is not on this computer (%1). The document text will be sent there.").arg(host));
    }
    else if (translate::runsElsewhere(m_model->currentText()) &&
             QMessageBox::question(this, tr("Assistant"), tr("The model \"%1\" does not run on this computer but on the servers of Ollama. The question%2 will be sent there. Continue?")
                                                              .arg(m_model->currentText(), includeDocument ? tr(" and the text of the document") : QString())) != QMessageBox::Yes)
        return;
    appendMessage(tr("You"), question);
    QJsonArray messages;
    QString system = tr("You are a helpful assistant inside a PDF editor. Answer in the language of the user's question. "
                        "Be concise and accurate; say if the document does not contain the answer.");
    messages.append(QJsonObject{{"role", "system"}, {"content", system}});
    if (includeDocument && m_doc) {
        messages.append(QJsonObject{{"role", "user"}, {"content", tr("Document \"%1\":\n\n%2").arg(m_doc->displayName(), documentText(24000))}});
        messages.append(QJsonObject{{"role", "assistant"}, {"content", tr("I have read the document.")}});
    }
    if (!m_history.isEmpty()) messages.append(QJsonObject{{"role", "assistant"}, {"content", m_history.right(4000)}});
    messages.append(QJsonObject{{"role", "user"}, {"content", question}});
    QJsonObject body{{"model", m_model->currentText()}, {"messages", messages}, {"stream", true},
                     {"options", QJsonObject{{"num_ctx", 16384}}}};
    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    m_reply = m_net->post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
    m_answer.clear();
    m_buffer.clear();
    m_send->setEnabled(false);
    m_stop->setEnabled(true);
    m_chat->append(QStringLiteral("<p dir=\"auto\"><b>%1:</b></p>").arg(tr("Assistant").toHtmlEscaped()));
    QTextCursor startCursor = m_chat->textCursor();
    startCursor.movePosition(QTextCursor::End);
    int answerStart = startCursor.position();
    connect(m_reply, &QNetworkReply::readyRead, this, [this, answerStart] {
        m_buffer += m_reply->readAll();
        int nl;
        while ((nl = m_buffer.indexOf('\n')) >= 0) {
            QByteArray line = m_buffer.left(nl);
            m_buffer.remove(0, nl + 1);
            QJsonObject o = QJsonDocument::fromJson(line).object();
            m_answer += o.value("message").toObject().value("content").toString();
        }
        QTextCursor c = m_chat->textCursor();
        c.setPosition(answerStart);
        c.movePosition(QTextCursor::End, QTextCursor::KeepAnchor);
        c.insertText(m_answer);
        m_chat->verticalScrollBar()->setValue(m_chat->verticalScrollBar()->maximum());
    });
    connect(m_reply, &QNetworkReply::finished, this, [this] {
        if (m_reply->error() != QNetworkReply::NoError && m_reply->error() != QNetworkReply::OperationCanceledError)
            appendMessage(tr("Assistant"), m_reply->error() == QNetworkReply::ConnectionRefusedError
                                               ? tr("Ollama stopped. Ask again and it will be started.")
                                               : tr("Error: %1").arg(m_reply->errorString()));
        m_history += m_answer + "\n";
        m_reply->deleteLater();
        m_send->setEnabled(true);
        m_stop->setEnabled(false);
    });
}

}  // namespace yeria
