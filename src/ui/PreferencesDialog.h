// Yeria - preferences.
#pragma once

#include <QDialog>

class QCheckBox;
class QComboBox;
class QLineEdit;
class QSpinBox;

namespace yeria {

class PreferencesDialog : public QDialog {
    Q_OBJECT
public:
    explicit PreferencesDialog(QWidget* parent = nullptr);
    void accept() override;
    bool languageChanged() const { return m_languageChanged; }

    static void registerFileAssociation();

private:
    QComboBox *m_lang, *m_theme, *m_zoom;
    QLineEdit *m_author, *m_ollamaUrl, *m_ollamaModel;
    QCheckBox *m_forms, *m_links, *m_session;
    QSpinBox* m_cache;
    bool m_languageChanged = false;
};

void applyTheme(const QString& theme);

}  // namespace yeria
