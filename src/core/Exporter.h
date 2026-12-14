// Yeria - export pages / text / images.
#pragma once

#include <QList>
#include <QString>
#include <QStringList>

#include <functional>

namespace yeria {
class PdfDocument;

using ProgressFn = std::function<bool(int done, int total)>;  // return false to cancel

// Renders pages to image files. format: "png", "jpg", "tiff", "bmp", "webp". Returns written files.
QStringList exportPagesAsImages(const PdfDocument& doc, const QList<int>& pages, const QString& dir,
                                const QString& baseName, const QString& format, int dpi, int jpegQuality = 90,
                                const ProgressFn& progress = {});

// Plain UTF-8 text with a form-feed between pages.
bool exportText(const PdfDocument& doc, const QString& path, const QList<int>& pages = {});

// Simple HTML (text per page, right-to-left aware).
bool exportHtml(const PdfDocument& doc, const QString& path);

// Extracts embedded raster images. Returns written files.
QStringList extractImages(const PdfDocument& doc, const QString& dir, const QString& baseName, const ProgressFn& progress = {});

// Splits into multiple files. mode: every N pages. Returns written files.
QStringList splitEvery(const PdfDocument& doc, int n, const QString& dir, const QString& baseName);
// Splits by explicit ranges (each list -> one file).
QStringList splitRanges(const PdfDocument& doc, const QList<QList<int>>& ranges, const QString& dir, const QString& baseName);
// Splits at top-level bookmarks.
QStringList splitByBookmarks(const PdfDocument& doc, const QString& dir, const QString& baseName);
// Files of at most maxBytes each (for e-mail limits), keeping pages in order. A single page that is
// bigger by itself gets a file of its own; *oversized counts those.
QStringList splitBySize(const PdfDocument& doc, qint64 maxBytes, const QString& dir, const QString& baseName, int* oversized = nullptr);

}  // namespace yeria
