#include "ui/SendCheckDialog.h"

#include "app/Icons.h"

#include <QApplication>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QVBoxLayout>

namespace yeria {

namespace {

QString mendText(presend::What w) {
    using presend::What;
    switch (w) {
    case What::Covered:
    case What::Unapplied: return SendCheckDialog::tr("Black out for good");
    case What::Comments: return SendCheckDialog::tr("Remove the comments");
    case What::Files: return SendCheckDialog::tr("Take them out");
    case What::Writer: return SendCheckDialog::tr("Remove the name");
    case What::BlankPages: return SendCheckDialog::tr("Delete");
    case What::NoText: return SendCheckDialog::tr("Recognize text...");
    case What::Large: return SendCheckDialog::tr("Make it smaller...");
    default: return {};
    }
}

}  // namespace

SendCheckDialog::SendCheckDialog(std::function<QVector<presend::Finding>()> check, std::function<void(const presend::Finding&)> show, std::function<bool(const presend::Finding&)> mend,
                                 std::function<void()> send, QWidget* parent)
    : QDialog(parent), m_check(std::move(check)), m_show(std::move(show)), m_mend(std::move(mend)) {
    setWindowTitle(tr("Check before sending"));
    setAttribute(Qt::WA_DeleteOnClose);
    resize(560, 560);
    auto* lay = new QVBoxLayout(this);
    m_summary = new QLabel(this);
    QFont f = m_summary->font();
    f.setPointSizeF(f.pointSizeF() * 1.25);
    f.setBold(true);
    m_summary->setFont(f);
    m_summary->setWordWrap(true);
    lay->addWidget(m_summary);
    m_scroll = new QScrollArea(this);
    m_scroll->setWidgetResizable(true);
    m_scroll->setFrameShape(QFrame::NoFrame);
    lay->addWidget(m_scroll, 1);
    auto* row = new QHBoxLayout;
    auto* mail = new QPushButton(Icons::get("mail"), tr("Send by e-mail..."), this);
    auto* again = new QPushButton(tr("Check again"), this);
    auto* shut = new QPushButton(tr("Close"), this);
    connect(mail, &QPushButton::clicked, this, [this, send = std::move(send)] {
        send();
        close();
    });
    connect(again, &QPushButton::clicked, this, &SendCheckDialog::refresh);
    connect(shut, &QPushButton::clicked, this, &QDialog::close);
    row->addWidget(mail);
    row->addStretch(1);
    row->addWidget(again);
    row->addWidget(shut);
    lay->addLayout(row);
    refresh();
}

void SendCheckDialog::refresh() {
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const auto found = m_check();
    QApplication::restoreOverrideCursor();
    const int serious = int(std::count_if(found.begin(), found.end(), [](const auto& f) { return f.serious; }));
    m_summary->setText(found.isEmpty() ? tr("Nothing was found that should stop you from sending.")
                       : serious       ? tr("%n thing(s) must be looked at before sending", nullptr, serious)
                                       : tr("%n thing(s) worth knowing before sending", nullptr, int(found.size())));
    auto* page = new QWidget;
    auto* col = new QVBoxLayout(page);
    col->setSpacing(8);
    for (const presend::Finding& f : found) {
        auto* card = new QFrame(page);
        card->setFrameShape(QFrame::StyledPanel);
        auto* cl = new QHBoxLayout(card);
        auto* mark = new QLabel(card);
        mark->setPixmap(Icons::colored(f.serious ? QStringLiteral("alert-triangle") : QStringLiteral("info-circle"), f.serious ? QColor("#c2410c") : QColor("#2a5bd7")).pixmap(28, 28));
        mark->setAccessibleName(f.serious ? tr("Important") : tr("For your knowledge"));
        cl->addWidget(mark, 0, Qt::AlignTop);
        auto* right = new QVBoxLayout;
        auto* words = new QLabel(f.text, card);
        words->setWordWrap(true);
        words->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        if (f.serious) {
            QFont b = words->font();
            b.setBold(true);
            words->setFont(b);
        }
        right->addWidget(words);
        auto* buttons = new QHBoxLayout;
        if (f.page >= 0) {
            auto* go = new QPushButton(tr("Show me"), card);
            go->setAccessibleDescription(f.text);
            connect(go, &QPushButton::clicked, this, [this, f] { m_show(f); });
            buttons->addWidget(go);
        }
        if (const QString t = mendText(f.what); !t.isEmpty()) {
            auto* fix = new QPushButton(t, card);
            fix->setAccessibleDescription(f.text);
            connect(fix, &QPushButton::clicked, this, [this, f] {
                if (m_mend(f)) refresh();
            });
            buttons->addWidget(fix);
        }
        buttons->addStretch(1);
        right->addLayout(buttons);
        cl->addLayout(right, 1);
        col->addWidget(card);
    }
    col->addStretch(1);
    m_scroll->setWidget(page);
}

}  // namespace yeria
