#include "core/Translate.h"

#include "core/PdfDocument.h"
#include "core/Pdfium.h"
#include "core/TextEdit.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSet>
#include <QTimer>

#include <fpdf_edit.h>
#include <fpdf_text.h>

#include <algorithm>

namespace yeria::translate {

namespace {

// One request to Ollama, waited for (an event loop keeps the program responsive meanwhile).
QJsonObject post(const QString& url, const QJsonObject& body, int timeoutMs, QString* error) {
    QNetworkAccessManager net;
    QNetworkRequest req{QUrl(url)};
    req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    req.setTransferTimeout(timeoutMs);
    QNetworkReply* r = body.isEmpty() ? net.get(req) : net.post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
    QEventLoop loop;
    QObject::connect(r, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    loop.exec();
    r->deleteLater();
    if (r->error() != QNetworkReply::NoError) {
        if (error) *error = r->errorString();
        return {};
    }
    return QJsonDocument::fromJson(r->readAll()).object();
}

}  // namespace

QString ollamaUrl() {
    QString h = qEnvironmentVariable("OLLAMA_HOST").trimmed();
    if (h.isEmpty()) return QStringLiteral("http://127.0.0.1:11434");
    if (!h.startsWith(QLatin1String("http"))) h = QStringLiteral("http://") + h;
    QUrl u(h);
    if (u.host() == QLatin1String("0.0.0.0") || u.host() == QLatin1String("::") || u.host().isEmpty()) u.setHost(QStringLiteral("127.0.0.1"));
    if (u.port() < 0) u.setPort(11434);
    return u.toString(QUrl::StripTrailingSlash);
}

QString bestModel(const QString& url, QString* error) {
    const QJsonObject tags = post(url + QStringLiteral("/api/tags"), {}, 5000, error);
    QStringList names;
    for (const auto& m : tags.value(QStringLiteral("models")).toArray()) {
        const QString n = m.toObject().value(QStringLiteral("name")).toString();
        if (!n.contains(QLatin1String("embed"), Qt::CaseInsensitive) && !n.contains(QLatin1String("coder"), Qt::CaseInsensitive) &&
            !n.contains(QLatin1String("vision"), Qt::CaseInsensitive))
            names << n;
    }
    // multilingual models first, the larger of a kind first
    std::sort(names.begin(), names.end(), [](const QString& a, const QString& b) {
        auto rank = [](const QString& n) {
            static const char* order[] = {"qwen3", "qwen2.5", "gemma", "aya", "llama3", "mistral"};
            for (int i = 0; i < 6; ++i)
                if (n.startsWith(QLatin1String(order[i]))) return i;
            return 9;
        };
        return rank(a) != rank(b) ? rank(a) < rank(b) : a > b;
    });
    if (names.isEmpty() && error && error->isEmpty()) *error = QCoreApplication::translate("Translate", "No AI model is installed (Ollama).");
    return names.value(0);
}

Translator ollama(const QString& url, const QString& modelIn, const QString& language) {
    return [url, modelIn, language](const QStringList& texts, QString* error) -> QStringList {
        const QString model = modelIn.isEmpty() ? bestModel(url, error) : modelIn;
        if (model.isEmpty()) return {};
        const QString system = QStringLiteral(
                                   "You are a professional translator of official documents. Translate every item of the JSON array "
                                   "\"items\" into %1. Keep numbers, dates, times, ID numbers, phone numbers and codes exactly as they are. "
                                   "Write names of people and places in the letters of %1 (transliterate them). Keep line breaks. "
                                   "Translate each item on its own, in order. Answer with JSON: {\"items\": [...]} with exactly %2 strings.")
                                   .arg(language)
                                   .arg(texts.size());
        QJsonArray items;
        for (const QString& t : texts) items << t;
        const QJsonObject schema{{"type", "object"},
                                 {"properties", QJsonObject{{"items", QJsonObject{{"type", "array"}, {"items", QJsonObject{{"type", "string"}}}}}}},
                                 {"required", QJsonArray{"items"}}};
        const QJsonObject body{{"model", model},
                               {"stream", false},
                               {"think", false},
                               {"format", schema},
                               {"options", QJsonObject{{"temperature", 0.1}, {"num_ctx", 16384}}},
                               {"messages", QJsonArray{QJsonObject{{"role", "system"}, {"content", system}},
                                                       QJsonObject{{"role", "user"}, {"content", QString::fromUtf8(QJsonDocument(QJsonObject{{"items", items}}).toJson(QJsonDocument::Compact))}}}}};
        for (int attempt = 0; attempt < 2; ++attempt) {
            const QJsonObject r = post(url + QStringLiteral("/api/chat"), body, 600000, error);
            if (r.isEmpty()) return {};
            const QString content = r.value(QStringLiteral("message")).toObject().value(QStringLiteral("content")).toString();
            const QJsonArray out = QJsonDocument::fromJson(content.toUtf8()).object().value(QStringLiteral("items")).toArray();
            if (out.size() == texts.size()) {
                QStringList result;
                for (const auto& v : out) result << v.toString();
                return result;
            }
        }
        if (error) *error = QCoreApplication::translate("Translate", "The AI did not answer with a translation of every paragraph.");
        return {};
    };
}

namespace {

// Where to find a paragraph again after other paragraphs were changed (their objects are
// renumbered): points on its words, and its text.
struct Spot {
    QVector<QPointF> points;
    QString text;
    textedit::Paragraph para;  // as found before any change
    double room = 0, roomHeight = 0;  // the free space around it, for a longer translation
    double size = 12;
};

// The paragraphs of a page, top to bottom.
QVector<Spot> spotsOf(PdfDocument& doc, int page) {
    QVector<QPair<QRectF, int>> objs;  // view rect, object index
    QVector<QRectF> boxes;             // drawn frames (a table's cells, a box around text)
    {
        YERIA_PDFIUM_LOCK;
        auto core = doc.core();
        FPDF_PAGE p = core->page(page);
        FPDF_TEXTPAGE tp = core->textPage(page);
        if (!p || !tp) return {};
        const PageGeom g = core->geom(page);
        const int n = FPDFPage_CountObjects(p);
        for (int i = 0; i < n; ++i) {
            FPDF_PAGEOBJECT o = FPDFPage_GetObject(p, i);
            float l, b, r, t;
            if (FPDFPageObj_GetType(o) == FPDF_PAGEOBJ_PATH && FPDFPageObj_GetBounds(o, &l, &b, &r, &t)) {
                const QRectF v = g.toView(QRectF(QPointF(l, b), QPointF(r, t)).normalized());
                if (v.width() > 20 && v.height() > 10) boxes << v;
                continue;
            }
            if (FPDFPageObj_GetType(o) != FPDF_PAGEOBJ_TEXT || FPDFTextObj_GetTextRenderMode(o) == FPDF_TEXTRENDERMODE_INVISIBLE) continue;
            if (!FPDFPageObj_GetBounds(o, &l, &b, &r, &t)) continue;
            if (FPDFTextObj_GetText(o, tp, nullptr, 0) <= 2) continue;
            objs.push_back({g.toView(QRectF(QPointF(l, b), QPointF(r, t)).normalized()), i});
        }
    }
    std::sort(objs.begin(), objs.end(), [](const auto& a, const auto& b) {
        return std::abs(a.first.top() - b.first.top()) > 2 ? a.first.top() < b.first.top() : a.first.right() > b.first.right();
    });
    QSet<int> taken;
    QVector<Spot> out;
    for (const auto& [rect, index] : objs) {
        if (taken.contains(index)) continue;
        const textedit::Paragraph para = textedit::paragraphAt(doc, page, rect.center());
        if (!para.valid()) {
            taken.insert(index);
            continue;
        }
        bool fresh = true;
        for (const auto& l : para.lines)
            for (int o : l.objects) fresh = fresh && !taken.contains(o);
        for (const auto& l : para.lines)
            for (int o : l.objects) taken.insert(o);
        taken.insert(index);
        if (!fresh || para.text.trimmed().isEmpty()) continue;
        // only words: a number, a date or a code alone stays as it is
        if (std::none_of(para.text.cbegin(), para.text.cend(), [](QChar c) { return c.isLetter(); })) continue;
        Spot s;
        s.text = para.text;
        s.para = para;
        {
            // free space: to the nearest other words on its line(s) on the side it grows to, and
            // down to the words under it (or the page's margins)
            QSet<int> own;
            for (const auto& l : para.lines)
                for (int o : l.objects) own.insert(o);
            const QRectF r = para.viewRect;
            const QSizeF pageSize = doc.core()->geom(page).viewSize();
            const double margin = 18, gap = para.lines.first().fontSize * 0.6;
            double leftWall = margin, rightWall = pageSize.width() - margin, floor = pageSize.height() - margin;
            for (const auto& [orect, oi] : objs) {
                if (own.contains(oi)) continue;
                const bool sameBand = orect.bottom() > r.top() + 1 && orect.top() < r.bottom() - 1;
                if (sameBand && orect.right() <= r.left() + 1) leftWall = std::max(leftWall, orect.right() + gap);
                if (sameBand && orect.left() >= r.right() - 1) rightWall = std::min(rightWall, orect.left() - gap);
                const bool below = orect.top() >= r.bottom() - 1 && orect.right() > r.left() - 40 && orect.left() < r.right() + 40;
                if (below) floor = std::min(floor, orect.top() - 2);
            }
            // the smallest frame around it: the translation stays inside
            QRectF frame;
            for (const QRectF& bx : boxes)
                if (bx.adjusted(-1, -1, 1, 1).contains(r) && (frame.isNull() || bx.width() * bx.height() < frame.width() * frame.height())) frame = bx;
            if (!frame.isNull()) {
                leftWall = std::max(leftWall, frame.left() + gap * 0.5);
                rightWall = std::min(rightWall, frame.right() - gap * 0.5);
                floor = std::min(floor, frame.bottom() - 2);
            }
            const bool anchorRight = para.lines.size() > 1 ? para.alignRight : para.rtl;
            s.room = para.centered ? 2 * std::min(r.center().x() - leftWall, rightWall - r.center().x())
                     : anchorRight ? r.right() - leftWall
                                   : rightWall - r.left();
            // under all of the room it may take, not only under its own words
            const double from = para.centered ? r.center().x() - s.room / 2 : anchorRight ? r.right() - s.room : r.left();
            for (const auto& [orect, oi] : objs)
                if (!own.contains(oi) && orect.top() >= r.bottom() - 1 && orect.right() > from && orect.left() < from + s.room)
                    floor = std::min(floor, orect.top() - 2);
            s.roomHeight = floor - r.top();
            s.size = para.lines.first().fontSize;
        }
        for (const auto& l : para.lines) {
            for (const QRectF& w : l.wordRects) s.points << doc.core()->geom(page).toView(w).center();
            s.points << l.viewRect.center();
        }
        out << s;
    }
    return out;
}

}  // namespace

QVector<ParagraphInfo> paragraphs(PdfDocument& doc, int onlyPage) {
    QVector<ParagraphInfo> out;
    const int first = onlyPage >= 0 ? onlyPage : 0, last = onlyPage >= 0 ? onlyPage : doc.pageCount() - 1;
    for (int p = first; p <= last; ++p)
        for (const Spot& s : spotsOf(doc, p)) {
            ParagraphInfo i;
            i.page = p;
            i.text = s.text;
            // letters of about half the size wide (the smallest a translation is set in is half the size)
            i.lettersPerLine = int(std::max(s.room, s.para.viewRect.width()) / (s.size * 0.5));
            i.lines = std::max(int(s.para.lines.size()), int(std::max(s.roomHeight, s.para.viewRect.height()) / (s.size * 1.2)));
            out << i;
        }
    return out;
}

Translator fromTable(const QHash<QString, QString>& table) {
    return [table](const QStringList& texts, QString*) {
        QStringList out;
        for (const QString& t : texts) {
            QString v = table.value(t);
            if (v.isEmpty()) v = table.value(t.simplified());  // (lines joined differently)
            out << (v.isEmpty() ? t : v);
        }
        return out;
    };
}

int translateDocument(PdfDocument& doc, const Translator& translator, const Options& opt, QString* error,
                      const std::function<bool(int, int)>& progress) {
    const int first = opt.onlyPage >= 0 ? opt.onlyPage : 0;
    const int last = opt.onlyPage >= 0 ? opt.onlyPage : doc.pageCount() - 1;
    QVector<QVector<Spot>> pages;
    int total = 0;
    for (int p = first; p <= last; ++p) {
        pages << spotsOf(doc, p);
        total += int(pages.last().size());
    }
    int done = 0, changed = 0;
    doc.beginUndoGroup(QCoreApplication::translate("Translate", "Translate document"));
    for (int pi = 0; pi < pages.size(); ++pi) {
        const int page = first + pi;
        const QVector<Spot>& spots = pages[pi];
        QVector<int> oldObjects;
        // the paragraphs of a page go to the AI together (their context helps), a few dozen at a time
        for (int from = 0; from < spots.size(); from += 30) {
            if (progress && !progress(done, total)) {
                doc.endUndoGroup();
                return changed;
            }
            QStringList texts;
            for (int i = from; i < std::min(int(spots.size()), from + 30); ++i) texts << spots[i].text;
            const QStringList tr = translator(texts, error);
            if (tr.size() != texts.size()) {
                doc.endUndoGroup();
                return -1;
            }
            for (int k = 0; k < texts.size(); ++k, ++done) {
                const Spot& s = spots[from + k];
                const QString t = tr[k].trimmed();
                if (t.isEmpty() || t == s.text) continue;
                // the paragraph as found before anything changed: the new text is added after all the
                // page's objects, so the old ones keep their numbers until they are removed together
                const textedit::Paragraph& para = s.para;
                textedit::ParagraphFormat f = textedit::formatOf(para);
                f.runs.clear();
                f.direction = opt.rightToLeft ? 2 : 1;
                f.fit = true;
                f.room = s.room;
                f.keepOld = true;
                f.inkScale = 1;  // another script: its letters are not measured against the Hebrew ones
                f.roomHeight = s.roomHeight;
                f.align = para.centered ? Qt::AlignHCenter : para.alignRight ? Qt::AlignRight : Qt::AlignLeft;
                if (textedit::replaceParagraph(doc, para, t, f) != textedit::EditResult::Failed) {
                    ++changed;
                    for (const auto& l : para.lines) oldObjects += l.objects + l.underlines;
                }
            }
        }
        // the translated paragraphs' old text goes, all at once
        if (!oldObjects.isEmpty()) {
            YERIA_PDFIUM_LOCK;
            auto core = doc.core();
            FPDF_PAGE p = core->page(page);
            std::sort(oldObjects.begin(), oldObjects.end(), std::greater<int>());
            oldObjects.erase(std::unique(oldObjects.begin(), oldObjects.end()), oldObjects.end());
            for (int i : oldObjects) {
                FPDF_PAGEOBJECT o = FPDFPage_GetObject(p, i);
                if (o && FPDFPage_RemoveObject(p, o)) FPDFPageObj_Destroy(o);
            }
            FPDFPage_GenerateContent(p);
            core->closePage(page);
            doc.notifyPageChanged(page);
        }
    }
    doc.endUndoGroup();
    if (progress) progress(total, total);
    return changed;
}

}  // namespace yeria::translate
