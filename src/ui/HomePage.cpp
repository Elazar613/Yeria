#include "ui/HomePage.h"
#include "app/ShownPath.h"

#include "app/Icons.h"
#include "ui/Themes.h"

#include <QtGui/private/qhighdpiscaling_p.h>
#include <qpa/qplatformwindow.h>
#include <qpa/qwindowsysteminterface.h>

#include <QApplication>
#include <QEnterEvent>
#include <QFileInfo>
#include <QDir>
#include <QGridLayout>
#include <QHash>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QListWidget>
#include <QPainter>
#include <QPainterPath>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace yeria {

// ===================================================================== interface size
QList<int> uiScaleSteps() { return {75, 85, 100, 125, 150, 175, 200, 250}; }  // (smaller than 100: a small or crowded screen)

// The whole interface is scaled by Qt's own high-DPI machinery (the same that follows the
// Windows display setting): text, icons, menus, dialogs and margins all grow together, and
// page rendering stays sharp because it renders at the resulting device pixel ratio.
void applyUiScale(int percent) {
    const qreal factor = std::clamp(percent, 50, 300) / 100.0;
    static qreal current = 1.0;
    if (qFuzzyCompare(current, factor)) return;
    current = factor;
    // windows that are not maximized keep their layout and grow or shrink on screen
    QHash<QWidget*, QSize> sizes;
    const QWidgetList windows = QApplication::topLevelWidgets();
    for (QWidget* w : windows)
        if (w->isVisible() && w->windowHandle()) {
            sizes.insert(w, w->size());
            w->setUpdatesEnabled(false);
        }
    QHighDpiScaling::setGlobalFactor(factor);
    for (auto it = sizes.cbegin(); it != sizes.cend(); ++it) {
        QWidget* w = it.key();
        QWindow* win = w->windowHandle();
        QEvent ev(QEvent::ScreenChangeInternal);
        QCoreApplication::sendEvent(w, &ev);
        // new device pixel ratio: fonts, icons and the window buffer at the new size
        QWindowSystemInterface::handleWindowDevicePixelRatioChanged<QWindowSystemInterface::SynchronousDelivery>(win);
        if (w->isMaximized() || w->isFullScreen()) {
            // the window stays where it is on screen: tell Qt its size in the new units (no
            // restore and maximize again, which made the window flash)
            if (QPlatformWindow* pw = win->handle())
                QWindowSystemInterface::handleGeometryChange<QWindowSystemInterface::SynchronousDelivery>(win, pw->geometry());
        } else {
            QSize s = it.value();
            if (QScreen* sc = win->screen()) s = s.boundedTo(sc->availableGeometry().size());
            w->resize(s);
        }
    }
    for (auto it = sizes.cbegin(); it != sizes.cend(); ++it) {
        it.key()->setUpdatesEnabled(true);
        it.key()->update();
    }
}

// ===================================================================== TaskTile
TaskTile::TaskTile(const QString& icon, const QColor& color, const QString& title, const QString& description, QWidget* parent)
    : QAbstractButton(parent), m_icon(icon), m_title(title), m_desc(description), m_color(color) {
    setText(title);  // read by screen readers
    setAccessibleName(title);
    setAccessibleDescription(description);
    setToolTip(description);
    setFocusPolicy(Qt::StrongFocus);
    setCursor(Qt::PointingHandCursor);
    setAttribute(Qt::WA_Hover);
}

void TaskTile::setScale(double s) {
    m_scale = s;
    updateGeometry();
    update();
}

QSize TaskTile::sizeHint() const {
    QFont tf = font();
    tf.setBold(true);
    tf.setPointSizeF(tf.pointSizeF() * 1.3);
    QFont df = font();
    df.setPointSizeF(df.pointSizeF() * 1.05);
    const QFontMetrics tm(tf), dm(df);
    const int w = int(std::lround(std::max(230.0 * m_scale, tm.averageCharWidth() * 18.0)));
    const int h = int(std::lround(18 * m_scale + 64 * m_scale + 12 * m_scale + 2 * tm.lineSpacing() + 6 * m_scale + 3 * dm.lineSpacing() + 14 * m_scale));
    return {w, h};
}

void TaskTile::keyPressEvent(QKeyEvent* e) {
    if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) {
        animateClick();
        return;
    }
    QAbstractButton::keyPressEvent(e);
}

void TaskTile::enterEvent(QEnterEvent* e) {
    m_hover = true;
    update();
    QAbstractButton::enterEvent(e);
}

void TaskTile::leaveEvent(QEvent* e) {
    m_hover = false;
    update();
    QAbstractButton::leaveEvent(e);
}

static QColor mix(const QColor& a, const QColor& b, double t) {
    return QColor::fromRgbF(float(a.redF() * (1 - t) + b.redF() * t), float(a.greenF() * (1 - t) + b.greenF() * t),
                            float(a.blueF() * (1 - t) + b.blueF() * t));
}

void TaskTile::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QPalette& pal = palette();
    const QColor window = pal.color(QPalette::Window);
    // dark or light by the text colour too (the window colour alone can be out of step with it
    // while the theme changes), and the text always in contrast with the tile
    const bool dark = window.lightness() < 128 && pal.color(QPalette::WindowText).lightness() > 128;
    const double s = m_scale;
    // the tile as the theme draws it: a card, a sticky note, a flat tile, a round bubble
    const Look& look = currentLook();
    const bool sticky = look.tiles == TileStyle::Sticky, flat = look.tiles == TileStyle::Flat, bubble = look.tiles == TileStyle::Bubble,
               card = look.tiles == TileStyle::Card;
    QColor bg = dark ? window.lighter(155) : QColor(Qt::white);
    if (look.tile.isValid()) bg = dark ? look.tile.lighter(130) : look.tile;
    if (sticky) bg = dark ? mix(look.tile, m_color, 0.18) : mix(QColor("#fff8c4"), m_color, 0.10);
    if (bubble) bg = mix(dark ? look.tile : QColor(Qt::white), m_color, dark ? 0.35 : 0.22);
    if (m_hover) bg = mix(bg, m_color, dark ? 0.22 : sticky || bubble ? 0.18 : 0.10);
    if (isDown()) bg = mix(bg, m_color, dark ? 0.35 : 0.20);
    const QRectF r = QRectF(rect()).adjusted(3, 3, -3, -3);
    const double radius = (sticky || flat ? 3 : bubble ? 22 : card ? 8 : 14) * s;
    if (sticky || card) {  // its shadow on the paper or the desk
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0, 0, 0, dark ? 70 : 30));
        p.drawRoundedRect(r.translated(2, 3), radius, radius);
    }
    p.setPen(bubble && !m_hover ? QPen(Qt::NoPen) : QPen(m_hover ? m_color : pal.color(QPalette::Mid), m_hover ? 2.0 : 1.0));
    p.setBrush(bg);
    p.drawRoundedRect(r, radius, radius);
    if (flat) p.fillRect(QRectF(r.left(), r.top(), r.width(), 6 * s), m_color);  // a band in the tile's colour
    if (sticky) {  // a strip of tape holding it
        const QRectF tape(r.center().x() - 28 * s, r.top() - 6 * s, 56 * s, 14 * s);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(255, 255, 255, dark ? 60 : 150));
        p.drawRect(tape);
    }
    if (hasFocus()) {  // a frame that is easy to see, for keyboard users
        p.setPen(QPen(pal.color(QPalette::Highlight), std::max(3.0, 3 * s)));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(r.adjusted(1, 1, -1, -1), radius, radius);
    }
    // icon on a coloured circle
    const double d = 64 * s;
    const QRectF circle(r.center().x() - d / 2, r.top() + 18 * s, d, d);
    p.setPen(Qt::NoPen);
    p.setBrush(m_color);
    p.drawEllipse(circle);
    const int iconPx = int(std::lround(34 * s));
    const QPixmap pm = Icons::colored(m_icon, Qt::white).pixmap(QSize(iconPx, iconPx), devicePixelRatioF());
    p.drawPixmap(QPointF(circle.center().x() - iconPx / 2.0, circle.center().y() - iconPx / 2.0), pm);
    // title and description
    QFont tf = font();
    tf.setBold(true);
    tf.setPointSizeF(tf.pointSizeF() * 1.3);
    const QFontMetrics tm(tf);
    const double pad = 10 * s;
    QRectF tr(r.left() + pad, circle.bottom() + 12 * s, r.width() - 2 * pad, 2 * tm.lineSpacing());
    p.setFont(tf);
    const QColor text = bg.lightness() < 140 ? QColor(Qt::white) : QColor(20, 20, 20);
    p.setPen(text);
    p.drawText(tr, Qt::AlignHCenter | Qt::AlignTop | Qt::TextWordWrap, m_title);
    QColor muted = text;
    muted.setAlphaF(0.78f);
    QFont df = font();
    df.setPointSizeF(df.pointSizeF() * 1.05);
    p.setFont(df);
    p.setPen(muted);
    QRectF dr(r.left() + pad, tr.bottom() + 6 * s, r.width() - 2 * pad, r.bottom() - tr.bottom() - 6 * s - 8 * s);
    p.drawText(dr, Qt::AlignHCenter | Qt::AlignTop | Qt::TextWordWrap, m_desc);
}

// ===================================================================== HomePage
HomePage::HomePage(QWidget* parent) : QWidget(parent) {
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    auto* scroll = new QScrollArea(this);
    scroll->setAccessibleName(tr("Home"));
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    outer->addWidget(scroll);
    m_content = new QWidget(scroll);
    m_content->setObjectName(QStringLiteral("homePaper"));  // (the notebook look draws paper here)
    m_content->setAttribute(Qt::WA_StyledBackground);
    m_margin = new QWidget(m_content);  // the red margin line of a notebook page (only the notebook look colours it)
    m_margin->setObjectName(QStringLiteral("paperMargin"));
    m_margin->setAttribute(Qt::WA_StyledBackground);
    m_margin->setAttribute(Qt::WA_TransparentForMouseEvents);
    scroll->setWidget(m_content);
    auto* hcenter = new QHBoxLayout(m_content);
    m_column = new QWidget(m_content);
    hcenter->addStretch(1);
    hcenter->addWidget(m_column, 0, Qt::AlignTop);
    hcenter->addStretch(1);
    auto* lay = new QVBoxLayout(m_column);
    lay->setContentsMargins(0, 0, 0, 0);

    // header: name on the reading side, interface size on the other
    auto* top = new QHBoxLayout;
    m_logo = new QLabel(m_column);
    top->addWidget(m_logo);
    m_title = new QLabel(m_column);
    m_title->setText(tr("Yeria"));
    top->addWidget(m_title);
    top->addStretch(1);
    m_sizeLabel = new QLabel(tr("Display size:"), m_column);
    m_smaller = new QToolButton(m_column);
    m_larger = new QToolButton(m_column);
    m_sizeValue = new QLabel(m_column);
    m_smaller->setText(QStringLiteral("−"));  // minus sign
    m_larger->setText(QStringLiteral("+"));
    m_smaller->setToolTip(tr("Smaller"));
    m_larger->setToolTip(tr("Larger"));
    m_smaller->setAccessibleName(tr("Smaller display"));
    m_larger->setAccessibleName(tr("Larger display"));
    m_sizeLabel->setBuddy(m_larger);
    for (QToolButton* b : {m_smaller, m_larger}) b->setFocusPolicy(Qt::StrongFocus);
    top->addWidget(m_sizeLabel);
    top->addWidget(m_smaller);
    top->addWidget(m_sizeValue);
    top->addWidget(m_larger);
    lay->addLayout(top);
    connect(m_smaller, &QToolButton::clicked, this, [this] {
        const auto steps = uiScaleSteps();
        int i = int(std::lower_bound(steps.begin(), steps.end(), m_scale) - steps.begin());
        if (i > 0) emit scaleRequested(steps[i - 1]);
    });
    connect(m_larger, &QToolButton::clicked, this, [this] {
        const auto steps = uiScaleSteps();
        auto it = std::upper_bound(steps.begin(), steps.end(), m_scale);
        if (it != steps.end()) emit scaleRequested(*it);
    });

    m_question = new QLabel(tr("What would you like to do?"), m_column);
    lay->addWidget(m_question);
    auto* gridHost = new QWidget(m_column);
    m_grid = new QGridLayout(gridHost);
    m_grid->setContentsMargins(0, 0, 0, 0);
    lay->addWidget(gridHost);

    m_side = new QWidget(m_content);
    auto* sideLay = new QVBoxLayout(m_side);
    sideLay->setContentsMargins(0, 0, 0, 0);
    m_recentTitle = new QLabel(tr("Recent files"), m_side);
    sideLay->addWidget(m_recentTitle);
    m_recent = new QListWidget(m_side);
    m_recent->setAccessibleName(tr("Recent files"));
    m_recent->setMinimumHeight(140);
    m_recent->setTextElideMode(Qt::ElideMiddle);
    sideLay->addWidget(m_recent);
    lay->addWidget(m_side);
    connect(m_recent, &QListWidget::itemActivated, this, [this](QListWidgetItem* it) { emit openRecent(it->data(Qt::UserRole).toString()); });
    connect(m_recent, &QListWidget::itemClicked, this, [this](QListWidgetItem* it) { emit openRecent(it->data(Qt::UserRole).toString()); });
    m_hint = new QLabel(tr("Tip: drag PDF, Word, Excel or PowerPoint files into this window to open them."), m_column);
    m_hint->setWordWrap(true);
    lay->addWidget(m_hint);
    lay->addStretch(1);
    setScale(100);
}

void HomePage::setTasks(const QVector<Task>& tasks) {
    qDeleteAll(m_tiles);
    m_tiles.clear();
    m_tasks = tasks;
    for (const Task& t : tasks) {
        auto* tile = new TaskTile(t.icon, t.color, t.title, t.description, m_grid->parentWidget());
        connect(tile, &QAbstractButton::clicked, this, [run = t.run] {
            if (run) run();
        });
        tile->installEventFilter(this);
        m_tiles << tile;
    }
    setScale(m_scale);
}

void HomePage::setRecentFiles(const QStringList& files) {
    m_recent->clear();
    for (const QString& f : files) {
        auto* it = new QListWidgetItem(Icons::get(QStringLiteral("file")), QFileInfo(f).fileName(), m_recent);
        it->setToolTip(shownPath(f));
        it->setData(Qt::UserRole, f);
        if (!QFileInfo::exists(f)) it->setForeground(Qt::gray);
    }
    m_side->setVisible(!files.isEmpty());
    m_columns = 0;
    m_sideMode = !m_sideMode;  // (laid out again: its height follows the number of files)
    relayout();
}

void HomePage::setScale(int percent) {
    m_scale = percent;
    const double s = 1.0;  // the whole interface is scaled globally
    for (TaskTile* t : std::as_const(m_tiles)) t->setScale(s);
    QFont big = font();
    big.setPointSizeF(big.pointSizeF() * 2.0);
    big.setBold(true);
    m_title->setFont(big);
    QFont q = font();
    q.setPointSizeF(q.pointSizeF() * 1.45);
    q.setBold(true);
    m_question->setFont(q);
    QFont rt = font();
    rt.setPointSizeF(rt.pointSizeF() * 1.2);
    rt.setBold(true);
    m_recentTitle->setFont(rt);
    m_logo->setPixmap(Icons::appIcon().pixmap(int(56 * s), int(56 * s)));
    m_sizeValue->setText(QStringLiteral("%1%").arg(percent));
    m_sizeValue->setAccessibleName(tr("Display size %1 percent").arg(percent));
    const int btn = int(std::lround(36 * s));
    for (QToolButton* b : {m_smaller, m_larger}) {
        b->setMinimumSize(btn, btn);
        QFont bf = font();
        bf.setPointSizeF(bf.pointSizeF() * 1.4);
        bf.setBold(true);
        b->setFont(bf);
    }
    m_smaller->setEnabled(percent > uiScaleSteps().first());
    m_larger->setEnabled(percent < uiScaleSteps().last());
    m_recent->setIconSize(QSize(int(22 * s), int(22 * s)));
    m_grid->setSpacing(int(16 * s));
    const int margin = int(28 * s);
    m_content->layout()->setContentsMargins(margin, margin, margin, margin);
    static_cast<QVBoxLayout*>(m_column->layout())->setSpacing(int(14 * s));
    m_columns = 0;
    relayout();
}

// the width of the recent files beside the tiles
static int sideWidth() { return 340; }

int HomePage::columns() const {
    if (m_tiles.isEmpty()) return 1;
    const int tileW = m_tiles.first()->sizeHint().width() + m_grid->spacing();
    int avail = width() - 2 * m_content->layout()->contentsMargins().left() - 24;
    // beside the tiles when at least three columns of them still fit
    if (!m_side->isHidden() && (avail - sideWidth() - m_grid->spacing() * 2) / std::max(1, tileW) >= 3) avail -= sideWidth() + m_grid->spacing() * 2;
    return std::clamp(avail / std::max(1, tileW), 1, 5);
}

void HomePage::relayout() {
    const int cols = columns();
    const int tileW = m_tiles.isEmpty() ? 0 : m_tiles.first()->sizeHint().width() + m_grid->spacing();
    const int avail = width() - 2 * m_content->layout()->contentsMargins().left() - 24;
    const bool side = !m_side->isHidden() && tileW > 0 && (avail - sideWidth() - m_grid->spacing() * 2) / tileW >= 3;
    if (cols == m_columns && side == m_sideMode) return;
    m_columns = cols;
    if (side != m_sideMode || !m_side->parentWidget()) {
        m_sideMode = side;
        auto* hcenter = static_cast<QHBoxLayout*>(m_content->layout());
        auto* lay = static_cast<QVBoxLayout*>(m_column->layout());
        hcenter->removeWidget(m_side);
        lay->removeWidget(m_side);
        for (int i = hcenter->count() - 1; i >= 0; --i)  // the spacing put beside the tiles
            if (hcenter->itemAt(i)->spacerItem() && hcenter->itemAt(i)->spacerItem()->sizePolicy().horizontalPolicy() == QSizePolicy::Fixed)
                delete hcenter->takeAt(i);
        if (side) {
            // beside the tiles, at the end of the line (the left in Hebrew), level with them
            hcenter->insertSpacing(hcenter->indexOf(m_column) + 1, m_grid->spacing() * 2);
            hcenter->insertWidget(hcenter->indexOf(m_column) + 2, m_side, 0, Qt::AlignTop);
            m_side->setFixedWidth(sideWidth());
            // as tall as its files (up to the height of the tiles)
            const int rows = m_recent->count(), rowH = std::max(20, m_recent->sizeHintForRow(0));
            const int tilesH = m_question->sizeHint().height() + 3 * (m_tiles.isEmpty() ? 150 : m_tiles.first()->sizeHint().height());
            m_recent->setFixedHeight(std::clamp(rows * rowH + 2 * m_recent->frameWidth() + 8, 140, std::max(140, tilesH)));
        } else {
            lay->insertWidget(lay->indexOf(m_hint), m_side);
            m_side->setMinimumWidth(0);
            m_side->setMaximumWidth(QWIDGETSIZE_MAX);
            m_recent->setMinimumHeight(140);
            m_recent->setMaximumHeight(QWIDGETSIZE_MAX);
        }
    }
    for (TaskTile* t : std::as_const(m_tiles)) m_grid->removeWidget(t);
    for (int i = 0; i < m_tiles.size(); ++i) {
        m_tiles[i]->setFixedSize(m_tiles[i]->sizeHint());
        m_grid->addWidget(m_tiles[i], i / cols, i % cols);
    }
    if (!m_tiles.isEmpty()) m_column->setFixedWidth(cols * m_tiles.first()->width() + (cols - 1) * m_grid->spacing());
    // keyboard order follows reading order
    for (int i = 1; i < m_tiles.size(); ++i) setTabOrder(m_tiles[i - 1], m_tiles[i]);
}

void HomePage::showEvent(QShowEvent* e) {
    QWidget::showEvent(e);
    if (!m_tiles.isEmpty() && !m_column->isAncestorOf(QApplication::focusWidget())) m_tiles.first()->setFocus(Qt::OtherFocusReason);
}

void HomePage::resizeEvent(QResizeEvent* e) {
    QWidget::resizeEvent(e);
    // the margin on the reading side, a little in from the edge, from the top to the bottom
    const int x = layoutDirection() == Qt::RightToLeft ? m_content->width() - 48 : 46;
    m_margin->setGeometry(x, 0, 2, std::max(m_content->height(), height()));
    m_margin->lower();
    relayout();
}

void HomePage::changeEvent(QEvent* e) {
    QWidget::changeEvent(e);
    if (e->type() == QEvent::FontChange || e->type() == QEvent::ApplicationFontChange) {
        m_columns = 0;
        setScale(m_scale);
    }
}

// Arrow keys move between tiles like in a grid (mirrored in right-to-left layouts).
bool HomePage::eventFilter(QObject* o, QEvent* e) {
    if (e->type() != QEvent::KeyPress) return QWidget::eventFilter(o, e);
    auto* tile = qobject_cast<TaskTile*>(o);
    const int i = m_tiles.indexOf(tile);
    if (i < 0) return false;
    const int key = static_cast<QKeyEvent*>(e)->key();
    const bool rtl = layoutDirection() == Qt::RightToLeft;
    int next = -1;
    switch (key) {
    case Qt::Key_Right: next = rtl ? i - 1 : i + 1; break;
    case Qt::Key_Left: next = rtl ? i + 1 : i - 1; break;
    case Qt::Key_Down: next = i + std::max(1, m_columns); break;
    case Qt::Key_Up: next = i - std::max(1, m_columns); break;
    case Qt::Key_Home: next = 0; break;
    case Qt::Key_End: next = int(m_tiles.size()) - 1; break;
    default: return false;
    }
    if (next >= 0 && next < m_tiles.size()) {
        m_tiles[next]->setFocus(Qt::TabFocusReason);
        if (auto* sa = findChild<QScrollArea*>())
            sa->ensureWidgetVisible(m_tiles[next], 20, 20);
    } else if (key == Qt::Key_Down && next >= m_tiles.size() && m_recent->isVisible()) {
        m_recent->setFocus(Qt::TabFocusReason);
    }
    return true;
}

}  // namespace yeria
