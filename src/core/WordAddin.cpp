#include "core/WordAddin.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSettings>

#include <windows.h>
#include <tlhelp32.h>

namespace yeria::wordaddin {

static const char* kClsid = "{01FA2BB8-15A1-4501-A2CF-29B765BB9085}";
static const char* kProgId = "Yeria.WordAddin";

static QString tr(const char* s) { return QCoreApplication::translate("yeria::wordaddin", s); }

static QString winwordPath() {
    for (const char* key : {"HKEY_LOCAL_MACHINE\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths\\Winword.exe",
                            "HKEY_LOCAL_MACHINE\\SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\App Paths\\Winword.exe",
                            "HKEY_CURRENT_USER\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths\\Winword.exe"}) {
        QSettings reg(QString::fromLatin1(key), QSettings::NativeFormat);
        const QString p = reg.value(QStringLiteral("Default")).toString();
        if (!p.isEmpty() && QFileInfo::exists(p)) return p;
    }
    return {};
}

int wordBitness() {
    // the machine type in WINWORD.EXE's PE header
    QFile f(winwordPath());
    if (!f.open(QIODevice::ReadOnly)) return 0;
    const QByteArray head = f.read(4096);
    if (head.size() < 0x40 || head[0] != 'M' || head[1] != 'Z') return 0;
    const quint32 pe = *reinterpret_cast<const quint32*>(head.constData() + 0x3C);
    if (pe + 6 > quint32(head.size())) return 0;
    const quint16 machine = *reinterpret_cast<const quint16*>(head.constData() + pe + 4);
    return machine == 0x8664 || machine == 0xAA64 ? 64 : machine == 0x14C ? 32 : 0;
}

QString addinDll(int bitness) {
    const QString p = QDir(QCoreApplication::applicationDirPath()).filePath(bitness == 32 ? QStringLiteral("YeriaWordAddin32.dll") : QStringLiteral("YeriaWordAddin64.dll"));
    return QFileInfo::exists(p) ? QDir::toNativeSeparators(p) : QString();
}

// 32-bit Office reads per-user COM classes from the WOW6432Node view.
static QString classesRoot(int bitness) {
    return bitness == 32 ? QStringLiteral("HKEY_CURRENT_USER\\Software\\Classes\\WOW6432Node") : QStringLiteral("HKEY_CURRENT_USER\\Software\\Classes");
}

static QString officeKey() { return QStringLiteral("HKEY_CURRENT_USER\\Software\\Microsoft\\Office\\Word\\Addins\\%1").arg(QLatin1String(kProgId)); }

bool isInstalled() {
    QSettings office(officeKey(), QSettings::NativeFormat);
    if (office.value(QStringLiteral("LoadBehavior")).toInt() != 3) return false;
    QSettings cls(classesRoot(wordBitness()) + QStringLiteral("\\CLSID\\%1\\InprocServer32").arg(QLatin1String(kClsid)), QSettings::NativeFormat);
    return QFileInfo::exists(cls.value(QStringLiteral("Default")).toString());
}

bool install(QString* error) {
    const int bits = wordBitness();
    if (bits == 0) {
        if (error) *error = tr("Microsoft Word is not installed on this computer.");
        return false;
    }
    const QString dll = addinDll(bits);
    if (dll.isEmpty()) {
        if (error) *error = tr("The %1-bit Word add-in is missing from Yeria's folder.").arg(bits);
        return false;
    }
    const QString root = classesRoot(bits);
    {
        QSettings c(root + QStringLiteral("\\CLSID\\%1").arg(QLatin1String(kClsid)), QSettings::NativeFormat);
        c.setValue(QStringLiteral("Default"), QStringLiteral("Yeria Word Add-in"));
        c.setValue(QStringLiteral("InprocServer32/Default"), dll);
        c.setValue(QStringLiteral("InprocServer32/ThreadingModel"), QStringLiteral("Apartment"));
        c.setValue(QStringLiteral("ProgID/Default"), QLatin1String(kProgId));
        c.sync();
        if (c.status() != QSettings::NoError) {
            if (error) *error = tr("Cannot write to the registry.");
            return false;
        }
    }
    {
        QSettings p(root + QStringLiteral("\\%1").arg(QLatin1String(kProgId)), QSettings::NativeFormat);
        p.setValue(QStringLiteral("Default"), QStringLiteral("Yeria Word Add-in"));
        p.setValue(QStringLiteral("CLSID/Default"), QLatin1String(kClsid));
    }
    {
        QSettings o(officeKey(), QSettings::NativeFormat);
        o.setValue(QStringLiteral("FriendlyName"), QStringLiteral("Yeria"));
        o.setValue(QStringLiteral("Description"), QStringLiteral("Yeria PDF: open as PDF, sign, save as Markdown"));
        o.setValue(QStringLiteral("LoadBehavior"), 3);  // load at startup
        o.sync();
    }
    // a previous crash may have made Word disable the add-in: clear that for our add-in only
    for (const char* ver : {"16.0", "15.0"}) {
        QSettings dis(QStringLiteral("HKEY_CURRENT_USER\\Software\\Microsoft\\Office\\%1\\Word\\Resiliency\\DoNotDisableAddinList").arg(QLatin1String(ver)),
                      QSettings::NativeFormat);
        dis.setValue(QLatin1String(kProgId), 1);
    }
    return isInstalled();
}

bool uninstall(QString* error) {
    for (int bits : {64, 32}) {
        QSettings(classesRoot(bits) + QStringLiteral("\\CLSID"), QSettings::NativeFormat).remove(QLatin1String(kClsid));
        QSettings(classesRoot(bits), QSettings::NativeFormat).remove(QLatin1String(kProgId));
    }
    QSettings(QStringLiteral("HKEY_CURRENT_USER\\Software\\Microsoft\\Office\\Word\\Addins"), QSettings::NativeFormat).remove(QLatin1String(kProgId));
    if (isInstalled()) {
        if (error) *error = tr("Cannot write to the registry.");
        return false;
    }
    return true;
}

bool wordRunning() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W e{sizeof e};
    bool found = false;
    for (BOOL ok = Process32FirstW(snap, &e); ok && !found; ok = Process32NextW(snap, &e))
        found = _wcsicmp(e.szExeFile, L"WINWORD.EXE") == 0;
    CloseHandle(snap);
    return found;
}

}  // namespace yeria::wordaddin
