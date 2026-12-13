// Yeria - installs the Word add-in (addins/word) for the current user.
// No administrator rights: everything goes under HKEY_CURRENT_USER.
#pragma once

#include <QString>

namespace yeria::wordaddin {

// 64 or 32 for the installed Word, 0 when Word is not installed.
int wordBitness();
// The add-in DLL for that bitness, next to yeria.exe (empty if it is missing).
QString addinDll(int bitness);
bool isInstalled();
bool install(QString* error);
bool uninstall(QString* error);
// Word is running (it loads add-ins when it starts).
bool wordRunning();

}  // namespace yeria::wordaddin
