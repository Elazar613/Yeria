// Yeria - sending a file by e-mail: a new message in the e-mail program (Outlook or whatever
// Windows uses for e-mail), with the file attached.
#pragma once

#include <QString>

namespace yeria {

enum class MailResult { Opened, Cancelled, NoMailProgram, Failed };

// Opens a new message with `file` attached. Waits until the message window is closed
// (call it away from the window thread). `error` gets a reason on Failed.
MailResult sendFileByMail(const QString& file, const QString& subject, QString* error = nullptr);

}  // namespace yeria
