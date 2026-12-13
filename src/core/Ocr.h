// Yeria - OCR. Two engines:
//  * Tesseract (bundled, tags "tess:heb+eng") with the language files in <app>/tessdata
//  * the built-in Windows OCR engine (Windows.Media.Ocr, BCP-47 tags such as "en-US")
#pragma once

#include <QImage>
#include <QList>
#include <QRectF>
#include <QString>
#include <QStringList>
#include <QVector>

#include <functional>

namespace yeria {
class PdfDocument;

struct OcrWord {
    QString text;
    QRectF rect;  // image pixel coordinates
};

struct OcrLine {
    QString text;
    QVector<OcrWord> words;
};

struct OcrLanguage {
    QString tag;          // BCP-47, e.g. "he", "en-US"
    QString displayName;
};

QVector<OcrLanguage> ocrLanguages();
QString defaultOcrLanguage();  // bundled Hebrew+English when available; empty = Windows default
// Must not be called from the GUI thread (blocks on WinRT async calls).
QVector<OcrLine> ocrImage(const QImage& image, const QString& languageTag, QString* error);

// Adds an invisible, searchable text layer to the pages (keeps their look).
// progress(done,total) returns false to cancel. Runs PDF edits on the calling thread.
bool ocrDocument(PdfDocument& doc, const QList<int>& pages, const QString& languageTag, int dpi,
                 const std::function<bool(int, int)>& progress, QString* error, int* wordsAdded = nullptr);

}  // namespace yeria
