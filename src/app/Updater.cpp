#include "app/Updater.h"

#include "app/Settings.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QVersionNumber>

namespace yeria {

static const char* kLatest = "https://api.github.com/repos/Elazar613/Yeria/releases/latest";
static const char* kReleases = "/Elazar613/Yeria/releases/";  // the only place a download may come from

static bool newerThanThis(const QString& version) {
    const QVersionNumber v = QVersionNumber::fromString(version);
    return !v.isNull() && v > QVersionNumber::fromString(QStringLiteral(YERIA_VERSION));
}

// Whatever the answer says, only Yeria's own release pages are ever opened.
static bool trusted(const QUrl& u) {
    const QString path = u.path(QUrl::FullyDecoded);
    return u.isValid() && u.scheme() == QLatin1String("https") && u.host() == QLatin1String("github.com") && u.port() == -1 && u.userInfo().isEmpty() &&
           path.startsWith(QLatin1String(kReleases)) && !path.contains(QLatin1String("..")) && !path.contains('\\');
}

Updater::Updater(QObject* parent) : QObject(parent) {}

bool Updater::automatic() { return Settings::instance().raw().value("update/automatic", true).toBool(); }
void Updater::setAutomatic(bool on) { Settings::instance().raw().setValue("update/automatic", on); }

Updater::Release Updater::known() {
    auto& s = Settings::instance().raw();
    Release r{s.value("update/version").toString(), s.value("update/notes").toString(), QUrl(s.value("update/link").toString())};
    if (!newerThanThis(r.version) || !trusted(r.link) || s.value("update/skipped").toString() == r.version) return {};
    return r;
}

void Updater::skip(const QString& version) { Settings::instance().raw().setValue("update/skipped", version); }

void Updater::checkIfDue() {
    if (!automatic()) return;
    const qint64 last = Settings::instance().raw().value("update/checked", 0).toLongLong();
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    if (last <= now && now - last < 20 * 3600) return;
    check();
}

void Updater::check() {
    if (m_busy) return;
    m_busy = true;
    if (!m_net) m_net = new QNetworkAccessManager(this);
    // (tests ask a server of their own; the links are still held to GitHub, see trusted())
    QNetworkRequest req(QUrl(qEnvironmentVariable("YERIA_UPDATE_URL", QString::fromLatin1(kLatest))));
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Yeria"));
    req.setRawHeader("Accept", "application/vnd.github+json");
    req.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    req.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    req.setTransferTimeout(15000);
    QNetworkReply* reply = m_net->get(req);
    connect(reply, &QNetworkReply::downloadProgress, reply, [reply](qint64 got, qint64) {
        if (got > 2 * 1024 * 1024) reply->abort();  // (an answer is a few kilobytes)
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        m_busy = false;
        auto& s = Settings::instance().raw();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status == 404) {  // nothing was published yet (or the project is private)
            s.setValue("update/checked", QDateTime::currentSecsSinceEpoch());
            emit finished(Outcome::NonePublished);
            return;
        }
        const QJsonObject o = reply->error() == QNetworkReply::NoError ? QJsonDocument::fromJson(reply->readAll()).object() : QJsonObject();
        QString version = o.value("tag_name").toString();
        if (version.startsWith('v', Qt::CaseInsensitive)) version.remove(0, 1);
        if (QVersionNumber::fromString(version).isNull()) {  // no connection, or not an answer: asked again next time
            emit finished(Outcome::Failed);
            return;
        }
        s.setValue("update/checked", QDateTime::currentSecsSinceEpoch());
        QUrl link(o.value("html_url").toString());
        for (const QJsonValue& a : o.value("assets").toArray()) {
            const QUrl file(a.toObject().value("browser_download_url").toString());
            if (a.toObject().value("name").toString().endsWith(QLatin1String("setup.exe"), Qt::CaseInsensitive) && trusted(file)) link = file;
        }
        if (!newerThanThis(version) || !trusted(link)) {
            emit finished(Outcome::UpToDate);
            return;
        }
        s.setValue("update/version", QVersionNumber::fromString(version).toString());
        s.setValue("update/notes", o.value("body").toString().left(8000));
        s.setValue("update/link", link.toString(QUrl::FullyEncoded));
        emit finished(Outcome::Newer);
    });
}

}  // namespace yeria
