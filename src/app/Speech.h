// Yeria - reading text aloud with the voices of Windows (Hebrew "Asaf", English, Russian ...).
// Both kinds of Windows voices are used: the classic ones and the newer ("OneCore") ones,
// where Windows keeps the Hebrew voice.
#pragma once

#include <QString>
#include <QStringList>

namespace yeria {

class Speech {
public:
    static Speech& instance();
    ~Speech();
    bool available();  // a voice exists
    // speaks `text` (stops what was being said); the voice is chosen by the language of the text
    bool speak(const QString& text);
    void stop();
    bool isSpeaking();
    void setRate(int rate);  // -10 (slow) .. 10 (fast), 0 normal
    void setVolume(int volume);  // 0 (silent) .. 100
    void pause();
    void resume();
    bool isPaused() const { return m_paused; }
    // the voice for a language ("he", "en", "ru"); empty when Windows has none
    QString voiceName(const QString& lang);

private:
    Speech() = default;
    bool init();
    bool m_paused = false;
    struct Impl;
    Impl* d = nullptr;
};

// "he" when most letters are Hebrew, "ru" for Cyrillic, else "en"
QString textLanguage(const QString& text);

}  // namespace yeria
