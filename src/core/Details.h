// Yeria - the details that every form asks for (name, ID number, address, phone), kept for each person once and put in
// the fields of a form that ask for them. Which field asks for what is read from its name or from the words beside it.
#pragma once

#include <QMap>
#include <QString>
#include <QStringList>
#include <QVector>

namespace yeria {

class PdfDocument;

namespace details {

enum class Item { FirstName, LastName, FullName, FatherName, Id, BirthDate, Mobile, Phone, Email, Street, City, Zip, Address, Job, Company, CompanyId, Today };

// The items that a person fills in once, in the order of a form (without Today and FullName, which follow from the others)
QVector<Item> asked();
QString title(Item i);  // in the language of the program
QString key(Item i);    // for keeping

struct Person {
    QString name;  // in the list
    QMap<Item, QString> values;
    QString value(Item i) const;  // also what follows from the others
};

struct Fill {
    int page = -1, annotIndex = -1;
    Item item = Item::FullName;
    QString label, value;
};

// What the words of a field ask for; false: nothing that is known, or somebody else's (a spouse, a child, a clerk)
bool itemOf(const QString& label, Item* item);
// The empty fields that this person's details belong in. A detail that is asked for again further on is taken to be somebody
// else's, and is left (`again` counts them).
QVector<Fill> plan(PdfDocument& doc, const Person& person, int* again = nullptr);
int fill(PdfDocument& doc, const QVector<Fill>& what, const QString& undoLabel);

// The list of people as text, for this user of this computer only (encrypted by Windows)
QByteArray lock(const QVector<Person>& people);
QVector<Person> unlock(const QByteArray& locked);

}  // namespace details
}  // namespace yeria
