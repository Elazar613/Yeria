#include "app/SendMail.h"

#include <QDir>
#include <QFileInfo>

#ifdef _WIN32
#include <windows.h>
#include <mapi.h>
#include <objbase.h>
#endif

namespace yeria {

MailResult sendFileByMail(const QString& file, const QString& subject, QString* error) {
#ifdef _WIN32
    // Simple MAPI: every desktop e-mail program (Outlook, Thunderbird, Windows Mail ...) answers it
    HMODULE mapi = LoadLibraryW(L"mapi32.dll");
    if (!mapi) return MailResult::NoMailProgram;
    using SendW = ULONG(WINAPI*)(LHANDLE, ULONG_PTR, lpMapiMessageW, FLAGS, ULONG);
    auto send = reinterpret_cast<SendW>(GetProcAddress(mapi, "MAPISendMailW"));
    if (!send) {
        FreeLibrary(mapi);
        return MailResult::NoMailProgram;
    }
    const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    std::wstring path = QDir::toNativeSeparators(QFileInfo(file).absoluteFilePath()).toStdWString();
    std::wstring name = QFileInfo(file).fileName().toStdWString();
    std::wstring subj = subject.toStdWString();
    MapiFileDescW att{};
    att.nPosition = ULONG(-1);
    att.lpszPathName = path.data();
    att.lpszFileName = name.data();
    MapiMessageW msg{};
    msg.lpszSubject = subj.data();
    msg.nFileCount = 1;
    msg.lpFiles = &att;
    const ULONG r = send(0, 0, &msg, MAPI_DIALOG | MAPI_LOGON_UI, 0);
    if (SUCCEEDED(co)) CoUninitialize();
    FreeLibrary(mapi);
    switch (r) {
    case SUCCESS_SUCCESS: return MailResult::Opened;
    case MAPI_E_USER_ABORT: return MailResult::Cancelled;
    case MAPI_E_LOGIN_FAILURE:
    case MAPI_E_NOT_SUPPORTED:
    case MAPI_E_FAILURE: return MailResult::NoMailProgram;  // usually: no e-mail program is set up
    default:
        if (error) *error = QStringLiteral("MAPI %1").arg(r);
        return MailResult::Failed;
    }
#else
    Q_UNUSED(file);
    Q_UNUSED(subject);
    Q_UNUSED(error);
    return MailResult::NoMailProgram;
#endif
}

}  // namespace yeria
