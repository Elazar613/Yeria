// Yeria - free, open source PDF editor.
#include "app/Icons.h"
#include "app/Settings.h"
#include "app/ShellIntegration.h"
#include "core/WordAddin.h"
#include "core/Pdfium.h"
#include "core/RenderWorker.h"
#include "ui/DocumentTab.h"
#include "ui/HomePage.h"
#include "ui/MainWindow.h"
#include "ui/UiScript.h"
#include "ui/PdfView.h"
#include "ui/PreferencesDialog.h"

#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QLibraryInfo>
#include <QLocalServer>
#include <QLocalSocket>
#include <QStyleFactory>
#include <QTranslator>

#include <algorithm>

using namespace yeria;

static QString instanceName() { return QStringLiteral("Yeria-%1%2").arg(qEnvironmentVariable("USERNAME"), qEnvironmentVariableIsSet("YERIA_UISCRIPT") ? QStringLiteral("-test%1").arg(QCoreApplication::applicationPid()) : QString()); }

// If another Yeria window is running, hand the files to it and return true.
static bool forwardToRunningInstance(const QStringList& files) {
    QLocalSocket s;
    s.connectToServer(instanceName());
    if (!s.waitForConnected(300)) return false;
    QByteArray msg = files.join('\n').toUtf8();
    if (msg.isEmpty()) msg = "\n";
    s.write(msg);
    s.waitForBytesWritten(1000);
    s.disconnectFromServer();
    return true;
}

int main(int argc, char* argv[]) {
    QApplication::setHighDpiScaleFactorRoundingPolicy(Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("Yeria"));
    QApplication::setOrganizationName(QStringLiteral("Yeria"));
    QApplication::setApplicationVersion(QStringLiteral(YERIA_VERSION));
    QApplication::setWindowIcon(Icons::appIcon());

    // yeria [--new-window] [--find "text"] [--zoom percent] [file ...]
    //       [--compare <older> <newer>] [--search-folder <folder> ["words"]]
    //       [--import <pdf> [--name <title>] [--sign]]   (a PDF made by the Word add-in: opened as a
    //                                                    new document, the temporary file is removed)
    QStringList files;
    QString findText;
    double zoomPercent = 0;
    const QStringList args = app.arguments().mid(1);
    for (int i = 0; i < args.size(); ++i) {
        const QString& a = args[i];
        if (a == "--find" && i + 1 < args.size()) findText = args[++i];
        else if (a == "--import" && i + 1 < args.size()) {
            QString path = QFileInfo(args[++i]).absoluteFilePath(), name;
            bool sign = false;
            while (i + 1 < args.size() && (args[i + 1] == "--name" || args[i + 1] == "--sign")) {
                if (args[++i] == "--sign") sign = true;
                else if (i + 1 < args.size()) name = args[++i];
            }
            // travels to an already running Yeria like a file name
            files << QStringLiteral("yeria-import:%1\t%2\t%3").arg(path, name, sign ? QStringLiteral("sign") : QString());
        }
        else if (a == "--zoom" && i + 1 < args.size()) zoomPercent = args[++i].toDouble();
        else if (a == "--compare" && i + 2 < args.size()) {
            const QString older = QFileInfo(args[i + 1]).absoluteFilePath(), newer = QFileInfo(args[i + 2]).absoluteFilePath();
            i += 2;
            files << QStringLiteral("yeria-compare:%1\t%2").arg(older, newer);
        } else if (a == "--search-folder" && i + 1 < args.size()) {
            const QString folder = QFileInfo(args[++i]).absoluteFilePath();
            const QString words = i + 1 < args.size() && !args[i + 1].startsWith("--") ? args[++i] : QString();
            files << QStringLiteral("yeria-search:%1\t%2").arg(folder, words);
        }
        else if (!a.startsWith("--")) files << QFileInfo(a).absoluteFilePath();
    }
    // yeria --register / --unregister: the installer puts Yeria in Windows' menus, or takes it away
    // yeria --install-word-addin: the installer adds Yeria to Word (when the user left that box ticked)
    const bool shellOnly = args.contains("--register") || args.contains("--unregister") || args.contains("--install-word-addin");
    if (!shellOnly && !app.arguments().contains("--new-window") && forwardToRunningInstance(files)) return 0;

    auto& settings = Settings::instance();
    // ---- language
    const QString lang = settings.language();
    QTranslator qtTr, appTr;
    if (lang != "en") {
        const QString qtDir = QLibraryInfo::path(QLibraryInfo::TranslationsPath);
        const QString local = QCoreApplication::applicationDirPath() + "/translations";
        if (qtTr.load("qtbase_" + lang, local) || qtTr.load("qtbase_" + lang, qtDir)) app.installTranslator(&qtTr);
        if (appTr.load(":/i18n/yeria_" + lang + ".qm")) app.installTranslator(&appTr);
    }
    QLocale::setDefault(QLocale(lang == "he" ? QLocale::Hebrew : lang == "ru" ? QLocale::Russian : QLocale::English,
                                lang == "he" ? QLocale::Israel : lang == "ru" ? QLocale::Russia : QLocale::UnitedStates));
    app.setLayoutDirection(lang == "he" ? Qt::RightToLeft : Qt::LeftToRight);
    if (shellOnly) {  // (after the language: "Edit with Yeria" is written in it)
        if (args.contains("--register")) shell::registerApp();
        if (args.contains("--install-word-addin")) {
            QString err;
            return yeria::wordaddin::install(&err) ? 0 : 2;
        }
        if (args.contains("--unregister")) {
            shell::unregisterApp();
            QString err;
            yeria::wordaddin::uninstall(&err);  // the add-in DLL is about to be deleted
        }
        return 0;
    }

    // ---- look: native Windows 11 style when available (supports dark mode)
    if (QStyleFactory::keys().contains("windows11", Qt::CaseInsensitive)) app.setStyle(QStyleFactory::create("windows11"));
    else app.setStyle(QStyleFactory::create("Fusion"));
    applyTheme(settings.theme());
    applyUiScale(settings.uiScale());

    initPdfium();
    MainWindow* w = new MainWindow;
    w->show();
    if (!files.isEmpty()) w->openFiles(files);
    if (!findText.isEmpty() || zoomPercent > 0)
        QMetaObject::invokeMethod(w, [w, findText, zoomPercent] {
            DocumentTab* t = w->currentTab();
            if (!t) return;
            if (zoomPercent > 0) t->view()->setZoom(std::clamp(zoomPercent / 100.0, 0.1, 8.0));
            if (!findText.isEmpty()) t->searchFor(findText);
        }, Qt::QueuedConnection);

    // a test without a screen: the script drives this window, no other Yeria is disturbed
    if (qEnvironmentVariableIsSet("YERIA_UISCRIPT")) {
        runUiScript(w, qEnvironmentVariable("YERIA_UISCRIPT"), qEnvironmentVariable("YERIA_UILOG"));
        const int rc = app.exec();
        delete w;
        RenderWorker::shutdown();
        shutdownPdfium();
        return rc;
    }
    // ---- single instance server
    QLocalServer server;
    QLocalServer::removeServer(instanceName());
    server.setSocketOptions(QLocalServer::UserAccessOption);
    if (server.listen(instanceName())) {
        QObject::connect(&server, &QLocalServer::newConnection, [&] {
            QLocalSocket* c = server.nextPendingConnection();
            QObject::connect(c, &QLocalSocket::readyRead, c, [c, w] {
                QStringList list;
                for (const QString& f : QString::fromUtf8(c->readAll()).split('\n', Qt::SkipEmptyParts)) list << f;
                if (!list.isEmpty()) w->openFiles(list);
                w->setWindowState((w->windowState() & ~Qt::WindowMinimized) | Qt::WindowActive);
                w->raise();
                w->activateWindow();
            });
            QObject::connect(c, &QLocalSocket::disconnected, c, &QObject::deleteLater);
        });
    }

    int rc = app.exec();
    delete w;
    RenderWorker::shutdown();
    shutdownPdfium();
    return rc;
}
