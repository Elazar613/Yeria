#include "app/ShellIntegration.h"

#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QSettings>
#include <QUrl>

#ifdef _WIN32
#include <windows.h>
#include <shlobj.h>
#endif

namespace yeria::shell {

QString progId() { return QStringLiteral("Yeria.Document"); }

void registerApp() {
#ifdef _WIN32
    const QString exe = QDir::toNativeSeparators(QCoreApplication::applicationFilePath());
    const QString open = QStringLiteral("\"%1\" \"%2\"").arg(exe, QStringLiteral("%1"));
    QSettings cls(QStringLiteral("HKEY_CURRENT_USER\\Software\\Classes"), QSettings::NativeFormat);
    const QString id = progId();
    cls.setValue(id + "/.", QStringLiteral("PDF Document (Yeria)"));
    cls.setValue(id + "/DefaultIcon/.", QStringLiteral("\"%1\",0").arg(exe));
    cls.setValue(id + "/shell/open/command/.", open);
    cls.setValue(".pdf/OpenWithProgids/" + id, QString());
    cls.setValue("Applications/yeria.exe/shell/open/command/.", open);
    cls.setValue("Applications/yeria.exe/SupportedTypes/.pdf", QString());
    // "Edit with Yeria" on the right-click menu of every PDF, whichever program opens them
    const QString verb = QStringLiteral("SystemFileAssociations/.pdf/shell/Yeria.Edit");
    cls.setValue(verb + "/MUIVerb", QCoreApplication::translate("yeria", "Edit with Yeria"));
    cls.setValue(verb + "/Icon", QStringLiteral("\"%1\",0").arg(exe));
    cls.setValue(verb + "/command/.", open);
    cls.sync();
    // offered among the programs that can open PDF files by default
    QSettings user(QStringLiteral("HKEY_CURRENT_USER\\Software"), QSettings::NativeFormat);
    user.setValue("Yeria/Capabilities/ApplicationName", QCoreApplication::translate("yeria", "Yeria"));
    user.setValue("Yeria/Capabilities/ApplicationDescription", QCoreApplication::translate("yeria", "Edit PDF files, forms and signatures"));
    user.setValue("Yeria/Capabilities/FileAssociations/.pdf", id);
    user.setValue("RegisteredApplications/Yeria", QStringLiteral("Software\\Yeria\\Capabilities"));
    user.sync();
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
#endif
}

void unregisterApp() {
#ifdef _WIN32
    QSettings cls(QStringLiteral("HKEY_CURRENT_USER\\Software\\Classes"), QSettings::NativeFormat);
    for (const QString& k : {progId(), QStringLiteral("Yeria.PDF"), QStringLiteral("Applications/yeria.exe"),
                             QStringLiteral("SystemFileAssociations/.pdf/shell/Yeria.Edit")})
        cls.remove(k);
    cls.remove(".pdf/OpenWithProgids/" + progId());
    cls.remove(QStringLiteral(".pdf/OpenWithProgids/Yeria.PDF"));
    cls.sync();
    QSettings user(QStringLiteral("HKEY_CURRENT_USER\\Software"), QSettings::NativeFormat);
    user.remove(QStringLiteral("Yeria/Capabilities"));
    user.remove(QStringLiteral("RegisteredApplications/Yeria"));
    user.sync();
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
#endif
}

bool isDefaultForPdf() {
#ifdef _WIN32
    QSettings choice(QStringLiteral("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts\\.pdf\\UserChoice"),
                     QSettings::NativeFormat);
    const QString id = choice.value(QStringLiteral("ProgId")).toString();
    return id.compare(progId(), Qt::CaseInsensitive) == 0 || id.compare(QLatin1String("Yeria.PDF"), Qt::CaseInsensitive) == 0 ||
           id.compare(QLatin1String("Applications\\yeria.exe"), Qt::CaseInsensitive) == 0;
#else
    return false;
#endif
}

void openDefaultAppsSettings() {
    // Windows 11 opens Yeria's own page there; older Windows the general one
    QDesktopServices::openUrl(QUrl(QStringLiteral("ms-settings:defaultapps?registeredAppUser=Yeria")));
}

}  // namespace yeria::shell
