// Yeria - PDFium global state and helpers.
// PDFium is not thread safe: every call into it must hold pdfiumMutex().
#pragma once

#include <QByteArray>
#include <QRecursiveMutex>
#include <QString>
#include <QVector>

#include <fpdfview.h>

namespace yeria {

QRecursiveMutex& pdfiumMutex();
void initPdfium();
void shutdownPdfium();

#define YERIA_PDFIUM_LOCK QMutexLocker<QRecursiveMutex> pdfiumLockGuard_(&::yeria::pdfiumMutex())

// FPDF_WIDESTRING helpers (UTF-16LE, NUL terminated)
inline FPDF_WIDESTRING wide(const QString& s) { return reinterpret_cast<FPDF_WIDESTRING>(s.utf16()); }
QString fromUtf16Buffer(const QVector<unsigned short>& buf);
// PDFium gives the letters of a Hebrew line in reverse, and with them the two halves of a letter that
// is written with two (mathematical letters: 𝑅): puts the halves in order again.
void mendPairs(QString& s);

// Read a PDFium "size query then fill" UTF-16 string API.
template <typename F>
QString readWideString(F&& fn) {
    unsigned long len = fn(nullptr, 0);
    if (len <= 2) return {};
    QVector<unsigned short> buf(int(len / 2 + 1), 0);
    fn(buf.data(), len);
    return fromUtf16Buffer(buf);
}

QString lastErrorString();

}  // namespace yeria
