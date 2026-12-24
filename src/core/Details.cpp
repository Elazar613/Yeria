#include "core/Details.h"

#include "core/Accessibility.h"
#include "core/PdfDocument.h"

#include <fpdf_formfill.h>

#include <QCoreApplication>
#include <QDate>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincrypt.h>
#endif

namespace yeria::details {

namespace {

struct Known {
    Item item;
    const char* key;
    const char* words;  // a pattern for the whole label, in small letters and without signs
};

// (the more exact come first)
const Known kKnown[] = {
    {Item::Email, "email", ".*(דואר אלקטרוני|דואל|(?<!\\p{L})מייל|אימייל|e ?mail|электронн|эл почта).*"},
    {Item::Mobile, "mobile", "(מספר |מס )?(טלפון )?(נייד|סלולרי|סלולארי|mobile( phone| number)?|cell( phone)?|мобильный( телефон)?)"},
    {Item::Phone, "phone", "(מספר |מס )?(טלפון|טל|phone( number)?|telephone|телефон)( בבית| נייח| נייח נייד| ליצירת קשר| נוסף)?"},
    {Item::CompanyId, "companyId", "(מספר |מס )?(חפ|ח פ|עוסק מורשה|תאגיד|חברה מספר|company (number|id)|инн)"},
    {Item::Company, "company", "(שם )?(החברה|חברה|העסק|עסק|התאגיד|המעסיק|company( name)?|employer|business name|организация|компания)"},
    {Item::FatherName, "father", "(שם )?(האב|אב|fathers? name|отчество)"},
    {Item::FirstName, "first", "(שם )?פרטי( של המצהיר)?|שם פרטי|first name( and middle initial)?|given name|имя"},
    {Item::LastName, "last", "(שם )?(ה)?משפחה( של המצהיר)?|last name|surname|family name|фамилия"},
    {Item::Id, "id", "(מספר |מס )?(ת ?ז|תעודת (ה)?זהות|(ה)?זהות|מספר זהות|תז)( 9 ספרות| כולל ספרת ביקורת| עם ספרת ביקורת)?|id( number| no)?|identity (number|card)|паспорт"},
    {Item::BirthDate, "birth", "(תאריך |ת )?(לידה|date of birth|birth ?date|дата рождения)"},
    {Item::Zip, "zip", "(מספר |מס )?(מיקוד|zip( code)?|postal code|postcode|индекс)"},
    {Item::City, "city", "(שם )?(ה)?(עיר|ישוב|יישוב|עיר מגורים|עיר יישוב|city|town|город)"},
    {Item::Street, "street", "(שם )?(ה)?רחוב( ומספר| ומס בית| ומספר בית| מספר)?|street( address)?|улица"},
    {Item::Address, "address", "(ה)?כתובת( מגורים| מלאה| למשלוח דואר| פרטית| המגורים)?|מען|address|адрес"},
    {Item::Job, "job", "תפקיד|מקצוע|עיסוק|משלח יד|occupation|profession|job( title)?|title|должность|профессия"},
    {Item::FullName, "full", "שם( מלא| ומשפחה| פרטי ומשפחה| המבקש| הפונה| המועמד| החותם| המצהיר)?|השם המלא|שם פרטי ושם משפחה|(full |your )?name|name of applicant|фио|имя и фамилия"},
    {Item::Today, "today", "תאריך( היום| חתימה| מילוי( הטופס)?| הגשה| הבקשה| ההצהרה)?|date|todays date|дата"},
};

// Labels of somebody else's details
const QRegularExpression& others() {
    static const QRegularExpression re(QStringLiteral("בן ?/? ?בת|בן הזוג|בת הזוג|הילד|ילד|ילדה|תלמיד|האם|עורך הדין|עוד|עו ד|הרופא|רופא|עד |העד|ערב|הערב|מוטב|נציג|פקיד|המתייצב|spouse|child|witness|attorney|doctor|dependent|preparer|супруг|ребен|свидет"));
    return re;
}

QString simple(QString s) {
    s = s.toLower();
    static const QRegularExpression quotes(QStringLiteral("[\"'’״׳“”`]")), signs(QStringLiteral("[^\\p{L}\\p{N} ]+")), brackets(QStringLiteral("\\([^)]*\\)"));
    s.remove(quotes).replace(brackets, QStringLiteral(" ")).replace(signs, QStringLiteral(" "));
    return s.simplified();
}

QString digitsOf(const QString& s) {
    QString d;
    for (QChar c : s)
        if (c.isDigit()) d += c;
    return d;
}

}  // namespace

QVector<Item> asked() {
    return {Item::FirstName, Item::LastName, Item::FatherName, Item::Id, Item::BirthDate, Item::Mobile, Item::Phone, Item::Email, Item::Street, Item::City, Item::Zip, Item::Job, Item::Company, Item::CompanyId};
}

QString title(Item i) {
    switch (i) {
    case Item::FirstName: return QCoreApplication::translate("Details", "First name");
    case Item::LastName: return QCoreApplication::translate("Details", "Last name");
    case Item::FullName: return QCoreApplication::translate("Details", "Full name");
    case Item::FatherName: return QCoreApplication::translate("Details", "Father's name");
    case Item::Id: return QCoreApplication::translate("Details", "ID number");
    case Item::BirthDate: return QCoreApplication::translate("Details", "Date of birth");
    case Item::Mobile: return QCoreApplication::translate("Details", "Mobile phone");
    case Item::Phone: return QCoreApplication::translate("Details", "Phone");
    case Item::Email: return QCoreApplication::translate("Details", "E-mail");
    case Item::Street: return QCoreApplication::translate("Details", "Street and number");
    case Item::City: return QCoreApplication::translate("Details", "City");
    case Item::Zip: return QCoreApplication::translate("Details", "Postal code");
    case Item::Address: return QCoreApplication::translate("Details", "Address");
    case Item::Job: return QCoreApplication::translate("Details", "Occupation");
    case Item::Company: return QCoreApplication::translate("Details", "Company");
    case Item::CompanyId: return QCoreApplication::translate("Details", "Company number");
    case Item::Today: return QCoreApplication::translate("Details", "Today's date");
    }
    return {};
}

QString key(Item i) {
    for (const Known& k : kKnown)
        if (k.item == i) return QLatin1String(k.key);
    return {};
}

QString Person::value(Item i) const {
    const QString own = values.value(i).trimmed();
    if (!own.isEmpty()) return own;
    auto both = [&](Item a, Item b, const QString& between) {
        const QString x = values.value(a).trimmed(), y = values.value(b).trimmed();
        return x.isEmpty() ? y : y.isEmpty() ? x : x + between + y;
    };
    switch (i) {
    case Item::FullName: return both(Item::FirstName, Item::LastName, QStringLiteral(" "));
    case Item::Address: return both(Item::Street, Item::City, QStringLiteral(", "));
    case Item::Phone: return values.value(Item::Mobile).trimmed();
    case Item::Mobile: return values.value(Item::Phone).trimmed().startsWith(QLatin1String("05")) ? values.value(Item::Phone).trimmed() : QString();
    case Item::Today: return QDate::currentDate().toString(QStringLiteral("dd/MM/yyyy"));
    default: return {};
    }
}

bool itemOf(const QString& label, Item* item) {
    const QString s = simple(label);
    if (s.isEmpty() || s.size() > 60 || others().match(s).hasMatch()) return false;
    static const QVector<QPair<Item, QRegularExpression>> known = [] {
        QVector<QPair<Item, QRegularExpression>> v;
        for (const Known& k : kKnown) v << qMakePair(k.item, QRegularExpression(QStringLiteral("^(?:") + QString::fromUtf8(k.words) + QStringLiteral(")$")));
        return v;
    }();
    for (const auto& [i, re] : known)
        if (re.match(s).hasMatch()) {
            *item = i;
            return true;
        }
    return false;
}

QVector<Fill> plan(PdfDocument& doc, const Person& person, int* again) {
    QVector<Fill> out;
    if (again) *again = 0;
    auto fields = doc.formFields();
    // names like "Text12" say nothing: the words beside the field do
    QHash<QString, QString> beside;
    Item i;
    const bool dumb = std::count_if(fields.begin(), fields.end(), [&](const FormFieldInfo& f) { return f.type == FPDF_FORMFIELD_TEXTFIELD && !itemOf(f.label, &i) && !itemOf(f.name.section('.', -1), &i); }) > 0;
    if (dumb) {
        const auto r = access::describeFields(doc);
        PdfDocument::OpenStatus st;
        if (auto d = r.ok() ? PdfDocument::fromData(r.data, doc.password(), &st) : nullptr)
            for (const FormFieldInfo& f : d->formFields()) beside.insert(QStringLiteral("%1/%2").arg(f.page).arg(f.annotIndex), f.label);
    }
    // in the order of reading: the first one that asks for a detail is this person's
    std::stable_sort(fields.begin(), fields.end(), [](const FormFieldInfo& a, const FormFieldInfo& b) {
        if (a.page != b.page) return a.page < b.page;
        return std::abs(a.rect.center().y() - b.rect.center().y()) > 6 ? a.rect.center().y() < b.rect.center().y() : false;
    });
    QSet<int> used;
    for (const FormFieldInfo& f : std::as_const(fields)) {
        if (f.type != FPDF_FORMFIELD_TEXTFIELD) continue;
        Item item;
        QString label;
        bool found = false;
        for (const QString& t : {f.label, f.name.section('.', -1), beside.value(QStringLiteral("%1/%2").arg(f.page).arg(f.annotIndex))})
            if (!found && itemOf(t, &item)) found = true, label = t;
        if (!found) continue;
        const QString v = person.value(item);
        if (item != Item::Today) {
            if (used.contains(int(item))) {
                if (again && f.value.trimmed().isEmpty()) ++*again;
                continue;
            }
            used.insert(int(item));
        }
        if (!f.value.trimmed().isEmpty() || v.isEmpty()) continue;
        out << Fill{f.page, f.annotIndex, item, label, v};
    }
    // a field for the town beside the one for the address: the address is the street
    if (used.contains(int(Item::City)) && !person.value(Item::Street).isEmpty())
        for (Fill& f : out)
            if (f.item == Item::Address && person.values.value(Item::Address).isEmpty()) f.value = person.value(Item::Street);
    return out;
}

int fill(PdfDocument& doc, const QVector<Fill>& what, const QString& undoLabel) {
    if (what.isEmpty()) return 0;
    int n = 0;
    doc.beginUndoGroup(undoLabel);
    for (const Fill& f : what) {
        if (!doc.setFormFieldValue(f.page, f.annotIndex, f.value)) continue;
        // boxes for digits, or a short field: "050-1234567" is cut, "0501234567" is not
        const auto now = doc.formFields();
        const auto it = std::find_if(now.begin(), now.end(), [&](const FormFieldInfo& x) { return x.page == f.page && x.annotIndex == f.annotIndex; });
        if (it != now.end() && it->value != f.value) {
            const QString d = digitsOf(f.value);
            const bool numeric = f.item == Item::Id || f.item == Item::Phone || f.item == Item::Mobile || f.item == Item::Zip || f.item == Item::CompanyId || f.item == Item::BirthDate || f.item == Item::Today;
            const bool fits = numeric && d != f.value && doc.setFormFieldValue(f.page, f.annotIndex, d);
            const auto later = doc.formFields();
            const auto l = std::find_if(later.begin(), later.end(), [&](const FormFieldInfo& x) { return x.page == f.page && x.annotIndex == f.annotIndex; });
            if (!fits || l == later.end() || l->value != d) {  // half a number is worse than none
                doc.setFormFieldValue(f.page, f.annotIndex, QString());
                continue;
            }
        }
        ++n;
    }
    doc.endUndoGroup();
    return n;
}

// ------------------------------------------------------------------ keeping
QByteArray lock(const QVector<Person>& people) {
    QJsonArray a;
    for (const Person& p : people) {
        QJsonObject o{{QStringLiteral("name"), p.name}};
        for (auto it = p.values.begin(); it != p.values.end(); ++it)
            if (!it.value().trimmed().isEmpty()) o.insert(key(it.key()), it.value().trimmed());
        a << o;
    }
    const QByteArray plain = QJsonDocument(a).toJson(QJsonDocument::Compact);
#ifdef _WIN32
    DATA_BLOB in{DWORD(plain.size()), reinterpret_cast<BYTE*>(const_cast<char*>(plain.constData()))}, out{};
    if (!CryptProtectData(&in, L"Yeria", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return {};
    const QByteArray r(reinterpret_cast<const char*>(out.pbData), qsizetype(out.cbData));
    LocalFree(out.pbData);
    return r.toBase64();
#else
    return {};
#endif
}

QVector<Person> unlock(const QByteArray& locked) {
    QVector<Person> out;
#ifdef _WIN32
    QByteArray raw = QByteArray::fromBase64(locked);
    if (raw.isEmpty()) return out;
    DATA_BLOB in{DWORD(raw.size()), reinterpret_cast<BYTE*>(raw.data())}, plain{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &plain)) return out;
    const QByteArray json(reinterpret_cast<const char*>(plain.pbData), qsizetype(plain.cbData));
    SecureZeroMemory(plain.pbData, plain.cbData);
    LocalFree(plain.pbData);
    for (const auto& v : QJsonDocument::fromJson(json).array()) {
        const QJsonObject o = v.toObject();
        Person p;
        p.name = o.value(QStringLiteral("name")).toString();
        for (const Known& k : kKnown)
            if (o.contains(QLatin1String(k.key)) && qstrcmp(k.key, "name") != 0) p.values.insert(k.item, o.value(QLatin1String(k.key)).toString());
        out << p;
    }
#else
    Q_UNUSED(locked);
#endif
    return out;
}

}  // namespace yeria::details
