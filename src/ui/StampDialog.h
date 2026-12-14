// Yeria - office stamps ("Received", "Approved", "True copy") with the date and a name, placed
// on the page with a click like a rubber stamp.
#pragma once

#include <QDialog>
#include <QImage>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;

namespace yeria {

class StampDialog : public QDialog {
    Q_OBJECT
public:
    explicit StampDialog(QWidget* parent = nullptr);
    QImage image() const;     // the chosen stamp, ready to place (transparent around it)
    QString text() const;     // what it says, for screen readers
    // draws a stamp: a frame, the words in large letters, and under them the date and a name
    static QImage render(const QString& words, const QString& date, const QString& name, const QColor& color);

private:
    void updatePreview();
    QString words() const;
    QListWidget* m_list;
    QLineEdit* m_custom;
    QCheckBox *m_date, *m_name;
    QLineEdit* m_nameEdit;
    QComboBox* m_color;
    QLabel* m_preview;
};

}  // namespace yeria
