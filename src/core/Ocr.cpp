#include "core/Ocr.h"

#include "core/PdfDocument.h"
#include "core/Pdfium.h"

#include <QCoreApplication>
#include <QFile>
#include <QFuture>
#include <QtConcurrent/QtConcurrentRun>

#include <fpdf_edit.h>

#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Globalization.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Media.Ocr.h>
#include <winrt/Windows.Storage.Streams.h>

namespace yeria {

using namespace winrt;
using namespace winrt::Windows::Media::Ocr;
using namespace winrt::Windows::Graphics::Imaging;

static QString tr(const char* s) { return QCoreApplication::translate("Ocr", s); }

namespace {
// Runs fn on a worker thread with an MTA apartment (WinRT .get() is not allowed on STA threads).
template <typename F>
auto inMta(F&& fn) -> decltype(fn()) {
    QFuture<decltype(fn())> f = QtConcurrent::run([fn = std::forward<F>(fn)]() {
        try {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
        } catch (...) {
        }
        return fn();
    });
    f.waitForFinished();
    return f.result();
}

QString hs(const winrt::hstring& h) { return QString::fromWCharArray(h.c_str(), int(h.size())); }
}  // namespace

QVector<OcrLanguage> ocrLanguages() {
    return inMta([]() {
        QVector<OcrLanguage> out;
        try {
            for (auto const& lang : OcrEngine::AvailableRecognizerLanguages())
                out.push_back({hs(lang.LanguageTag()), hs(lang.NativeName())});
        } catch (...) {
        }
        return out;
    });
}

static QVector<OcrLine> ocrImageMta(const QImage& src, const QString& tag, QString* error) {
    QVector<OcrLine> out;
    try {
        OcrEngine engine{nullptr};
        if (!tag.isEmpty()) {
            winrt::Windows::Globalization::Language lang(winrt::hstring(tag.toStdWString()));
            if (OcrEngine::IsLanguageSupported(lang)) engine = OcrEngine::TryCreateFromLanguage(lang);
        }
        if (!engine) engine = OcrEngine::TryCreateFromUserProfileLanguages();
        if (!engine) {
            if (error) *error = tr("No OCR language is installed in Windows. Add a language pack (Settings > Time & language > Language) with the Optical character recognition feature.");
            return out;
        }
        QImage img = src.convertToFormat(QImage::Format_ARGB32_Premultiplied);
        double k = 1.0;
        const int maxDim = int(OcrEngine::MaxImageDimension());
        if (img.width() > maxDim || img.height() > maxDim) {
            k = double(maxDim) / std::max(img.width(), img.height());
            img = img.scaled(int(img.width() * k), int(img.height() * k), Qt::KeepAspectRatio, Qt::SmoothTransformation);
        }
        const uint32_t size = uint32_t(img.sizeInBytes());
        winrt::Windows::Storage::Streams::Buffer buf(size);
        std::memcpy(buf.data(), img.constBits(), size);
        buf.Length(size);
        SoftwareBitmap bmp = SoftwareBitmap::CreateCopyFromBuffer(buf, BitmapPixelFormat::Bgra8, img.width(), img.height(),
                                                                  BitmapAlphaMode::Premultiplied);
        OcrResult res = engine.RecognizeAsync(bmp).get();
        for (auto const& line : res.Lines()) {
            OcrLine l;
            l.text = hs(line.Text());
            for (auto const& w : line.Words()) {
                auto r = w.BoundingRect();
                l.words.push_back({hs(w.Text()), QRectF(r.X / k, r.Y / k, r.Width / k, r.Height / k)});
            }
            out.push_back(std::move(l));
        }
    } catch (const winrt::hresult_error& e) {
        if (error) *error = hs(e.message());
    } catch (const std::exception& e) {
        if (error) *error = QString::fromUtf8(e.what());
    }
    return out;
}

QVector<OcrLine> ocrImage(const QImage& image, const QString& tag, QString* error) {
    QString err;
    auto res = inMta([&]() { return ocrImageMta(image, tag, &err); });
    if (error) *error = err;
    return res;
}

static QByteArray loadUnicodeFont() {
    const char* candidates[] = {"C:/Windows/Fonts/arial.ttf", "C:/Windows/Fonts/segoeui.ttf", "C:/Windows/Fonts/tahoma.ttf"};
    for (const char* c : candidates) {
        QFile f(QString::fromLatin1(c));
        if (f.open(QIODevice::ReadOnly)) return f.readAll();
    }
    return {};
}

bool ocrDocument(PdfDocument& doc, const QList<int>& pages, const QString& tag, int dpi,
                 const std::function<bool(int, int)>& progress, QString* error, int* wordsAdded) {
    QByteArray fontData = loadUnicodeFont();
    if (fontData.isEmpty()) {
        if (error) *error = tr("No suitable font found");
        return false;
    }
    doc.checkpoint(tr("Recognize text (OCR)"));
    const double scale = dpi / 72.0;
    int added = 0;
    FPDF_FONT font = nullptr;
    for (int i = 0; i < pages.size(); ++i) {
        if (progress && !progress(i, pages.size())) break;
        const int pg = pages[i];
        QImage img = doc.render(pg, scale, false);
        if (img.isNull()) continue;
        QString err;
        QVector<OcrLine> lines = ocrImage(img, tag, &err);
        if (!err.isEmpty() && lines.isEmpty()) {
            if (error) *error = err;
            if (i == 0) return false;
            continue;
        }
        YERIA_PDFIUM_LOCK;
        auto core = doc.core();
        if (!font) {
            font = FPDFText_LoadFont(core->doc, reinterpret_cast<const uint8_t*>(fontData.constData()), uint32_t(fontData.size()),
                                     FPDF_FONT_TRUETYPE, true);
            if (!font) {
                if (error) *error = tr("Cannot load font into the document");
                return false;
            }
        }
        FPDF_PAGE page = core->page(pg);
        if (!page) continue;
        PageGeom g = core->geom(pg);
        for (const OcrLine& line : lines) {
            for (const OcrWord& w : line.words) {
                if (w.text.trimmed().isEmpty()) continue;
                QRectF vr(w.rect.topLeft() / scale, w.rect.size() / scale);
                FPDF_PAGEOBJECT t = FPDFPageObj_CreateTextObj(core->doc, font, 10.0f);
                if (!t) continue;
                FPDFText_SetText(t, wide(w.text));
                FPDFTextObj_SetTextRenderMode(t, FPDF_TEXTRENDERMODE_INVISIBLE);
                float l, b, r, tp;
                if (!FPDFPageObj_GetBounds(t, &l, &b, &r, &tp) || r - l <= 0 || tp - b <= 0) {
                    FPDFPageObj_Destroy(t);
                    continue;
                }
                double m[6];
                g.stampMatrix(vr, m);
                FPDFPageObj_Transform(t, 1, 0, 0, 1, -l, -b);
                FPDFPageObj_Transform(t, vr.width() / (r - l), 0, 0, vr.height() / (tp - b), 0, 0);
                FPDFPageObj_Transform(t, m[0], m[1], m[2], m[3], m[4], m[5]);
                FPDFPage_InsertObject(page, t);
                ++added;
            }
        }
        FPDFPage_GenerateContent(page);
        core->closePage(pg);
        doc.notifyPageChanged(pg);
    }
    if (font) {
        YERIA_PDFIUM_LOCK;
        FPDFFont_Close(font);
    }
    if (progress) progress(pages.size(), pages.size());
    if (wordsAdded) *wordsAdded = added;
    return true;
}

}  // namespace yeria
