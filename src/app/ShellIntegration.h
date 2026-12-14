// Yeria - its place in Windows: "Open with" and "Edit with Yeria" for PDF files, and being
// offered as the default PDF program. Everything is for the current user only (no administrator).
// Windows does not let a program make itself the default: the user confirms it in Settings.
#pragma once

#include <QString>

namespace yeria::shell {

// registers Yeria for PDF files: "Open with", "Edit with Yeria" on the right-click menu, and the
// entry Windows lists among the programs that can be the default (installer and app alike)
void registerApp();
// takes all of that away again (the uninstaller); a default chosen by the user is Windows' to change
void unregisterApp();
// is Yeria the program Windows opens PDF files with?
bool isDefaultForPdf();
// Windows' Default apps settings, at Yeria's page where Windows can show it
void openDefaultAppsSettings();
// the ProgID of Yeria's PDF documents (the installer uses the same one)
QString progId();

}  // namespace yeria::shell
