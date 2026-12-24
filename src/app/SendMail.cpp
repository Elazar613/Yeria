#include "app/SendMail.h"

#include <QDir>
#include <QFileInfo>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <mapi.h>
#include <objbase.h>
#endif

namespace yeria {

MailResult sendFilesByMail(const QStringList& files, const QString& subject, const QString& body, QString* error) {
#ifdef _WIN32
    // Simple MAPI: every desktop e-mail program (Outlook, Thunderbird, Windows Mail ...) answers it
    HMODULE mapi = LoadLibraryExW(L"mapi32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);  // (Windows' own, not one put beside Yeria)
    if (!mapi) return MailResult::NoMailProgram;
    using SendW = ULONG(WINAPI*)(LHANDLE, ULONG_PTR, lpMapiMessageW, FLAGS, ULONG);
    auto send = reinterpret_cast<SendW>(GetProcAddress(mapi, "MAPISendMailW"));
    if (!send) {
        FreeLibrary(mapi);
        return MailResult::NoMailProgram;
    }
    const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    std::vector<std::wstring> paths, names;
    for (const QString& f : files) {
        paths.push_back(QDir::toNativeSeparators(QFileInfo(f).absoluteFilePath()).toStdWString());
        names.push_back(QFileInfo(f).fileName().toStdWString());
    }
    std::vector<MapiFileDescW> att(files.size());
    for (size_t i = 0; i < att.size(); ++i) {
        att[i].nPosition = ULONG(-1);
        att[i].lpszPathName = paths[i].data();
        att[i].lpszFileName = names[i].data();
    }
    std::wstring subj = subject.toStdWString();
    std::wstring text = body.toStdWString();
    MapiMessageW msg{};
    msg.lpszSubject = subj.data();
    if (!body.isEmpty()) msg.lpszNoteText = text.data();
    msg.nFileCount = ULONG(att.size());
    msg.lpFiles = att.empty() ? nullptr : att.data();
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
    Q_UNUSED(files);
    Q_UNUSED(subject);
    Q_UNUSED(body);
    Q_UNUSED(error);
    return MailResult::NoMailProgram;
#endif
}

}  // namespace yeria
