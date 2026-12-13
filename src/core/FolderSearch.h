// Yeria - finding a word in all the documents of a folder, without opening them in tabs.
// PDF files are searched page by page; Word, Excel, PowerPoint and text files through their text.
#pragma once

#include <QString>
#include <QStringList>
#include <QVector>

#include <functional>

namespace yeria::foldersearch {

struct Options {
    bool subfolders = true;
    bool matchCase = false;
    bool wholeWord = false;
    bool officeFiles = true;  // also Word, Excel, PowerPoint and text files
};

struct Hit {
    int page = -1;    // 0-based; -1 for files without pages
    QString context;  // the words around the match
    int at = 0, length = 0;  // the match inside `context`
};

struct FileResult {
    enum class Status { Ok, NoText, Locked, Failed };
    QString path;
    Status status = Status::Ok;
    QVector<Hit> hits;
    bool truncated = false;  // more matches than were kept
};

QStringList searchableSuffixes(const Options& opt);  // without dots
// Files to search, sorted by folder and name. `cancelled` is polled while listing.
QStringList files(const QString& folder, const Options& opt, const std::function<bool()>& cancelled = {});
FileResult searchFile(const QString& path, const QString& query, const Options& opt, int maxHits = 300);

}  // namespace yeria::foldersearch
