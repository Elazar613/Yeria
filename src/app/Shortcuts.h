// Yeria - the keyboard shortcuts of the menu commands: the usual ones, and the person's own.
// A command is known by the objectName of its action ("file.open"); only what differs from the
// usual keys is kept in the settings ("shortcuts/<id>", empty: no keys).
#pragma once

#include <QAction>
#include <QHash>
#include <QKeySequence>
#include <QList>
#include <QPointer>
#include <QString>

#include <functional>

class QKeyEvent;

namespace yeria {

class Shortcuts {
public:
    struct Entry {
        QString id, group, name;
        QKeySequence usual;  // the keys Yeria comes with
        QString tip;         // the tooltip without the keys
        QPointer<QAction> action;
    };
    static Shortcuts& instance();

    // A menu command (its objectName is set). The first menu it is found in names its group.
    void add(const QString& group, QAction* a);
    // A toolbar button that does the same as a menu command: it shows the keys but does not own them
    // (two actions with the same keys make Qt fire neither).
    void addTwin(const QString& id, QAction* a);
    // Puts the person's own keys on the commands (after all of them were added).
    void load();

    const QList<Entry>& entries() const { return m_entries; }
    QHash<QString, QKeySequence> keys() const;          // in use now
    void setKeys(const QHash<QString, QKeySequence>&);  // applies and keeps them
    QString shownFor(const QString& id) const;          // "Ctrl+Shift+Space", empty when there are none
    std::function<void()> onChanged;                    // for hints elsewhere in the window

    // How keys are written on the screen (kept in order inside Hebrew text)
    static QString shown(const QKeySequence& k);
    // The key by its place on the keyboard, whatever the language: Ctrl+"ז" is Ctrl+Z. 0: not known.
    static int latinKey(const QKeyEvent* e);

private:
    void put(const Entry& e, const QKeySequence& k);
    QList<Entry> m_entries;
    QMultiHash<QString, QPointer<QAction>> m_twins;
};

}  // namespace yeria
