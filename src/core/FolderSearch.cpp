#include "core/FolderSearch.h"

#include "core/Convert.h"
#include "core/Layout.h"
#include "core/PdfDocument.h"

#include <QCollator>
#include <QDirIterator>
#include <QFileInfo>

#include <algorithm>

namespace yeria::foldersearch {

QStringList searchableSuffixes(const Options& opt) {
    QStringList s{QStringLiteral("pdf")};
    if (opt.officeFiles) s << QStringLiteral("docx") << QStringLiteral("xlsx") << QStringLiteral("pptx") << QStringLiteral("txt") << QStringLiteral("md")
                           << QStringLiteral("csv");
    return s;
}

QStringList files(const QString& folder, const Options& opt, const std::function<bool()>& cancelled) {
    QStringList filters;
    for (const QString& s : searchableSuffixes(opt)) filters << QStringLiteral("*.") + s;
    QStringList out;
    QDirIterator it(folder, filters, QDir::Files | QDir::Readable, opt.subfolders ? QDirIterator::Subdirectories : QDirIterator::NoIteratorFlags);
    while (it.hasNext()) {
        const QString f = it.next();
        // Office's lock files (~$name.docx) are not documents
        if (it.fileName().startsWith(QLatin1String("~$"))) continue;
        out << f;
        if (out.size() >= 50000 || (cancelled && out.size() % 64 == 0 && cancelled())) break;
    }
    QCollator col;
    col.setNumericMode(true);
    col.setCaseSensitivity(Qt::CaseInsensitive);
    std::sort(out.begin(), out.end(), [&](const QString& a, const QString& b) {
        const QString da = QFileInfo(a).path(), db = QFileInfo(b).path();
        if (da != db) return col.compare(da, db) < 0;
        return col.compare(QFileInfo(a).fileName(), QFileInfo(b).fileName()) < 0;
    });
    return out;
}

namespace {

// The match with about `side` characters on each side, cut at spaces.
Hit makeHit(const QString& text, int at, int len, int page) {
    const int side = 60;
    int from = std::max(0, at - side), to = std::min(int(text.size()), at + len + side);
    if (from > 0) {
        const int sp = text.indexOf(' ', from);
        if (sp >= 0 && sp < at) from = sp + 1;
    }
    if (to < text.size()) {
        const int sp = text.lastIndexOf(' ', to);
        if (sp > at + len) to = sp;
    }
    Hit h;
    h.page = page;
    QString before = text.mid(from, at - from), match = text.mid(at, len), after = text.mid(at + len, to - at - len);
    for (QString* s : {&before, &match, &after}) {
        s->replace(QLatin1Char('\r'), QLatin1Char(' '));
        s->replace(QLatin1Char('\n'), QLatin1Char(' '));
    }
    before = before.simplified() + (before.endsWith(' ') ? QStringLiteral(" ") : QString());
    if (from > 0) before.prepend(QStringLiteral("..."));
    h.context = before + match + after.simplified().prepend(after.startsWith(' ') ? QStringLiteral(" ") : QString());
    if (to < text.size()) h.context += QStringLiteral("...");
    h.at = int(before.size());
    h.length = int(match.size());
    return h;
}

bool wordAt(const QString& text, int at, int len) {
    const bool startOk = at == 0 || !text[at - 1].isLetterOrNumber();
    const bool endOk = at + len >= text.size() || !text[at + len].isLetterOrNumber();
    return startOk && endOk;
}

}  // namespace

FileResult searchFile(const QString& path, const QString& query, const Options& opt, int maxHits) {
    FileResult r;
    r.path = path;
    if (query.trimmed().isEmpty()) return r;
    if (QFileInfo(path).suffix().compare(QLatin1String("pdf"), Qt::CaseInsensitive) == 0) {
        PdfDocument::OpenStatus st;
        auto doc = PdfDocument::open(path, {}, &st);
        if (!doc) {
            r.status = st == PdfDocument::OpenStatus::PasswordRequired ? FileResult::Status::Locked : FileResult::Status::Failed;
            return r;
        }
        bool anyText = false;
        for (int p = 0; p < doc->pageCount(); ++p) {
            if (doc->charCount(p) > 0) anyText = true;
            const QVector<SearchHit> hits = doc->search(query, opt.matchCase, opt.wholeWord, p);
            if (!hits.isEmpty()) {
                const QString text = doc->pageText(p);
                // the context comes from the line in reading order (the order of the text inside
                // the file can be backwards for Hebrew)
                const QVector<layout::Line> lines = layout::pageLines(*doc, p);
                const Qt::CaseSensitivity cs = opt.matchCase ? Qt::CaseSensitive : Qt::CaseInsensitive;
                for (const SearchHit& h : hits) {
                    if (r.hits.size() >= maxHits) {
                        r.truncated = true;
                        break;
                    }
                    bool done = false;
                    if (!h.rects.isEmpty()) {
                        const QPointF c = h.rects.first().center();
                        for (int li = 0; li < lines.size() && !done; ++li) {
                            if (!lines[li].rect.adjusted(-1, -2, 1, 2).contains(c)) continue;
                            QString ctx = lines[li].text;
                            int at = ctx.indexOf(query, 0, cs);
                            if (at < 0) break;
                            // short lines get their neighbours, so there is something to read
                            if (ctx.size() < 60 && li > 0) {
                                ctx.prepend(lines[li - 1].text + ' ');
                                at += lines[li - 1].text.size() + 1;
                            }
                            if (ctx.size() < 90 && li + 1 < lines.size()) ctx += ' ' + lines[li + 1].text;
                            r.hits.push_back(makeHit(ctx, at, int(query.size()), p));
                            done = true;
                        }
                    }
                    if (!done && h.charIndex < 0) {
                        if (!h.line.isEmpty()) r.hits.push_back(makeHit(h.line, 0, int(std::min(h.line.size(), query.size())), p));
                        continue;
                    }
                    if (!done)
                        r.hits.push_back(makeHit(text, std::clamp(h.charIndex, 0, int(text.size())), std::min(h.charCount, int(text.size()) - h.charIndex), p));
                }
            }
            if (r.truncated) break;
            if (doc->pageCount() > 32) doc->core()->closePage(p);
        }
        if (!anyText) r.status = FileResult::Status::NoText;
        return r;
    }
    QString err;
    const QString text = convert::toMarkdown(path, &err);
    if (text.isEmpty()) {
        r.status = err.isEmpty() ? FileResult::Status::NoText : FileResult::Status::Failed;
        return r;
    }
    const Qt::CaseSensitivity cs = opt.matchCase ? Qt::CaseSensitive : Qt::CaseInsensitive;
    for (int at = text.indexOf(query, 0, cs); at >= 0; at = text.indexOf(query, at + 1, cs)) {
        if (opt.wholeWord && !wordAt(text, at, int(query.size()))) continue;
        if (r.hits.size() >= maxHits) {
            r.truncated = true;
            break;
        }
        r.hits.push_back(makeHit(text, at, int(query.size()), -1));
    }
    return r;
}

}  // namespace yeria::foldersearch
