// Yeria - "Fill in my details": the people whose details are kept, one of them to be put into the form.
#pragma once

#include "core/Details.h"

#include <QDialog>

class QComboBox;
class QLabel;
class QLineEdit;

namespace yeria {

class DetailsDialog : public QDialog {
    Q_OBJECT
public:
    explicit DetailsDialog(PdfDocument* doc, QWidget* parent = nullptr);
    details::Person person() const { return m_people.value(m_now); }

private:
    void showPerson(int i);
    void take();  // what is written in the boxes
    void keep();
    void tellPlan();

    PdfDocument* m_doc;
    QVector<details::Fill> m_places;  // everything in the form that could be filled in
    int m_again = 0;
    QVector<details::Person> m_people;
    int m_now = 0;
    QComboBox* m_who;
    QLabel* m_tells;
    QMap<details::Item, QLineEdit*> m_boxes;
    bool m_filling = false;
};

}  // namespace yeria
