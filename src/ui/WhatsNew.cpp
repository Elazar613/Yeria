#include "ui/WhatsNew.h"

#include "app/Icons.h"
#include "app/Settings.h"

#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPainter>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QTextBrowser>
#include <QVBoxLayout>
#include <QVersionNumber>

namespace yeria {

namespace {
struct Item {
    QString icon, title, text;
};
struct Version {
    QString number;
    QList<Item> items;
};
}  // namespace

// The newest first. In plain words: what a person can do now, and where it is.
static QList<Version> releases() {
    return {
        {QStringLiteral("0.2.0"),
         {
             {"pencil", WhatsNewDialog::tr("Write a document in Yeria"),
              WhatsNewDialog::tr("A letter, a report, a form or a book, from the first word, written on the page itself as in a word processor. With tables, footnotes, "
                                 "formulas and signs. Each document is a tab, beside the home page and the open PDF files.")},
             {"circle-check", WhatsNewDialog::tr("Check before sending"),
              WhatsNewDialog::tr("Words under a black box that can still be copied, comments that were left, empty fields, your name in the file: File > Check before "
                                 "sending shows them, and mends them with one click.")},
             {"message", WhatsNewDialog::tr("Corrections go back into the text"),
              WhatsNewDialog::tr("Somebody marked corrections on a PDF that you wrote in Yeria? Open it, choose \"Go on writing it\", and accept them one by one.")},
             {"id-badge", WhatsNewDialog::tr("Forms that know you"),
              WhatsNewDialog::tr("Write your name, ID number, address and phone once, and Yeria puts them into the right fields of every form. For several people too: "
                                 "Forms > Fill in my details.")},
             {"file-word", WhatsNewDialog::tr("Yeria inside Word"),
              WhatsNewDialog::tr("A \"Yeria\" tab in Word: open the document as a PDF, sign it, or save it. To add it: the \"Add to Word\" button at the top "
                    "of the window, or Tools > Install the Word add-in.")},
             {"file-text", WhatsNewDialog::tr("PDF to Word looks like the original"),
              WhatsNewDialog::tr("Drawings, circuits and formulas stay whole, lists keep their own numbers and letters, and headers, "
                                 "page numbers, bold and underlined words come along.")},
             {"folder-open", WhatsNewDialog::tr("Word and Excel files open right away"),
              WhatsNewDialog::tr("\"Open\" now shows Word, Excel and PowerPoint files and pictures too, not only PDF files.")},
             {"keyboard", WhatsNewDialog::tr("Keyboard shortcuts of your own"), WhatsNewDialog::tr("Choose the keys that are comfortable for you: Edit > Keyboard shortcuts.")},
             {"file-pencil", WhatsNewDialog::tr("Editing touches only what you change"),
              WhatsNewDialog::tr("Changing a word leaves the drawings, tables and formulas beside it exactly as they were. Typing in forms is kept, "
                                 "and Hebrew words with brackets, numbers and quotes are found.")},
             {"file-search", WhatsNewDialog::tr("Signs are read as they look"),
              WhatsNewDialog::tr("Ohm, degrees, arrows, check marks, Greek letters and mathematical signs stay right when you copy, search, edit or turn a PDF into Word.")},
             {"book", WhatsNewDialog::tr("Books open like books"),
              WhatsNewDialog::tr("Two pages side by side, bound on the right for Hebrew and on the left for foreign books, with the cover alone: "
                                 "View > Book, or the F8 key. A button on the side panel hides it.")},
             {"proofread", WhatsNewDialog::tr("Proof-reading"),
              WhatsNewDialog::tr("Replace, insert and delete words, and write comments that a typesetter sees in Acrobat too: the Proof-reading button, or F7. "
                                 "The comments can be sorted, filtered and ticked off.")},
             {"arrows-maximize", WhatsNewDialog::tr("A whole page at a time"),
              WhatsNewDialog::tr("Fit page (now Ctrl+0, as in Acrobat) fills the window from edge to edge, and the mouse wheel turns whole pages. Ctrl+1 is the actual size.")},
             {"palette", WhatsNewDialog::tr("Themes"), WhatsNewDialog::tr("Classic, office, notebook, wooden desk and more, each light, dark or soft: View > Theme.")},
             {"download", WhatsNewDialog::tr("Yeria tells you about updates"),
              WhatsNewDialog::tr("When a new version comes out, a button appears at the top of the window. Nothing is installed without you.")},
         }},
    };
}

static QPixmap roundIcon(const QString& name, const QColor& color, int d, qreal dpr) {
    QPixmap pm(QSize(d, d) * dpr);
    pm.setDevicePixelRatio(dpr);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(color);
    p.drawEllipse(QRectF(0, 0, d, d));
    const int i = d * 11 / 20;
    p.drawPixmap(QPointF((d - i) / 2.0, (d - i) / 2.0), Icons::colored(name, Qt::white).pixmap(QSize(i, i), dpr));
    return pm;
}

static QLabel* text(const QString& words, double size, bool bold, QWidget* parent) {
    auto* l = new QLabel(words, parent);
    l->setTextFormat(Qt::PlainText);
    l->setWordWrap(true);
    // (as rich text: in plain right-to-left text Qt leaves the space at the end of a line inside it, and cuts a letter)
    l->setText(QStringLiteral("<p dir=\"%1\">%2</p>").arg(l->isRightToLeft() ? QStringLiteral("rtl") : QStringLiteral("ltr"), l->text().toHtmlEscaped()));
    l->setTextFormat(Qt::RichText);
    QFont f = l->font();
    f.setPointSizeF(f.pointSizeF() * size);
    f.setBold(bold);
    l->setFont(f);
    return l;
}

WhatsNewDialog::WhatsNewDialog(const QString& since, bool all, QWidget* parent) : QDialog(parent) {
    setWindowTitle(tr("What's new in Yeria"));
    auto* lay = new QVBoxLayout(this);
    auto* head = new QHBoxLayout;
    auto* logo = new QLabel(this);
    logo->setPixmap(Icons::appIcon().pixmap(48, 48));
    head->addWidget(logo);
    head->addWidget(text(tr("What's new in Yeria"), 1.6, true, this), 1);
    lay->addLayout(head);

    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setAccessibleName(windowTitle());
    auto* page = new QWidget(scroll);
    auto* grid = new QGridLayout(page);
    grid->setColumnStretch(1, 1);
    grid->setHorizontalSpacing(14);
    grid->setVerticalSpacing(4);
    static const QList<QColor> colors{QColor("#2a5bd7"), QColor("#1d7a46"), QColor("#7b3fb8"), QColor("#b9400c"), QColor("#0f6e66")};
    int row = 0, n = 0;
    const QVersionNumber from = QVersionNumber::fromString(since);
    for (const Version& v : releases()) {
        if (!all && n > 0 && (from.isNull() || QVersionNumber::fromString(v.number) <= from)) break;
        grid->addWidget(text(tr("Version %1").arg(v.number), 1.1, true, page), row++, 0, 1, 2);
        for (const Item& it : v.items) {
            auto* icon = new QLabel(page);
            icon->setPixmap(roundIcon(it.icon, colors[n++ % colors.size()], 44, devicePixelRatioF()));
            grid->setRowMinimumHeight(row++, 8);
            grid->addWidget(icon, row, 0, 2, 1, Qt::AlignTop);
            grid->addWidget(text(it.title, 1.2, true, page), row++, 1);
            grid->addWidget(text(it.text, 1.1, false, page), row++, 1);
        }
        grid->setRowMinimumHeight(row++, 14);
    }
    grid->setRowStretch(row, 1);
    scroll->setWidget(page);
    lay->addWidget(scroll, 1);

    auto* bb = new QDialogButtonBox(this);
    QPushButton* ok = bb->addButton(tr("Got it"), QDialogButtonBox::AcceptRole);
    ok->setMinimumSize(140, 36);
    ok->setDefault(true);
    connect(bb, &QDialogButtonBox::accepted, this, &QDialog::accept);
    lay->addWidget(bb);
    resize(580, 600);
    ok->setFocus();
}

void WhatsNewDialog::showOnce(QWidget* parent, bool oldUser) {
    auto& s = Settings::instance().raw();
    const QString now = QStringLiteral(YERIA_VERSION);
    QString seen = s.value("ui/whatsNewSeen").toString();
    if (seen == now) return;
    if (seen.isEmpty() && oldUser) seen = QStringLiteral("0.1.0");  // (before Yeria kept this)
    s.setValue("ui/whatsNewSeen", now);
    // a small fix without news, or an older version put back, does not open a window
    if (!seen.isEmpty() && QVersionNumber::fromString(releases().first().number) <= QVersionNumber::fromString(seen)) return;
    WhatsNewDialog(seen, false, parent).exec();
}

// The notes come from the network: shown as words only, never given to a Markdown or HTML reader.
static QString plainNotes(QString s) {
    s.remove('\r');
    s.remove(QRegularExpression(QStringLiteral("<[^>\n]*>")));
    s.replace(QRegularExpression(QStringLiteral("^#+\\s*"), QRegularExpression::MultilineOption), QString());
    s.replace(QRegularExpression(QStringLiteral("^\\s*[-*]\\s+(?=\\S)"), QRegularExpression::MultilineOption), QStringLiteral("\u2022 "));
    s.replace(QRegularExpression(QStringLiteral("^\\s*[-*]\\s*$"), QRegularExpression::MultilineOption), QString());
    s.remove(QStringLiteral("**")).remove('`');
    return s.trimmed();
}

bool showUpdate(QWidget* parent, const Updater::Release& r) {
    QDialog d(parent);
    d.setWindowTitle(WhatsNewDialog::tr("A new version of Yeria"));
    auto* lay = new QVBoxLayout(&d);
    lay->addWidget(text(WhatsNewDialog::tr("Yeria %1 is out").arg(r.version), 1.5, true, &d));
    lay->addWidget(text(WhatsNewDialog::tr("You have version %1. Your settings and documents stay as they are.").arg(QStringLiteral(YERIA_VERSION)), 1.1, false, &d));
    if (!r.notes.trimmed().isEmpty()) {
        auto* notes = new QTextBrowser(&d);
        notes->setAccessibleName(WhatsNewDialog::tr("What is new in it"));
        notes->setOpenLinks(false);
        notes->setPlainText(plainNotes(r.notes));
        lay->addWidget(notes, 1);
    }
    lay->addWidget(text(WhatsNewDialog::tr("The download opens in your browser. When it ends, close Yeria and open the file that was downloaded."), 1.0, false, &d));
    auto* row = new QHBoxLayout;
    auto* skip = new QPushButton(WhatsNewDialog::tr("Skip this version"), &d);
    auto* later = new QPushButton(WhatsNewDialog::tr("Later"), &d);
    auto* get = new QPushButton(Icons::get("download"), WhatsNewDialog::tr("Download the update"), &d);
    get->setDefault(true);
    row->addWidget(skip);
    row->addStretch(1);
    row->addWidget(later);
    row->addWidget(get);
    for (QPushButton* b : {skip, later, get}) b->setMinimumSize(b->sizeHint().width() + 48, 38);
    lay->addLayout(row);
    QObject::connect(skip, &QPushButton::clicked, &d, [&d] { d.done(2); });
    QObject::connect(later, &QPushButton::clicked, &d, &QDialog::reject);
    QObject::connect(get, &QPushButton::clicked, &d, &QDialog::accept);
    d.resize(520, 400);
    get->setFocus();
    const int answer = d.exec();
    if (answer == QDialog::Accepted && !QDesktopServices::openUrl(r.link))
        QMessageBox::warning(parent, WhatsNewDialog::tr("A new version of Yeria"), WhatsNewDialog::tr("The browser did not open. The address of the download:\n%1").arg(r.link.toString()));
    if (answer == 2) Updater::skip(r.version);
    return answer == 2;
}

}  // namespace yeria
