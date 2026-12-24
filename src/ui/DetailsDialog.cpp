#include "ui/DetailsDialog.h"

#include "app/Icons.h"
#include "app/Settings.h"
#include "core/PdfDocument.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QVBoxLayout>

namespace yeria {

using details::Item;

DetailsDialog::DetailsDialog(PdfDocument* doc, QWidget* parent) : QDialog(parent), m_doc(doc) {
    setWindowTitle(tr("Fill in my details"));
    m_people = details::unlock(Settings::instance().raw().value("forms/people").toByteArray());
    if (m_people.isEmpty()) m_people << details::Person{tr("Me"), {}};
    if (m_doc) {
        details::Person all;
        for (Item i : details::asked()) all.values.insert(i, QStringLiteral("1"));
        m_places = details::plan(*m_doc, all, &m_again);
    }
    auto* lay = new QVBoxLayout(this);
    auto* say = new QLabel(tr("Written once, and put into every form. The details are kept on this computer only, locked by Windows for your user."), this);
    say->setWordWrap(true);
    lay->addWidget(say);

    auto* row = new QHBoxLayout;
    auto* l = new QLabel(tr("&Whose details:"), this);
    m_who = new QComboBox(this);
    l->setBuddy(m_who);
    auto* more = new QPushButton(Icons::get("plus"), tr("&Another person..."), this);
    auto* less = new QPushButton(Icons::get("trash"), tr("&Remove"), this);
    row->addWidget(l);
    row->addWidget(m_who, 1);
    row->addWidget(more);
    row->addWidget(less);
    lay->addLayout(row);

    auto* area = new QScrollArea(this);
    area->setWidgetResizable(true);
    area->setFrameShape(QFrame::NoFrame);
    auto* page = new QWidget;
    auto* form = new QFormLayout(page);
    for (Item i : details::asked()) {
        auto* e = new QLineEdit(page);
        if (i == Item::Id || i == Item::Mobile || i == Item::Phone || i == Item::Zip || i == Item::CompanyId || i == Item::Email || i == Item::BirthDate) e->setLayoutDirection(Qt::LeftToRight);
        form->addRow(details::title(i) + ':', e);
        m_boxes.insert(i, e);
        connect(e, &QLineEdit::textEdited, this, [this] {
            take();
            tellPlan();
        });
    }
    area->setWidget(page);
    lay->addWidget(area, 1);

    m_tells = new QLabel(this);
    m_tells->setWordWrap(true);
    QFont f = m_tells->font();
    f.setBold(true);
    m_tells->setFont(f);
    lay->addWidget(m_tells);

    auto* bb = new QDialogButtonBox(this);
    auto* go = bb->addButton(tr("&Fill in the form"), QDialogButtonBox::AcceptRole);
    auto* only = bb->addButton(tr("Only &keep"), QDialogButtonBox::ApplyRole);
    auto* no = bb->addButton(QDialogButtonBox::Cancel);
    no->setText(tr("Cancel"));
    go->setDefault(true);
    lay->addWidget(bb);
    connect(go, &QPushButton::clicked, this, [this] {
        take();
        keep();
        accept();
    });
    connect(only, &QPushButton::clicked, this, [this] {
        take();
        keep();
        reject();
    });
    connect(no, &QPushButton::clicked, this, &QDialog::reject);
    connect(more, &QPushButton::clicked, this, [this] {
        bool ok = false;
        const QString n = QInputDialog::getText(this, tr("Another person"), tr("What to call this person in the list?"), QLineEdit::Normal, {}, &ok).trimmed();
        if (!ok || n.isEmpty()) return;
        take();
        m_people << details::Person{n, {}};
        m_who->addItem(n);
        m_who->setCurrentIndex(m_who->count() - 1);
        m_boxes[Item::FirstName]->setFocus();
    });
    connect(less, &QPushButton::clicked, this, [this] {
        if (QMessageBox::question(this, tr("Remove"), tr("Remove the details of %1 from this computer?").arg(m_who->currentText()), QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
        const int i = m_who->currentIndex();
        m_people.removeAt(i);
        if (m_people.isEmpty()) m_people << details::Person{tr("Me"), {}};
        m_filling = true;
        m_who->clear();
        for (const auto& p : std::as_const(m_people)) m_who->addItem(p.name);
        m_filling = false;
        showPerson(0);
        keep();
    });
    for (const auto& p : std::as_const(m_people)) m_who->addItem(p.name);
    connect(m_who, &QComboBox::currentIndexChanged, this, [this](int i) {
        if (m_filling || i < 0) return;
        take();
        showPerson(i);
    });
    const int last = std::clamp(Settings::instance().raw().value("forms/lastPerson", 0).toInt(), 0, int(m_people.size()) - 1);
    m_filling = true;
    m_who->setCurrentIndex(last);
    m_filling = false;
    showPerson(last);
    resize(520, 640);
}

void DetailsDialog::showPerson(int i) {
    m_now = std::clamp(i, 0, int(m_people.size()) - 1);
    for (auto it = m_boxes.begin(); it != m_boxes.end(); ++it) it.value()->setText(m_people[m_now].values.value(it.key()));
    tellPlan();
}

void DetailsDialog::take() {
    for (auto it = m_boxes.begin(); it != m_boxes.end(); ++it) m_people[m_now].values[it.key()] = it.value()->text().trimmed();
}

void DetailsDialog::keep() {
    auto& raw = Settings::instance().raw();
    raw.setValue("forms/people", details::lock(m_people));
    raw.setValue("forms/lastPerson", m_now);
}

void DetailsDialog::tellPlan() {
    if (!m_doc) return m_tells->hide();
    QStringList what;
    int n = 0;
    for (const auto& f : std::as_const(m_places))
        if (!m_people[m_now].value(f.item).isEmpty()) what << details::title(f.item), ++n;
    what.removeDuplicates();
    m_tells->setText(n == 0 ? tr("Nothing in this form asks for the details that are written here.") : tr("%n field(s) will be filled in: %1", nullptr, n).arg(what.join(QStringLiteral(", "))));
}

}  // namespace yeria
