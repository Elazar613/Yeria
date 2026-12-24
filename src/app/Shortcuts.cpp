#include "app/Shortcuts.h"

#include "app/Settings.h"

#include <QKeyEvent>
#include <QSet>

namespace yeria {

Shortcuts& Shortcuts::instance() {
    static Shortcuts s;
    return s;
}

static QString plain(QString t) {
    t.remove('&');
    return t;
}

// the tooltip without keys: the text itself, or the longer words the command was given
static QString baseTip(const QAction* a) {
    const QString automatic = a->property("autoTip").toString();
    return plain(automatic.isEmpty() || a->toolTip() != automatic ? a->toolTip() : a->text());
}

void Shortcuts::add(const QString& group, QAction* a) {
    if (!a || a->objectName().isEmpty()) return;
    for (const Entry& e : m_entries)
        if (e.id == a->objectName()) return;
    QString name = plain(a->text());
    while (name.endsWith('.')) name.chop(1);
    m_entries << Entry{a->objectName(), plain(group), name, a->shortcut(), baseTip(a), a};
}

void Shortcuts::addTwin(const QString& id, QAction* a) { m_twins.insert(id, a); }

QString Shortcuts::shown(const QKeySequence& k) {
    // (kept left to right on its own: "Ctrl+," would become ",Ctrl+" in a Hebrew line)
    return k.isEmpty() ? QString() : QChar(0x2066) + k.toString(QKeySequence::NativeText) + QChar(0x2069);
}

QString Shortcuts::shownFor(const QString& id) const {
    for (const Entry& e : m_entries)
        if (e.id == id && e.action) return shown(e.action->shortcut());
    return {};
}

void Shortcuts::put(const Entry& e, const QKeySequence& k) {
    if (!e.action) return;
    e.action->setShortcut(k);
    auto withKeys = [&k](const QString& tip) { return k.isEmpty() ? tip : QStringLiteral("%1 (%2)").arg(tip, shown(k)); };
    e.action->setToolTip(withKeys(e.tip));
    const auto twins = m_twins.values(e.id);
    for (const QPointer<QAction>& t : twins)
        if (t) t->setToolTip(withKeys(plain(t->text())));
}

void Shortcuts::load() {
    auto& s = Settings::instance().raw();
    QHash<QString, QKeySequence> own;
    QSet<QString> taken;
    for (const Entry& e : std::as_const(m_entries)) {
        const QString at = QStringLiteral("shortcuts/") + e.id;
        if (!s.contains(at)) continue;
        const QKeySequence k = QKeySequence::fromString(s.value(at).toString(), QKeySequence::PortableText);
        own.insert(e.id, k);
        if (!k.isEmpty()) taken << k.toString();
    }
    for (const Entry& e : std::as_const(m_entries)) {
        if (own.contains(e.id)) put(e, own.value(e.id));
        // the person's choice wins over a usual shortcut (perhaps one that a newer Yeria brought)
        else put(e, taken.contains(e.usual.toString()) ? QKeySequence() : e.usual);
    }
    if (onChanged) onChanged();
}

QHash<QString, QKeySequence> Shortcuts::keys() const {
    QHash<QString, QKeySequence> k;
    for (const Entry& e : m_entries)
        if (e.action) k.insert(e.id, e.action->shortcut());
    return k;
}

void Shortcuts::setKeys(const QHash<QString, QKeySequence>& keys) {
    auto& s = Settings::instance().raw();
    for (const Entry& e : std::as_const(m_entries)) {
        const QString at = QStringLiteral("shortcuts/") + e.id;
        const QKeySequence k = keys.value(e.id, e.usual);
        if (k == e.usual) s.remove(at);
        else s.setValue(at, k.toString(QKeySequence::PortableText));
    }
    load();
}

int Shortcuts::latinKey(const QKeyEvent* e) {
    const int key = e->key();
    if (key >= Qt::Key_Escape) return key == Qt::Key_unknown ? 0 : key;  // keys that are the same in every language
    const quint32 vk = e->nativeVirtualKey();
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) return int(vk);
    switch (vk) {
    case 0xDB: return Qt::Key_BracketLeft;
    case 0xDD: return Qt::Key_BracketRight;
    case 0xBC: return Qt::Key_Comma;
    case 0xBE: return Qt::Key_Period;
    case 0xBB: return Qt::Key_Plus;
    case 0xBD: return Qt::Key_Minus;
    default: break;
    }
    return 0;
}

}  // namespace yeria
