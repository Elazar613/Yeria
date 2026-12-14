// Yeria - sending files by e-mail: a new message in the e-mail program (Outlook or whatever
// Windows uses for e-mail), with the files attached.
#pragma once

#include <QString>
#include <QStringList>

namespace yeria {

enum class MailResult { Opened, Cancelled, NoMailProgram, Failed };

// Opens a new message with `files` attached and `body` as its text. Waits until the message
// window is closed (call it away from the window thread). `error` gets a reason on Failed.
MailResult sendFilesByMail(const QStringList& files, const QString& subject, const QString& body = {}, QString* error = nullptr);
inline MailResult sendFileByMail(const QString& file, const QString& subject, QString* error = nullptr) {
    return sendFilesByMail({file}, subject, {}, error);
}

}  // namespace yeria
