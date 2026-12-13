#include "core/Pdfium.h"

#include <QCoreApplication>

namespace yeria {

QRecursiveMutex& pdfiumMutex() {
    static QRecursiveMutex m;
    return m;
}

static bool g_initialized = false;

void initPdfium() {
    YERIA_PDFIUM_LOCK;
    if (g_initialized) return;
    FPDF_LIBRARY_CONFIG cfg{};
    cfg.version = 2;
    cfg.m_pUserFontPaths = nullptr;
    cfg.m_pIsolate = nullptr;
    cfg.m_v8EmbedderSlot = 0;
    FPDF_InitLibraryWithConfig(&cfg);
    g_initialized = true;
}

void shutdownPdfium() {
    YERIA_PDFIUM_LOCK;
    if (!g_initialized) return;
    FPDF_DestroyLibrary();
    g_initialized = false;
}

QString fromUtf16Buffer(const QVector<unsigned short>& buf) {
    int n = 0;
    while (n < buf.size() && buf[n] != 0) ++n;
    return QString::fromUtf16(reinterpret_cast<const char16_t*>(buf.constData()), n);
}

QString lastErrorString() {
    switch (FPDF_GetLastError()) {
    case FPDF_ERR_SUCCESS: return QCoreApplication::translate("Pdfium", "No error");
    case FPDF_ERR_FILE: return QCoreApplication::translate("Pdfium", "File not found or could not be opened");
    case FPDF_ERR_FORMAT: return QCoreApplication::translate("Pdfium", "File is not a PDF or is damaged");
    case FPDF_ERR_PASSWORD: return QCoreApplication::translate("Pdfium", "Incorrect password");
    case FPDF_ERR_SECURITY: return QCoreApplication::translate("Pdfium", "Unsupported security scheme");
    case FPDF_ERR_PAGE: return QCoreApplication::translate("Pdfium", "Page not found or content error");
    default: return QCoreApplication::translate("Pdfium", "Unknown error");
    }
}

}  // namespace yeria
