#include "app/Settings.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>

namespace yeria {

static QString settingsPath() {
    // a test of its own (UiScript): the person's settings are not touched
    if (qEnvironmentVariableIsSet("YERIA_SETTINGS")) return qEnvironmentVariable("YERIA_SETTINGS");
    // Portable mode: a "portable" file next to the exe keeps settings beside it.
    QString appDir = QCoreApplication::applicationDirPath();
    if (QFileInfo::exists(appDir + QStringLiteral("/portable"))) return appDir + QStringLiteral("/yeria.ini");
    QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    QDir().mkpath(dir);
    return dir + QStringLiteral("/yeria.ini");
}

Settings& Settings::instance() {
    static Settings s;
    return s;
}

Settings::Settings() : m_s(settingsPath(), QSettings::IniFormat) {}

int Settings::uiScale() const { return std::clamp(m_s.value("ui/scale", 100).toInt(), 50, 300); }
void Settings::setUiScale(int percent) { m_s.setValue("ui/scale", percent); }

QString Settings::language() const { return m_s.value("ui/language", "he").toString(); }
void Settings::setLanguage(const QString& l) { m_s.setValue("ui/language", l); }
QString Settings::theme() const { return m_s.value("ui/theme", "system").toString(); }
void Settings::setTheme(const QString& t) { m_s.setValue("ui/theme", t); }
QString Settings::author() const {
    QString a = m_s.value("user/author").toString();
    if (a.isEmpty()) a = qEnvironmentVariable("USERNAME");
    return a;
}
void Settings::setAuthor(const QString& a) { m_s.setValue("user/author", a); }

QStringList Settings::recentFiles() const { return m_s.value("files/recent").toStringList(); }
void Settings::addRecentFile(const QString& path) {
    QStringList l = recentFiles();
    l.removeAll(path);
    l.prepend(path);
    while (l.size() > 15) l.removeLast();
    m_s.setValue("files/recent", l);
}
void Settings::removeRecentFile(const QString& path) {
    QStringList l = recentFiles();
    l.removeAll(path);
    m_s.setValue("files/recent", l);
}
void Settings::clearRecentFiles() { m_s.remove("files/recent"); }
QString Settings::lastDirectory() const {
    return m_s.value("files/lastDir", QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation)).toString();
}
void Settings::setLastDirectory(const QString& dir) { m_s.setValue("files/lastDir", dir); }

QColor Settings::annotationColor() const { return m_s.value("annot/color", QColor(255, 220, 0)).value<QColor>(); }
void Settings::setAnnotationColor(const QColor& c) { m_s.setValue("annot/color", c); }
double Settings::strokeWidth() const { return m_s.value("annot/width", 2.0).toDouble(); }
void Settings::setStrokeWidth(double w) { m_s.setValue("annot/width", w); }
bool Settings::highlightForms() const { return m_s.value("view/highlightForms", true).toBool(); }
void Settings::setHighlightForms(bool on) { m_s.setValue("view/highlightForms", on); }
bool Settings::confirmLinks() const { return m_s.value("security/confirmLinks", true).toBool(); }
void Settings::setConfirmLinks(bool on) { m_s.setValue("security/confirmLinks", on); }
bool Settings::restoreSession() const { return m_s.value("files/restoreSession", false).toBool(); }
void Settings::setRestoreSession(bool on) { m_s.setValue("files/restoreSession", on); }
QStringList Settings::sessionFiles() const { return m_s.value("files/session").toStringList(); }
void Settings::setSessionFiles(const QStringList& f) { m_s.setValue("files/session", f); }
int Settings::cacheMegabytes() const { return m_s.value("view/cacheMB", 256).toInt(); }
void Settings::setCacheMegabytes(int mb) { m_s.setValue("view/cacheMB", mb); }
QString Settings::defaultZoom() const { return m_s.value("view/defaultZoom", "fit-width").toString(); }
void Settings::setDefaultZoom(const QString& z) { m_s.setValue("view/defaultZoom", z); }
QString Settings::ollamaUrl() const { return m_s.value("ai/ollamaUrl", "http://127.0.0.1:11434").toString(); }
void Settings::setOllamaUrl(const QString& u) { m_s.setValue("ai/ollamaUrl", u); }
QString Settings::ollamaModel() const { return m_s.value("ai/ollamaModel").toString(); }
void Settings::setOllamaModel(const QString& m) { m_s.setValue("ai/ollamaModel", m); }

QByteArray Settings::windowGeometry() const { return m_s.value("ui/geometry").toByteArray(); }
void Settings::setWindowGeometry(const QByteArray& g) { m_s.setValue("ui/geometry", g); }
QByteArray Settings::windowState() const { return m_s.value("ui/state").toByteArray(); }
void Settings::setWindowState(const QByteArray& s) { m_s.setValue("ui/state", s); }

}  // namespace yeria
