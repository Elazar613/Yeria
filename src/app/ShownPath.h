// Yeria - a file path as people should see it inside Hebrew text: with Windows backslashes and
// kept left to right as one piece (else "C:" and the folders jump around in a right-to-left
// message, menu or tool tip).
#pragma once

#include <QChar>
#include <QCoreApplication>
#include <QFileInfo>
#include <QDir>
#include <QString>

namespace yeria {

inline QString shownPath(const QString& path) {
    // U+2066 LEFT-TO-RIGHT ISOLATE ... U+2069 POP DIRECTIONAL ISOLATE
    return QChar(0x2066) + QDir::toNativeSeparators(path) + QChar(0x2069);
}

// For a "saved" message: the file name, and the folder by its own name only (a whole path is
// long, wraps badly and says little to most people; "Show in folder" opens it).
inline QString shownFileAndFolder(const QString& path) {
    const QFileInfo fi(path);
    QString folder = QFileInfo(fi.absolutePath()).fileName();
    if (folder.isEmpty()) folder = fi.absolutePath();  // a drive: "C:/"
    return QChar(0x2068) + fi.fileName() + QChar(0x2069) + QLatin1Char('\n') +
           QCoreApplication::translate("yeria", "in the folder \"%1\"").arg(QChar(0x2068) + QDir::toNativeSeparators(folder) + QChar(0x2069));
}

}  // namespace yeria
