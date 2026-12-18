#include "ui/UiScript.h"

#include "core/PdfDocument.h"
#include "ui/DocumentTab.h"
#include "ui/MainWindow.h"
#include "ui/PdfView.h"

#include <QAction>
#include <QApplication>
#include <QFile>
#include <QKeyEvent>
#include <QMenu>
#include <QMenuBar>
#include <QMouseEvent>
#include <QTextStream>
#include <QTimer>

#include <memory>

namespace yeria {

class UiScript : public QObject {  // (a friend of PdfView)
public:
    UiScript(MainWindow* w, QStringList lines, const QString& logPath) : m_w(w), m_lines(std::move(lines)), m_log(logPath) {
        m_log.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text);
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
    QStringList m_lines;
    int m_at = 0;
    QFile m_log;
    QMetaObject::Connection m_status;

    void say(const QString& s) {
        m_log.write((s + '\n').toUtf8());
        m_log.flush();
    }
    PdfView* view() const { return m_w->currentTab() ? m_w->currentTab()->view() : nullptr; }

    // where `text` is, in the view's pixels
    bool find(const QString& text, QPoint* at) {
        PdfView* v = view();
        if (!v || !v->m_doc) return false;
        const auto hits = v->m_doc->search(text, false, false);
        if (hits.isEmpty() || hits.first().rects.isEmpty()) return false;
        *at = v->toViewport(hits.first().page, hits.first().rects.first().center()).toPoint();
        return true;
    }
    void mouse(QEvent::Type t, QPoint at, Qt::KeyboardModifiers mods) {
        QWidget* vp = view()->viewport();
        QMouseEvent e(t, at, vp->mapToGlobal(at), Qt::LeftButton, t == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton, mods);
        QApplication::sendEvent(vp, &e);
    }
    QWidget* keyTarget() const {
        QWidget* f = QApplication::focusWidget();
        return f ? f : view()->viewport();
    }
    void key(int k, const QString& text = {}, Qt::KeyboardModifiers mods = Qt::NoModifier) {
        QKeyEvent p(QEvent::KeyPress, k, mods, text), r(QEvent::KeyRelease, k, mods, text);
        QWidget* t = keyTarget();
        QApplication::sendEvent(t, &p);
        QApplication::sendEvent(t, &r);
    }
    QAction* actionNamed(const QString& name) {
        for (QAction* a : m_w->findChildren<QAction*>()) {
            QString t = a->text();
            t.remove('&');
            if (t.compare(name, Qt::CaseInsensitive) == 0 || a->objectName() == name) return a;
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
        if (cmd == QLatin1String("log")) return 0;
        if (cmd == QLatin1String("quit")) {
            m_at = int(m_lines.size());
            return 0;
        }
        if (!view()) {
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
            mouse(QEvent::MouseMove, at, mods);
            mouse(QEvent::MouseButtonPress, at, mods);
            mouse(QEvent::MouseButtonRelease, at, mods);
            if (cmd == QLatin1String("dblclick")) {
                mouse(QEvent::MouseButtonDblClick, at, mods);
                mouse(QEvent::MouseButtonRelease, at, mods);
            }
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
            key(keys.value(arg, 0));
            return 800;
        }
        if (cmd == QLatin1String("action")) {
            QAction* a = actionNamed(arg);
            if (!a) say(QStringLiteral("  no such menu item: ") + arg);
            else a->trigger();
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
