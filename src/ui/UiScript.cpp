#include "ui/UiScript.h"

#include "core/PdfDocument.h"
#include "ui/DocumentTab.h"
#include "ui/MainWindow.h"
#include "ui/PdfView.h"
#include "ui/Themes.h"
#include "ui/WriterWindow.h"
#include "ui/WritingPage.h"

#include <QAbstractButton>
#include <QAbstractSpinBox>
#include <QComboBox>
#include <QDialog>
#include <QLabel>
#include <QLineEdit>
#include <QAction>
#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QKeyEvent>
#include <QMenu>
#include <QMenuBar>
#include <QMouseEvent>
#include <QTextStream>
#include <QTextEdit>
#include <QPlainTextEdit>
#include <QPointer>
#include <QTimer>
#include <QWheelEvent>
#include <QContextMenuEvent>
#include <QListWidget>
#include <QMimeData>
#include <QTabWidget>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QWindow>
#include <qpa/qwindowsysteminterface.h>
#include <QScrollBar>
#include <QKeySequence>
#include "ui/ParagraphEditor.h"

#include <memory>

namespace yeria {

class UiScript : public QObject {  // (a friend of PdfView)
public:
    UiScript(MainWindow* w, QStringList lines, const QString& logPath) : m_w(w), m_lines(std::move(lines)), m_log(logPath) {
        m_log.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text);
        m_clock.start();
    }
    void next() {
        if (m_at >= m_lines.size()) {
            say(QStringLiteral("end"));
            qApp->exit(0);
            return;
        }
        const QString line = m_lines[m_at++].trimmed();
        int delay = 150;
        if (!line.isEmpty() && !line.startsWith('#')) delay = run(line);
        QTimer::singleShot(delay, this, [this] { next(); });
    }

private:
    MainWindow* m_w;
    QPointer<WriterWindow> m_writer;
    QWidget* front() const { return m_writer ? static_cast<QWidget*>(m_writer) : m_w; }
    QStringList m_lines;
    int m_at = 0;
    QFile m_log;
    QMetaObject::Connection m_status;
    QElapsedTimer m_clock;

    void say(const QString& s) {
        m_log.write((QStringLiteral("%1 ").arg(m_clock.elapsed(), 6) + s + QLatin1Char('\n')).toUtf8());
        m_log.flush();
    }
    PdfView* view() const { return m_writer ? m_writer->pages() : m_w->currentTab() ? m_w->currentTab()->view() : nullptr; }

    // where `text` is, in the view's pixels
    bool find(const QString& text, QPoint* at) {
        PdfView* v = view();
        if (!v || !v->m_doc) return false;
        const auto hits = v->m_doc->search(text, false, false);
        if (hits.isEmpty() || hits.first().rects.isEmpty()) return false;
        // scrolled to it first, as a person would
        const int page = hits.first().page;
        const QPointF pt = hits.first().rects.first().center();
        QPoint p = v->toViewport(page, pt).toPoint();
        if (!v->viewport()->rect().adjusted(20, 20, -20, -20).contains(p)) {
            v->verticalScrollBar()->setValue(v->verticalScrollBar()->value() + p.y() - v->viewport()->height() / 2);
            v->horizontalScrollBar()->setValue(v->horizontalScrollBar()->value() + p.x() - v->viewport()->width() / 2);
            QCoreApplication::processEvents();
            p = v->toViewport(page, pt).toPoint();
        }
        *at = p;
        return true;
    }
    void mouse(QEvent::Type t, QPoint at, Qt::KeyboardModifiers mods) {
        QWidget* vp = view()->viewport();
        QMouseEvent e(t, at, vp->mapToGlobal(at), Qt::LeftButton, t == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton, mods);
        QApplication::sendEvent(vp, &e);
    }
    QWidget* keyTarget() const {
        if (QWidget* p = QApplication::activePopupWidget()) return p->focusWidget() ? p->focusWidget() : p;  // (a list that is open)
        if (m_writer && !QApplication::activeModalWidget()) return m_writer->focusWidget() ? m_writer->focusWidget() : m_writer->page();
        // the text being edited (after a window closes, nothing may have the focus)
        if (!view()) {  // a window over the home page (e.g. choosing a file)
            QWidget* f = QApplication::focusWidget();
            return f ? f : QApplication::activeModalWidget();
        }
        if (view()->m_textEditor)
            if (auto* e = view()->viewport()->findChild<QTextEdit*>()) return e;
        QWidget* f = QApplication::focusWidget();
        return f ? f : view()->viewport();
    }
    void key(int k, const QString& text = {}, Qt::KeyboardModifiers mods = Qt::NoModifier) {
        QKeyEvent p(QEvent::KeyPress, k, mods, text), r(QEvent::KeyRelease, k, mods, text);
        QWidget* t = keyTarget();
        if (qEnvironmentVariableIsSet("YERIA_UIDEBUG"))
            say(QStringLiteral("  key to %1 %2 in %3").arg(QString::fromLatin1(t->metaObject()->className()), t->objectName(), t->window()->windowTitle()));
        QApplication::sendEvent(t, &p);
        QApplication::sendEvent(t, &r);
    }
    QAction* actionNamed(const QString& name) {
        for (QAction* a : front()->findChildren<QAction*>() + (m_writer ? m_w->findChildren<QAction*>() : QList<QAction*>())) {
            QString t = a->text();
            t.remove('&');
            if (t.compare(name, Qt::CaseInsensitive) == 0 || a->objectName() == name) return a;
            // or by its keys: "action Ctrl+Z"
            if (!a->shortcut().isEmpty() && a->isEnabled() && a->shortcut() == QKeySequence::fromString(name)) return a;
        }
        return nullptr;
    }

    int run(const QString& line) {
        const QString cmd = line.section(' ', 0, 0), arg = line.section(' ', 1);
        say(QStringLiteral("> ") + line);
        if (cmd == QLatin1String("open")) {
            m_w->openFiles({arg});
            if (view()) m_status = connect(view(), &PdfView::statusMessage, this, [this](const QString& s) { say(QStringLiteral("  status: ") + s); });
            return 1500;
        }
        if (cmd == QLatin1String("wait")) return arg.toInt();
        if (cmd == QLatin1String("window")) {  // "window writer": the writing window; "window main"
            m_writer = nullptr;
            if (arg == QLatin1String("writer"))
                for (auto* x : m_w->findChildren<WriterWindow*>())
                    if (x->isVisible()) m_writer = x;
            if (arg == QLatin1String("writer") && !m_writer) say(QStringLiteral("  no writing window"));
            m_w->activateWindow();
            return 300;
        }
        if (m_writer && !QApplication::activeModalWidget()) {
            auto typed = [this](const QString& t) { for (QChar c : t) key(0, QString(c)); };
            if (cmd == QLatin1String(">")) {  // these words, and Enter
                typed(arg);
                key(Qt::Key_Return);
                return 25;
            }
            if (cmd == QLatin1String(">>")) {  // these words
                typed(arg);
                return 25;
            }
            if (cmd == QLatin1String("lastcells")) {  // the last row: no Tab after it
                const QStringList v = arg.split(QStringLiteral(" ; "));
                for (int i = 0; i < v.size(); ++i) {
                    typed(v[i].trimmed());
                    if (i + 1 < v.size()) key(Qt::Key_Tab);
                }
                return 40;
            }
            if (cmd == QLatin1String("cells")) {  // into the cells of a table, with Tab between them and after the last: "cells a ; b ; c"
                for (const QString& x : arg.split(QStringLiteral(" ; "))) typed(x.trimmed()), key(Qt::Key_Tab);
                return 40;
            }
        }
        if (cmd == QLatin1String("hit")) {  // any keys: "hit Ctrl+Shift+End"
            const QKeySequence seq = QKeySequence::fromString(arg);
            if (!seq.isEmpty()) key(seq[0].key(), {}, seq[0].keyboardModifiers());
            return 60;
        }
        if (cmd == QLatin1String("set")) {  // a box of the window that is open, by its label: "set Columns: = 4"
            const QString label = arg.section(QStringLiteral(" = "), 0, 0), value = arg.section(QStringLiteral(" = "), 1);
            QWidget* top = QApplication::activeModalWidget();
            for (QLabel* l : top ? top->findChildren<QLabel*>() : QList<QLabel*>()) {
                if (QString(l->text()).remove('&') != label || !l->buddy()) continue;
                l->buddy()->setFocus();
                if (auto* s = qobject_cast<QAbstractSpinBox*>(l->buddy())) s->selectAll();
                if (auto* e = qobject_cast<QLineEdit*>(l->buddy())) e->selectAll();
                if (auto* c = qobject_cast<QComboBox*>(l->buddy())) {
                    const int i = c->findText(value);
                    if (i < 0) say(QStringLiteral("  not in the list: ") + value);
                    c->setCurrentIndex(i);
                    return 60;
                }
                for (QChar c : value) QApplication::sendEvent(l->buddy(), std::make_unique<QKeyEvent>(QEvent::KeyPress, 0, Qt::NoModifier, QString(c)).get());
                return 60;
            }
            say(QStringLiteral("  no such box: ") + label);
            return 0;
        }
        if (cmd == QLatin1String("words") && m_writer) {  // the text, as it is now
            say(QStringLiteral("  [") + m_writer->page()->toPlainText().replace('\n', QStringLiteral("|")) + ']');
            return 0;
        }
        if (cmd == QLatin1String("source") && m_writer) {  // and as it is kept
            say(QStringLiteral("  [") + m_writer->page()->text().body.replace('\n', QStringLiteral("|")) + ']');
            return 0;
        }
        if (cmd == QLatin1String("html") && m_writer) {  // what a word processor puts on the clipboard, from a file
            QFile f(arg);
            if (!f.open(QIODevice::ReadOnly)) return 0;
            struct Page : QTextEdit { using QTextEdit::insertFromMimeData; };
            QMimeData m;
            m.setHtml(QString::fromUtf8(f.readAll()));
            QTextDocument d;
            d.setHtml(m.html());
            m.setText(d.toPlainText());
            static_cast<Page*>(static_cast<QTextEdit*>(m_writer->page()))->insertFromMimeData(&m);
            return 200;
        }
        if (cmd == QLatin1String("theme")) {  // "theme classic:light", while everything is open
            applyTheme(arg);
            return 600;
        }
        if (cmd == QLatin1String("tab")) {  // the tab with these words on it
            auto* tabs = qobject_cast<QTabWidget*>(m_w->centralWidget());
            for (int i = 0; tabs && i < tabs->count(); ++i)
                if (tabs->tabText(i).startsWith(arg)) {
                    tabs->setCurrentIndex(i);
                    m_writer = qobject_cast<WriterWindow*>(tabs->widget(i));
                    return 400;
                }
            say(QStringLiteral("  no such tab: ") + arg);
            return 0;
        }
        if (cmd == QLatin1String("popup")) {  // the menu that is open
            if (QWidget* p = QApplication::activePopupWidget()) p->grab().save(arg);
            else say(QStringLiteral("  no menu is open"));
            return 0;
        }
        if (cmd == QLatin1String("choose")) {  // from the menu that is open
            if (auto* p = qobject_cast<QMenu*>(QApplication::activePopupWidget()))
                for (QAction* a : p->findChildren<QAction*>() + p->actions())
                    if (QString(a->text()).remove('&') == arg) {
                        QTimer::singleShot(0, a, [a, p] {
                            p->close();
                            a->trigger();
                        });
                        return 500;
                    }
            say(QStringLiteral("  not in the menu: ") + arg);
            return 0;
        }
        // the mouse on something of a window, by its name: "mouse move|press|release|click|double|menu NAME x y"
        if (cmd == QLatin1String("mouse")) {
            const QStringList v = arg.split(' ');
            const QString what = v.value(0), name = v.mid(1, v.size() - 3).join(' ');
            const QPoint at(v.value(v.size() - 2).toInt(), v.last().toInt());
            for (QWidget* w : QApplication::allWidgets()) {
                if (!w->isVisible() || (w->accessibleName() != name && w->objectName() != name)) continue;
                QWidget* to = w;
                if (auto* a = qobject_cast<QAbstractScrollArea*>(w)) to = a->viewport();
                auto send = [to, at](QEvent::Type t, Qt::MouseButton b, Qt::MouseButtons held) {
                    QMouseEvent e(t, at, to->mapToGlobal(at), b, held, Qt::NoModifier);
                    QApplication::sendEvent(to, &e);
                };
                if (what == QLatin1String("menu")) {
                    QTimer::singleShot(0, w, [w, to, at] {
                        QContextMenuEvent e(QContextMenuEvent::Mouse, at, to->mapToGlobal(at));
                        QApplication::sendEvent(to, &e);
                    });
                    return 400;
                }
                QTimer::singleShot(0, to, [send, what] {
                    if (what == QLatin1String("move")) send(QEvent::MouseMove, Qt::NoButton, Qt::NoButton);
                    if (what == QLatin1String("drag")) send(QEvent::MouseMove, Qt::NoButton, Qt::LeftButton);
                    if (what == QLatin1String("press") || what == QLatin1String("click")) send(QEvent::MouseButtonPress, Qt::LeftButton, Qt::LeftButton);
                    if (what == QLatin1String("release") || what == QLatin1String("click")) send(QEvent::MouseButtonRelease, Qt::LeftButton, Qt::NoButton);
                    if (what == QLatin1String("double")) send(QEvent::MouseButtonDblClick, Qt::LeftButton, Qt::LeftButton);
                });
                return 250;
            }
            say(QStringLiteral("  nothing is called: ") + name);
            return 0;
        }
        if (cmd == QLatin1String("cursor") && m_writer) {  // after these words
            m_writer->page()->moveCursor(QTextCursor::Start);
            if (!m_writer->page()->find(arg)) say(QStringLiteral("  not found: ") + arg);
            QTextCursor c = m_writer->page()->textCursor();
            c.setPosition(c.selectionEnd());
            m_writer->page()->setTextCursor(c);
            return 300;
        }
        if (cmd == QLatin1String("select") && m_writer) {  // the first place with these words; with | after them, the last
            const bool last = arg.endsWith('|');
            m_writer->page()->moveCursor(last ? QTextCursor::End : QTextCursor::Start);
            if (!m_writer->page()->find(last ? arg.chopped(1) : arg, last ? QTextDocument::FindBackward : QTextDocument::FindFlags())) say(QStringLiteral("  not found: ") + arg);
            return 200;
        }
        if (cmd == QLatin1String("log")) return 0;
        if (cmd == QLatin1String("resize")) {
            m_w->showNormal();
            m_w->resize(arg.section(' ', 0, 0).toInt(), arg.section(' ', 1, 1).toInt());
            return 800;
        }
        if (cmd == QLatin1String("quit")) {
            m_at = int(m_lines.size());
            return 0;
        }
        static const QStringList anywhere{"action", "shot", "answer", "title", "pick", "shotwin", "resize", "wait", "keys", "hebkeys", "focus", "window", "set", "hit", "push", "tab", "theme", "popup", "choose", "mouse"};  // (the home page too)
        const bool overWindow = QApplication::activeModalWidget() && (cmd == QLatin1String("type") || cmd == QLatin1String("press"));
        if (!view() && !anywhere.contains(cmd) && !overWindow) {
            say(QStringLiteral("  no document"));
            return 0;
        }
        if (cmd == QLatin1String("zoom")) {
            view()->setZoom(arg.toDouble() / 100.0);
            return 600;
        }
        if (cmd == QLatin1String("click") || cmd == QLatin1String("ctrlclick") || cmd == QLatin1String("dblclick")) {
            QPoint at;
            if (!find(arg, &at)) {
                say(QStringLiteral("  not found: ") + arg);
                return 0;
            }
            const Qt::KeyboardModifiers mods = cmd == QLatin1String("ctrlclick") ? Qt::ControlModifier : Qt::NoModifier;
            const bool twice = cmd == QLatin1String("dblclick");
            // (later: a click may open a window that waits for an answer)
            QTimer::singleShot(0, this, [this, at, mods, twice] {
                mouse(QEvent::MouseMove, at, mods);
                mouse(QEvent::MouseButtonPress, at, mods);
                mouse(QEvent::MouseButtonRelease, at, mods);
                if (twice) {
                    mouse(QEvent::MouseButtonDblClick, at, mods);
                    mouse(QEvent::MouseButtonRelease, at, mods);
                }
            });
            return 600;
        }
        if (cmd == QLatin1String("type")) {
            for (QChar c : arg) key(0, QString(c));
            return 300;
        }
        if (cmd == QLatin1String("press")) {
            static const QHash<QString, int> keys{{"Enter", Qt::Key_Return}, {"Escape", Qt::Key_Escape}, {"End", Qt::Key_End},
                                                  {"Home", Qt::Key_Home}, {"Backspace", Qt::Key_Backspace}, {"Delete", Qt::Key_Delete},
                                                  {"Left", Qt::Key_Left}, {"Right", Qt::Key_Right}, {"Tab", Qt::Key_Tab}};
            const int k = keys.value(arg, 0);
            QTimer::singleShot(0, this, [this, k] { key(k); });  // (Enter may open a window that waits)
            return 800;
        }
        if (cmd == QLatin1String("action")) {
            QAction* a = actionNamed(arg);
            if (!a) say(QStringLiteral("  no such menu item: ") + arg);
            else QTimer::singleShot(0, a, &QAction::trigger);  // (it may open a window that waits)
            return 600;
        }
        if (cmd == QLatin1String("answer")) {  // a button of the window that is open over the program
            QWidget* modal = QApplication::activeModalWidget();
            if (!modal) {
                say(QStringLiteral("  no window is asking"));
                return 0;
            }
            say(QStringLiteral("  window: ") + modal->windowTitle());
            for (QAbstractButton* b : modal->findChildren<QAbstractButton*>()) {
                QString t = b->text();
                t.remove('&');
                if (t == arg) {
                    QTimer::singleShot(0, b, &QAbstractButton::click);
                    // the window is the active one again, as when a person closes a message
                    QTimer::singleShot(200, m_w, [this] { QApplication::setActiveWindow(QApplication::activeModalWidget() ? QApplication::activeModalWidget() : front()); });
                    return 600;
                }
            }
            QStringList names;
            for (QAbstractButton* b : modal->findChildren<QAbstractButton*>()) names << b->text();
            say(QStringLiteral("  no such button: ") + arg + QStringLiteral(" (there are: ") + names.join(QStringLiteral(" | ")) + ')');
            return 0;
        }
        if (cmd == QLatin1String("pick")) {  // an item of a list in the window that is open over the program
            QWidget* modal = QApplication::activeModalWidget();
            for (QListWidget* l : modal ? modal->findChildren<QListWidget*>() : QList<QListWidget*>())
                for (int i = 0; i < l->count(); ++i)
                    if (l->item(i)->text() == arg) {
                        l->setCurrentRow(i);
                        return 400;
                    }
            for (QTreeWidget* l : modal ? modal->findChildren<QTreeWidget*>() : QList<QTreeWidget*>())
                for (QTreeWidgetItemIterator it(l); *it; ++it)
                    if ((*it)->text(0) == arg) {
                        l->setCurrentItem(*it);
                        return 400;
                    }
            say(QStringLiteral("  not in a list: ") + arg);
            return 0;
        }
        if (cmd == QLatin1String("shotwin")) {  // the window open over the program
            if (QWidget* modal = QApplication::activeModalWidget()) modal->grab().save(arg);
            else say(QStringLiteral("  no window is open"));
            return 0;
        }
        if (cmd == QLatin1String("focus")) {  // a box of the window, by its accessible name
            QWidget* top = QApplication::activeModalWidget() ? QApplication::activeModalWidget() : front();
            for (QWidget* w : top->findChildren<QWidget*>())
                if (w->accessibleName() == arg) {
                    top->activateWindow();
                    w->setFocus();
                    return 200;
                }
            say(QStringLiteral("  no such box: ") + arg);
            return 0;
        }
        // keys as the keyboard sends them, through the whole program: "keys Ctrl+G"; "hebkeys Ctrl+G" is
        // the same place on the keyboard while its language is Hebrew
        if (cmd == QLatin1String("keys") || cmd == QLatin1String("hebkeys")) {
            const QKeySequence seq = QKeySequence::fromString(arg);
            QWidget* top = QApplication::activeModalWidget() ? QApplication::activeModalWidget() : front();
            QWindow* win = top->window()->windowHandle();
            if (seq.isEmpty() || !win) return 0;
            const Qt::KeyboardModifiers mods = seq[0].keyboardModifiers();
            const int key = seq[0].key();
            static const QString heb = QString::fromUtf8("שנבגקכעיןחלךצמםפ/רדאוה'סטז");  // A .. Z
            const quint32 vk = key < 0x80 ? quint32(key) : 0;
            const int sent = cmd == QLatin1String("hebkeys") && key >= 'A' && key <= 'Z' ? heb[key - 'A'].unicode() : key;
            QTimer::singleShot(0, this, [win, mods, sent, vk] {
                using W = QWindowSystemInterface;  // (as the platform does)
                W::handleExtendedKeyEvent(win, QEvent::KeyPress, sent, mods, 1, vk, 0);
                W::handleExtendedKeyEvent(win, QEvent::KeyRelease, sent, mods, 1, vk, 0);
            });
            return 500;
        }
        if (cmd == QLatin1String("sub") || cmd == QLatin1String("push2")) {  // a window beside the main one: "sub SendCheckDialog a.png", "push2 button"
            for (QWidget* w : QApplication::topLevelWidgets()) {
                if (!w->isVisible() || !qobject_cast<QDialog*>(w)) continue;
                if (cmd == QLatin1String("sub")) {
                    if (!QString::fromLatin1(w->metaObject()->className()).endsWith(arg.section(' ', 0, 0))) continue;
                    w->grab().save(arg.section(' ', 1));
                    return 100;
                }
                for (QAbstractButton* b : w->findChildren<QAbstractButton*>())
                    if (QString(b->text()).remove('&') == arg) {
                        QTimer::singleShot(0, b, &QAbstractButton::click);
                        return 500;
                    }
            }
            say(QStringLiteral("  no such window or button: ") + arg);
            return 0;
        }
        if (cmd == QLatin1String("push")) {  // a button of the window itself
            for (QAbstractButton* b : front()->findChildren<QAbstractButton*>())
                if (QString(b->text()).remove('&') == arg && b->isVisible()) {
                    if (!b->isEnabled()) say(QStringLiteral("  the button is grey"));
                    QTimer::singleShot(0, b, &QAbstractButton::click);
                    return 400;
                }
            say(QStringLiteral("  no such button: ") + arg);
            return 0;
        }
        if (cmd == QLatin1String("over")) {  // the mouse is dragged over these words of the page, from the right
            QPoint at;
            if (!find(arg, &at)) {
                say(QStringLiteral("  not found: ") + arg);
                return 0;
            }
            const auto hit = view()->m_doc->search(arg, false, false).first();
            QRectF r = hit.rects.first(), l = hit.rects.last();
            for (const QRectF& x : hit.rects) {  // (a number is a piece of its own)
                if (std::abs(x.center().y() - r.center().y()) < 4) r = r.united(x);
                if (std::abs(x.center().y() - l.center().y()) < 4) l = l.united(x);
            }
            const QPoint a = view()->toViewport(hit.page, QPointF(r.right() - 0.5, r.center().y())).toPoint(), b = view()->toViewport(hit.page, QPointF(l.left() + 0.5, l.center().y())).toPoint();
            mouse(QEvent::MouseMove, a, Qt::NoModifier);
            mouse(QEvent::MouseButtonPress, a, Qt::NoModifier);
            for (int i = 1; i <= 8; ++i) mouse(QEvent::MouseMove, a + (b - a) * i / 8, Qt::NoModifier);
            mouse(QEvent::MouseButtonRelease, b, Qt::NoModifier);
            say(QStringLiteral("  [%1]").arg(view()->selectedText()));
            if (qEnvironmentVariableIsSet("YERIA_UIDEBUG")) {
                const int c = view()->m_doc->charIndexAt(hit.page, r.center(), 4);
                for (int i = c - 6; i < c + 12; ++i) say(QStringLiteral("    %1 %2 x=%3").arg(i).arg(view()->m_doc->textRange(hit.page, i, 1)).arg(view()->m_doc->textRects(hit.page, i, 1).value(0).center().x()));
                say(QStringLiteral("    from %1 to %2").arg(view()->m_selStart).arg(view()->m_selEnd));
            }
            return 400;
        }
        if (cmd == QLatin1String("after")) {  // a click between the letters, after these words of a Hebrew line
            QPoint at;
            if (!find(arg, &at)) {
                say(QStringLiteral("  not found: ") + arg);
                return 0;
            }
            const auto hit = view()->m_doc->search(arg, false, false).first();
            const QPoint a = view()->toViewport(hit.page, QPointF(hit.rects.last().left() - 0.3, hit.rects.last().center().y())).toPoint();
            mouse(QEvent::MouseMove, a, Qt::NoModifier);
            mouse(QEvent::MouseButtonPress, a, Qt::NoModifier);
            mouse(QEvent::MouseButtonRelease, a, Qt::NoModifier);
            return 400;
        }
        if (cmd == QLatin1String("wheel")) {  // notches, away from the person: positive
            QWidget* vp = view()->viewport();
            const QPointF at = vp->rect().center();
            QWheelEvent e(at, vp->mapToGlobal(at), QPoint(), QPoint(0, int(arg.toDouble() * 120)), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
            QApplication::sendEvent(vp, &e);
            return 400;
        }
        if (cmd == QLatin1String("where")) {  // the page, and where its edges are in the window
            const QRectF r = view()->pageRectViewport(view()->currentPage());
            say(QStringLiteral("  page %1: from %2 to %3 of %4, zoom %5").arg(view()->currentPage() + 1).arg(r.top()).arg(r.bottom()).arg(view()->viewport()->height()).arg(view()->zoom()));
            return 0;
        }
        if (cmd == QLatin1String("selected")) {
            say(QStringLiteral("  [%1]").arg(view()->selectedText()));
            return 0;
        }
        if (cmd == QLatin1String("dragat")) {  // from one point of the page to another: "dragat x1 y1 x2 y2"
            const QStringList v = arg.split(' ');
            auto pt = [&](int i) { return view()->toViewport(view()->currentPage(), QPointF(v.value(i).toDouble(), v.value(i + 1).toDouble())).toPoint(); };
            const QPoint a = pt(0), b = pt(2);
            mouse(QEvent::MouseMove, a, Qt::NoModifier);
            mouse(QEvent::MouseButtonPress, a, Qt::NoModifier);
            for (int i = 1; i <= 8; ++i) mouse(QEvent::MouseMove, a + (b - a) * i / 8, Qt::NoModifier);
            mouse(QEvent::MouseButtonRelease, b, Qt::NoModifier);
            return 400;
        }
        if (cmd == QLatin1String("title")) {
            say(QStringLiteral("  title: ") + m_w->windowTitle());
            return 0;
        }
        if (cmd == QLatin1String("clickat")) {  // a point of the page, in points from its top left
            const QPoint at = view()->toViewport(view()->currentPage(), QPointF(arg.section(' ', 0, 0).toDouble(), arg.section(' ', 1, 1).toDouble())).toPoint();
            QTimer::singleShot(0, this, [this, at] {
                mouse(QEvent::MouseMove, at, Qt::NoModifier);
                mouse(QEvent::MouseButtonPress, at, Qt::NoModifier);
                mouse(QEvent::MouseButtonRelease, at, Qt::NoModifier);
            });
            return 600;
        }
        if (cmd == QLatin1String("shot")) {
            m_w->grab().save(arg);
            return 0;
        }
        if (cmd == QLatin1String("saveas")) {
            QString err;
            say(view()->m_doc->saveAs(arg, &err) ? QStringLiteral("  saved") : QStringLiteral("  not saved: ") + err);
            return 0;
        }
        say(QStringLiteral("  unknown command"));
        return 0;
    }
};

void runUiScript(MainWindow* window, const QString& scriptPath, const QString& logPath) {
    QFile f(scriptPath);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return;
    auto* s = new UiScript(window, QString::fromUtf8(f.readAll()).split('\n'), logPath);
    s->setParent(window);
    QTimer::singleShot(1500, s, [s] { s->next(); });
}

}  // namespace yeria
