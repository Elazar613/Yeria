// Yeria - application settings.
#pragma once

#include <QColor>
#include <QSettings>
#include <QString>
#include <QStringList>

namespace yeria {

class Settings {
public:
    static Settings& instance();

    QString language() const;  // "he", "en", "ru"
    void setLanguage(const QString& l);
    QString theme() const;  // "system", "light", "dark"
    int uiScale() const;    // interface size in percent (100 = normal)
    void setUiScale(int percent);
    void setTheme(const QString& t);
    QString author() const;
    void setAuthor(const QString& a);
    QStringList recentFiles() const;
    void addRecentFile(const QString& path);
    void removeRecentFile(const QString& path);
    void clearRecentFiles();
    QString lastDirectory() const;
    void setLastDirectory(const QString& dir);
    QColor annotationColor() const;
    void setAnnotationColor(const QColor& c);
    double strokeWidth() const;
    void setStrokeWidth(double w);
    bool highlightForms() const;
    void setHighlightForms(bool on);
    bool confirmLinks() const;
    void setConfirmLinks(bool on);
    bool restoreSession() const;
    void setRestoreSession(bool on);
    QStringList sessionFiles() const;
    void setSessionFiles(const QStringList& files);
    int cacheMegabytes() const;
    void setCacheMegabytes(int mb);
    QString defaultZoom() const;  // "fit-width", "fit-page", "100"
    void setDefaultZoom(const QString& z);
    QString ollamaUrl() const;
    void setOllamaUrl(const QString& u);
    QString ollamaModel() const;
    void setOllamaModel(const QString& m);

    QByteArray windowGeometry() const;
    void setWindowGeometry(const QByteArray& g);
    QByteArray windowState() const;
    void setWindowState(const QByteArray& s);

    QSettings& raw() { return m_s; }

private:
    Settings();
    QSettings m_s;
};

}  // namespace yeria
