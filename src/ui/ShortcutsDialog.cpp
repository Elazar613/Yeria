#include "ui/ShortcutsDialog.h"

#include "app/Shortcuts.h"

#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <functional>

namespace yeria {

// A box that takes the keys pressed in it instead of typing them.
class KeyBox : public QLineEdit {
public:
    explicit KeyBox(QWidget* parent) : QLineEdit(parent) {
        setReadOnly(true);
        setContextMenuPolicy(Qt::NoContextMenu);
    }
    std::function<void(const QKeySequence&)> pressed;  // empty: Delete or Backspace was pressed
    std::function<void()> refused;                     // a letter without Ctrl ...

protected:
    bool event(QEvent* e) override {
        // Ctrl+S here means "these are the keys", not "save"
        if (e->type() == QEvent::ShortcutOverride) {
            e->accept();
            return true;
        }
        if (e->type() == QEvent::KeyPress) {
            auto* k = static_cast<QKeyEvent*>(e);
            const Qt::KeyboardModifiers mods = k->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::ShiftModifier);
            const int key = Shortcuts::latinKey(k);
            const bool plain = !(mods & (Qt::ControlModifier | Qt::AltModifier));
            if (plain && (key == Qt::Key_Tab || key == Qt::Key_Backtab || key == Qt::Key_Escape)) return QLineEdit::event(e);  // out of the box
            if (key == Qt::Key_Control || key == Qt::Key_Shift || key == Qt::Key_Alt || key == Qt::Key_AltGr || key == Qt::Key_Meta) return true;
            if (plain && (key == Qt::Key_Delete || key == Qt::Key_Backspace)) {
                if (pressed) pressed({});
                return true;
            }
            const bool fkey = key >= Qt::Key_F1 && key <= Qt::Key_F24;
            // (Alt with a letter opens a menu)
            if (!key || (!fkey && !(mods & Qt::ControlModifier))) {
                if (refused) refused();
                return true;
            }
            if (pressed) pressed(QKeySequence(QKeyCombination(mods, Qt::Key(key))));
            return true;
        }
        return QLineEdit::event(e);
    }
};

ShortcutsDialog::ShortcutsDialog(QWidget* parent) : QDialog(parent), m_keys(Shortcuts::instance().keys()) {
    setWindowTitle(tr("Keyboard shortcuts"));
    auto* lay = new QVBoxLayout(this);
    auto* how = new QLabel(tr("Choose a command in the list, click the box below it and press the keys you want."), this);
    how->setWordWrap(true);
    lay->addWidget(how);
    m_search = new QLineEdit(this);
    m_search->setPlaceholderText(tr("Search for a command..."));
    m_search->setAccessibleName(tr("Search for a command"));
    m_search->setClearButtonEnabled(true);
    lay->addWidget(m_search);

    m_list = new QTreeWidget(this);
    m_list->setAccessibleName(tr("Commands and their keys"));
    m_list->setHeaderLabels({tr("Command"), tr("Keys")});
    m_list->setRootIsDecorated(false);
    m_list->setAlternatingRowColors(true);
    m_list->setUniformRowHeights(true);
    QTreeWidgetItem* group = nullptr;
    for (const Shortcuts::Entry& e : Shortcuts::instance().entries()) {
        if (!group || group->text(0) != e.group) {
            group = nullptr;
            for (int i = 0; i < m_list->topLevelItemCount(); ++i)
                if (m_list->topLevelItem(i)->text(0) == e.group) group = m_list->topLevelItem(i);
            if (!group) {
                group = new QTreeWidgetItem(m_list, {e.group});
                QFont f = group->font(0);
                f.setBold(true);
                group->setFont(0, f);
                group->setFlags(Qt::ItemIsEnabled);
            }
        }
        auto* it = new QTreeWidgetItem(group, {e.name, Shortcuts::shown(m_keys.value(e.id))});
        it->setData(0, Qt::UserRole, e.id);
        if (e.action) it->setIcon(0, e.action->icon());
    }
    m_list->expandAll();
    m_list->header()->setStretchLastSection(false);
    m_list->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_list->header()->setSectionResizeMode(1, QHeaderView::Interactive);
    m_list->setColumnWidth(1, 170);
    lay->addWidget(m_list, 1);

    m_for = new QLabel(this);
    lay->addWidget(m_for);
    auto* row = new QHBoxLayout;
    m_box = new KeyBox(this);
    m_box->setPlaceholderText(tr("Click here and press the keys"));
    m_box->setAccessibleName(tr("New keys: press them here"));
    m_box->setMinimumHeight(34);
    m_for->setBuddy(m_box);
    row->addWidget(m_box, 1);
    m_none = new QPushButton(tr("No keys"), this);
    m_usual = new QPushButton(tr("The usual keys"), this);
    row->addWidget(m_none);
    row->addWidget(m_usual);
    lay->addLayout(row);
    m_message = new QLabel(this);
    m_message->setWordWrap(true);
    m_message->setMinimumHeight(m_message->fontMetrics().lineSpacing() * 2);
    m_message->setAlignment(Qt::AlignTop | Qt::AlignLeading);
    lay->addWidget(m_message);

    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    bb->button(QDialogButtonBox::Ok)->setText(tr("OK"));
    bb->button(QDialogButtonBox::Cancel)->setText(tr("Cancel"));
    QPushButton* all = bb->addButton(tr("All the usual keys again"), QDialogButtonBox::ResetRole);
    for (QPushButton* b : {m_none, m_usual, all}) b->setAutoDefault(false);
    lay->addWidget(bb);

    connect(m_search, &QLineEdit::textChanged, this, &ShortcutsDialog::filter);
    connect(m_list, &QTreeWidget::currentItemChanged, this, [this] { showCurrent(); });
    // Enter or a double click on a command: straight to its keys
    connect(m_list, &QTreeWidget::itemActivated, this, [this] { m_box->setFocus(Qt::OtherFocusReason); });
    m_box->pressed = [this](const QKeySequence& k) { keysPressed(k); };
    m_box->refused = [this] { say(tr("Press Ctrl together with a letter or a digit, or one of the keys F1 to F12."), true); };
    connect(m_none, &QPushButton::clicked, this, [this] { keysPressed({}); });
    connect(m_usual, &QPushButton::clicked, this, [this] {
        if (QTreeWidgetItem* it = currentCommand())
            for (const Shortcuts::Entry& e : Shortcuts::instance().entries())
                if (e.id == it->data(0, Qt::UserRole).toString()) return keysPressed(e.usual);
    });
    connect(all, &QPushButton::clicked, this, &ShortcutsDialog::restoreAll);
    connect(bb, &QDialogButtonBox::accepted, this, &ShortcutsDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
    if (m_list->topLevelItemCount() && m_list->topLevelItem(0)->childCount()) m_list->setCurrentItem(m_list->topLevelItem(0)->child(0));
    showCurrent();
    resize(620, 640);
    m_search->setFocus();
}

QTreeWidgetItem* ShortcutsDialog::currentCommand() const {
    QTreeWidgetItem* it = m_list->currentItem();
    return it && it->parent() && !it->isHidden() ? it : nullptr;
}

void ShortcutsDialog::showCurrent() {
    QTreeWidgetItem* it = currentCommand();
    for (QWidget* w : std::initializer_list<QWidget*>{m_box, m_none, m_usual}) w->setEnabled(it != nullptr);
    m_for->setText(it ? tr("The keys for \"%1\":").arg(it->text(0)) : tr("Choose a command in the list"));
    m_box->setText(it ? it->text(1) : QString());
    say({});
}

void ShortcutsDialog::filter(const QString& words) {
    const QStringList parts = words.split(' ', Qt::SkipEmptyParts);
    QTreeWidgetItem* first = nullptr;
    for (int g = 0; g < m_list->topLevelItemCount(); ++g) {
        QTreeWidgetItem* group = m_list->topLevelItem(g);
        bool any = false;
        for (int i = 0; i < group->childCount(); ++i) {
            QTreeWidgetItem* it = group->child(i);
            bool fits = true;  // by the name of the command, or by its keys ("ctrl+s")
            for (const QString& p : parts) fits = fits && (it->text(0).contains(p, Qt::CaseInsensitive) || it->text(1).contains(p, Qt::CaseInsensitive));
            it->setHidden(!fits);
            any = any || fits;
            if (fits && !first) first = it;
        }
        group->setHidden(!any);
    }
    if (!currentCommand() && first) m_list->setCurrentItem(first);
    showCurrent();
    if (!first) say(tr("There is no such command."));
}

void ShortcutsDialog::setKeys(QTreeWidgetItem* it, const QKeySequence& k) {
    m_keys[it->data(0, Qt::UserRole).toString()] = k;
    it->setText(1, Shortcuts::shown(k));
}

void ShortcutsDialog::keysPressed(const QKeySequence& k) {
    QTreeWidgetItem* it = currentCommand();
    if (!it) return;
    static const QList<QKeySequence> taken{QKeySequence(Qt::CTRL | Qt::Key_C), QKeySequence(Qt::CTRL | Qt::Key_V), QKeySequence(Qt::CTRL | Qt::Key_X),
                                           QKeySequence(Qt::ALT | Qt::Key_F4), QKeySequence(Qt::CTRL | Qt::Key_F4)};
    if (taken.contains(k)) {
        say(tr("%1 does something else everywhere in Windows (copy, paste, close). Please choose other keys.").arg(Shortcuts::shown(k)), true);
        return;
    }
    // the keys of another command: they can do only one thing
    QTreeWidgetItem* other = nullptr;
    if (!k.isEmpty())
        for (int g = 0; g < m_list->topLevelItemCount() && !other; ++g)
            for (int i = 0; i < m_list->topLevelItem(g)->childCount(); ++i) {
                QTreeWidgetItem* o = m_list->topLevelItem(g)->child(i);
                if (o != it && m_keys.value(o->data(0, Qt::UserRole).toString()) == k) other = o;
            }
    if (other) {
        QMessageBox box(QMessageBox::Question, windowTitle(), tr("%1 already does \"%2\".").arg(Shortcuts::shown(k), other->text(0)), QMessageBox::NoButton, this);
        box.setInformativeText(tr("Use these keys for \"%1\" instead?").arg(it->text(0)));
        QPushButton* yes = box.addButton(tr("Yes, change it"), QMessageBox::AcceptRole);
        box.addButton(tr("No, leave it"), QMessageBox::RejectRole);
        box.exec();
        if (box.clickedButton() != yes) return;
        setKeys(other, {});
    }
    setKeys(it, k);
    m_box->setText(it->text(1));
    if (other) say(tr("%1 now does \"%2\"; \"%3\" has no keys.").arg(it->text(1), it->text(0), other->text(0)));
    else if (k.isEmpty()) say(tr("\"%1\" has no keys now.").arg(it->text(0)));
    else say(tr("%1 now does \"%2\".").arg(it->text(1), it->text(0)));
}

void ShortcutsDialog::restoreAll() {
    for (const Shortcuts::Entry& e : Shortcuts::instance().entries())
        for (int g = 0; g < m_list->topLevelItemCount(); ++g)
            for (int i = 0; i < m_list->topLevelItem(g)->childCount(); ++i)
                if (QTreeWidgetItem* it = m_list->topLevelItem(g)->child(i); it->data(0, Qt::UserRole).toString() == e.id) setKeys(it, e.usual);
    showCurrent();
    say(tr("All the commands have their usual keys again."));
}

void ShortcutsDialog::say(const QString& message, bool problem) {
    QFont f = font();
    f.setBold(problem);
    m_message->setFont(f);
    m_message->setText(message);
}

void ShortcutsDialog::accept() {
    Shortcuts::instance().setKeys(m_keys);
    QDialog::accept();
}

}  // namespace yeria
