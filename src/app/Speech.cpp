#include "app/Speech.h"

#include <QHash>

#ifdef _WIN32
#include <windows.h>
#include <sapi.h>
#endif

namespace yeria {

QString textLanguage(const QString& text) {
    int he = 0, ru = 0, latin = 0;
    for (QChar c : text) {
        const ushort u = c.unicode();
        if (u >= 0x0590 && u <= 0x05FF) ++he;
        else if (u >= 0x0400 && u <= 0x04FF) ++ru;
        else if ((u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z')) ++latin;
    }
    if (he >= ru && he >= latin && he > 0) return QStringLiteral("he");
    if (ru >= latin && ru > 0) return QStringLiteral("ru");
    return QStringLiteral("en");
}

#ifdef _WIN32
struct Speech::Impl {
    ISpVoice* voice = nullptr;
    QHash<QString, ISpObjectToken*> tokens;  // language -> voice
    QHash<QString, QString> names;
    QString current;
    ~Impl() {
        for (ISpObjectToken* t : tokens) t->Release();
        if (voice) voice->Release();
    }
};

namespace {
// language code of a voice token's "Language" attribute (hex LCIDs, e.g. "40D;409")
QString langOf(ISpObjectToken* t) {
    ISpDataKey* attrs = nullptr;
    QString lang;
    if (SUCCEEDED(t->OpenKey(L"Attributes", &attrs)) && attrs) {
        LPWSTR v = nullptr;
        if (SUCCEEDED(attrs->GetStringValue(L"Language", &v)) && v) {
            const QString codes = QString::fromWCharArray(v).toLower();
            CoTaskMemFree(v);
            const QString first = codes.section(QLatin1Char(';'), 0, 0);
            const int lcid = first.toInt(nullptr, 16) & 0x3FF;  // the primary language
            lang = lcid == 0x0D ? QStringLiteral("he") : lcid == 0x19 ? QStringLiteral("ru") : lcid == 0x09 ? QStringLiteral("en") : first;
        }
        attrs->Release();
    }
    return lang;
}

QString nameOf(ISpObjectToken* t) {
    LPWSTR v = nullptr;
    QString n;
    if (SUCCEEDED(t->GetStringValue(nullptr, &v)) && v) {
        n = QString::fromWCharArray(v);
        CoTaskMemFree(v);
    }
    return n;
}
}  // namespace
#else
struct Speech::Impl {};
#endif

Speech& Speech::instance() {
    static Speech s;
    return s;
}

Speech::~Speech() { delete d; }

bool Speech::init() {
#ifdef _WIN32
    if (d) return d->voice != nullptr;
    d = new Impl;
    if (FAILED(CoCreateInstance(CLSID_SpVoice, nullptr, CLSCTX_ALL, IID_ISpVoice, reinterpret_cast<void**>(&d->voice)))) {
        d->voice = nullptr;
        return false;
    }
    // the classic voices, then the newer ones (Windows keeps Hebrew there)
    for (const wchar_t* category : {L"HKEY_LOCAL_MACHINE\\SOFTWARE\\Microsoft\\Speech\\Voices",
                                    L"HKEY_LOCAL_MACHINE\\SOFTWARE\\Microsoft\\Speech_OneCore\\Voices"}) {
        ISpObjectTokenCategory* cat = nullptr;
        if (FAILED(CoCreateInstance(CLSID_SpObjectTokenCategory, nullptr, CLSCTX_ALL, IID_ISpObjectTokenCategory, reinterpret_cast<void**>(&cat))))
            continue;
        IEnumSpObjectTokens* list = nullptr;
        if (SUCCEEDED(cat->SetId(category, FALSE)) && SUCCEEDED(cat->EnumTokens(nullptr, nullptr, &list)) && list) {
            ISpObjectToken* t = nullptr;
            while (list->Next(1, &t, nullptr) == S_OK && t) {
                const QString lang = langOf(t);
                if (!lang.isEmpty() && !d->tokens.contains(lang)) {
                    d->tokens.insert(lang, t);
                    d->names.insert(lang, nameOf(t));
                } else {
                    t->Release();
                }
                t = nullptr;
            }
            list->Release();
        }
        cat->Release();
    }
    return true;
#else
    return false;
#endif
}

bool Speech::available() { return init() && d && !d->tokens.isEmpty(); }

QString Speech::voiceName(const QString& lang) {
    if (!init()) return {};
    return d->names.value(lang);
}

bool Speech::speak(const QString& text) {
#ifdef _WIN32
    if (!init()) return false;
    if (m_paused) resume();
    const QString lang = textLanguage(text);
    ISpObjectToken* t = d->tokens.value(lang, d->tokens.value(QStringLiteral("en")));
    if (t && d->current != lang) {
        d->voice->SetVoice(t);
        d->current = lang;
    }
    // plain text: never read as speech markup
    return SUCCEEDED(d->voice->Speak(reinterpret_cast<LPCWSTR>(text.utf16()), SPF_ASYNC | SPF_PURGEBEFORESPEAK | SPF_IS_NOT_XML, nullptr));
#else
    Q_UNUSED(text);
    return false;
#endif
}

void Speech::stop() {
    if (m_paused) resume();
#ifdef _WIN32
    if (d && d->voice) d->voice->Speak(nullptr, SPF_ASYNC | SPF_PURGEBEFORESPEAK, nullptr);
#endif
}

bool Speech::isSpeaking() {
#ifdef _WIN32
    if (!d || !d->voice) return false;
    return d->voice->WaitUntilDone(0) != S_OK;  // still has words to say
#else
    return false;
#endif
}

void Speech::setVolume(int volume) {
#ifdef _WIN32
    if (init()) d->voice->SetVolume(USHORT(std::clamp(volume, 0, 100)));
#else
    Q_UNUSED(volume);
#endif
}

void Speech::pause() {
#ifdef _WIN32
    if (!m_paused && init() && SUCCEEDED(d->voice->Pause())) m_paused = true;
#endif
}

void Speech::resume() {
#ifdef _WIN32
    if (m_paused && d && d->voice) d->voice->Resume();
#endif
    m_paused = false;
}

void Speech::setRate(int rate) {
#ifdef _WIN32
    if (init()) d->voice->SetRate(std::clamp(rate, -10, 10));
#else
    Q_UNUSED(rate);
#endif
}

}  // namespace yeria
