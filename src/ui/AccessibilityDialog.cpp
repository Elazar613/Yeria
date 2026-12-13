#include "ui/AccessibilityDialog.h"

#include "app/Icons.h"

#include <QApplication>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace yeria {

namespace {

// a round mark with a symbol, so the state is not told by colour alone
QIcon statusIcon(access::Status s) {
    QPixmap pm(40, 40);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    QColor c;
    QString sym;
    switch (s) {
    case access::Status::Passed: c = QColor(30, 140, 70); sym = QStringLiteral("✓"); break;
    case access::Status::Failed: c = QColor(200, 40, 40); sym = QStringLiteral("✕"); break;
    case access::Status::Manual: c = QColor(210, 120, 0); sym = QStringLiteral("?"); break;
    case access::Status::NotApplicable: c = QColor(130, 130, 130); sym = QStringLiteral("–"); break;
    }
    p.setPen(Qt::NoPen);
    p.setBrush(c);
    p.drawEllipse(QRectF(2, 2, 36, 36));
    QFont f = QApplication::font();
    f.setPixelSize(24);
    f.setBold(true);
    p.setFont(f);
    p.setPen(Qt::white);
    p.drawText(QRectF(2, 2, 36, 36), Qt::AlignCenter, sym);
    return QIcon(pm);
}

QString statusText(access::Status s) {
    switch (s) {
    case access::Status::Passed: return AccessibilityDialog::tr("Passed");
    case access::Status::Failed: return AccessibilityDialog::tr("Failed");
    case access::Status::Manual: return AccessibilityDialog::tr("Check by eye");
    case access::Status::NotApplicable: return AccessibilityDialog::tr("Does not apply");
    }
    return {};
}

QString fixText(access::Fix f) {
    switch (f) {
    case access::Fix::Title: return AccessibilityDialog::tr("Set a title...");
    case access::Fix::Language: return AccessibilityDialog::tr("Set the language...");
    case access::Fix::TabOrder: return AccessibilityDialog::tr("Fix");
    case access::Fix::FieldTooltips: return AccessibilityDialog::tr("Describe the fields");
    case access::Fix::LinkText: return AccessibilityDialog::tr("Describe the links");
    case access::Fix::Bookmarks: return AccessibilityDialog::tr("Add bookmarks");
    case access::Fix::Tags: return AccessibilityDialog::tr("Add tags");
    case access::Fix::Ocr: return AccessibilityDialog::tr("Recognize text...");
    case access::Fix::Security: return AccessibilityDialog::tr("Remove the protection...");
    case access::Fix::None: break;
    }
    return {};
}

}  // namespace

AccessibilityDialog::AccessibilityDialog(std::function<access::Report()> runCheck, std::function<bool(const access::Item&)> fix,
                                         std::function<bool(const access::Report&)> fixAll, QWidget* parent)
    : QDialog(parent), m_check(std::move(runCheck)), m_fix(std::move(fix)), m_fixAll(std::move(fixAll)) {
    setWindowTitle(tr("Accessibility check"));
    resize(820, 680);
    auto* lay = new QVBoxLayout(this);
    m_summary = new QLabel(this);
    QFont sf = m_summary->font();
    sf.setPointSizeF(sf.pointSizeF() * 1.2);
    sf.setBold(true);
    m_summary->setFont(sf);
    m_summary->setWordWrap(true);
    lay->addWidget(m_summary);
    auto* intro = new QLabel(tr("Checks whether people who use a screen reader, a magnifier or only the keyboard can use this document."), this);
    intro->setWordWrap(true);
    lay->addWidget(intro);
    m_tree = new QTreeWidget(this);
    m_tree->setColumnCount(2);
    m_tree->setHeaderHidden(true);
    m_tree->setIconSize(QSize(22, 22));
    m_tree->setAccessibleName(tr("Results"));
    m_tree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_tree->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_tree->header()->setStretchLastSection(false);
    lay->addWidget(m_tree, 1);
    m_detail = new QLabel(this);
    m_detail->setWordWrap(true);
    m_detail->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    m_detail->setMinimumHeight(m_detail->fontMetrics().lineSpacing() * 3);
    m_detail->setFrameShape(QFrame::StyledPanel);
    m_detail->setMargin(8);
    lay->addWidget(m_detail);
    auto* buttons = new QHBoxLayout;
    m_fixAllBtn = new QPushButton(Icons::get(QStringLiteral("accessible")), tr("&Fix everything that can be fixed automatically"), this);
    auto* again = new QPushButton(tr("Check &again"), this);
    auto* close = new QPushButton(tr("Close"), this);
    buttons->addWidget(m_fixAllBtn);
    buttons->addStretch(1);
    buttons->addWidget(again);
    buttons->addWidget(close);
    lay->addLayout(buttons);
    connect(m_fixAllBtn, &QPushButton::clicked, this, [this] {
        if (m_fixAll(m_report)) refresh();
    });
    connect(again, &QPushButton::clicked, this, &AccessibilityDialog::refresh);
    connect(close, &QPushButton::clicked, this, &QDialog::close);
    connect(m_tree, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem* it) { showDetail(it); });
    refresh();
}

void AccessibilityDialog::refresh() {
    QApplication::setOverrideCursor(Qt::WaitCursor);
    m_report = m_check();
    QApplication::restoreOverrideCursor();
    const auto& r = m_report;
    if (r.failed == 0)
        m_summary->setText(tr("No problems were found.") + (r.manual ? QStringLiteral(" ") + tr("%n item(s) to check by eye.", nullptr, r.manual) : QString()));
    else
        m_summary->setText(tr("%n problem(s) found", nullptr, r.failed) + QStringLiteral(" · ") + tr("%n passed", nullptr, r.passed) +
                           (r.manual ? QStringLiteral(" · ") + tr("%n to check by eye", nullptr, r.manual) : QString()));
    int automatic = 0;
    for (const auto& it : r.items)
        if (it.status == access::Status::Failed && access::isAutomatic(it.fix)) ++automatic;
    m_fixAllBtn->setEnabled(automatic > 0);
    m_tree->clear();
    QHash<QString, QTreeWidgetItem*> cats;
    QTreeWidgetItem* firstFailed = nullptr;
    for (int i = 0; i < r.items.size(); ++i) {
        const access::Item& it = r.items[i];
        QTreeWidgetItem*& cat = cats[it.category];
        if (!cat) {
            cat = new QTreeWidgetItem(m_tree, {it.category});
            QFont f = cat->font(0);
            f.setBold(true);
            cat->setFont(0, f);
            cat->setExpanded(true);
            cat->setFlags(Qt::ItemIsEnabled);
        }
        auto* row = new QTreeWidgetItem(cat, {it.name});
        row->setIcon(0, statusIcon(it.status));
        row->setData(0, Qt::UserRole, i);
        // read out as "Failed: The document has a title"
        row->setData(0, Qt::AccessibleTextRole, statusText(it.status) + QStringLiteral(": ") + it.name);
        row->setToolTip(0, it.detail);
        if (it.status == access::Status::Failed && !firstFailed) firstFailed = row;
        if (it.status == access::Status::Failed && it.fix != access::Fix::None) {
            auto* b = new QPushButton(fixText(it.fix), m_tree);
            b->setAccessibleName(fixText(it.fix) + QStringLiteral(" - ") + it.name);
            const access::Item item = it;
            connect(b, &QPushButton::clicked, this, [this, item] {
                if (m_fix(item)) refresh();
            });
            m_tree->setItemWidget(row, 1, b);
        }
    }
    m_tree->setCurrentItem(firstFailed ? firstFailed : (m_tree->topLevelItemCount() ? m_tree->topLevelItem(0)->child(0) : nullptr));
    m_tree->setFocus();
}

void AccessibilityDialog::showDetail(QTreeWidgetItem* item) {
    if (!item || !item->data(0, Qt::UserRole).isValid()) {
        m_detail->clear();
        return;
    }
    const access::Item& it = m_report.items.value(item->data(0, Qt::UserRole).toInt());
    m_detail->setText(QStringLiteral("<b>%1</b> — %2<br>%3").arg(statusText(it.status).toHtmlEscaped(), it.name.toHtmlEscaped(), it.detail.toHtmlEscaped()));
}

}  // namespace yeria
