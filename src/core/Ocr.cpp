#include "core/Ocr.h"

#include "core/PdfDocument.h"
#include "core/Pdfium.h"
#include "core/TrueType.h"

#include <QCoreApplication>
#include <QFile>
#include <QRegularExpression>
#include <QTextBoundaryFinder>
#include <QFuture>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <fpdf_edit.h>

#ifdef YERIA_HAVE_TESSERACT
#include <QDir>
#include <QFileInfo>
#include <tesseract/baseapi.h>
#include <tesseract/resultiterator.h>
#endif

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

static QString tr(const char* s) { return QCoreApplication::translate("yeria", s); }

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

#ifdef YERIA_HAVE_TESSERACT
// ---------------------------------------------------------------- Tesseract (bundled)
static QString tessDataDir() {
    const QString app = QCoreApplication::applicationDirPath();
    QStringList candidates{app + "/tessdata", app + "/../tessdata"};
    // YERIA_TESSDATA lets users point at other models (e.g. tessdata_best or more languages)
    const QString env = qEnvironmentVariable("YERIA_TESSDATA");
    if (!env.isEmpty()) candidates.prepend(env);
    candidates << app + "/../../third_party/tessdata";  // running from the build folder
    for (const QString& c : candidates) {
        if (QFileInfo(c + "/eng.traineddata").exists()) return QDir(c).absolutePath();
    }
    return {};
}

static QString tessLangName(const QString& code) {
    if (code == "heb") return QStringLiteral("עברית");  // Hebrew
    if (code == "eng") return QStringLiteral("English");
    if (code == "rus") return QStringLiteral("Русский");  // Russian
    if (code == "ara") return QStringLiteral("العربية");
    return code;
}

static QVector<OcrLanguage> tessLanguages() {
    QVector<OcrLanguage> out;
    const QString dir = tessDataDir();
    if (dir.isEmpty()) return out;
    QStringList codes;
    for (const QFileInfo& fi : QDir(dir).entryInfoList({"*.traineddata"}, QDir::Files, QDir::Name)) {
        const QString c = fi.completeBaseName();
        if (c != "osd" && c != "equ") codes << c;
    }
    auto label = [](const QStringList& cs) {
        QStringList n;
        for (const QString& c : cs) n << tessLangName(c);
        return n.join(" + ");
    };
    // useful combinations first: mixed Hebrew/English documents are the common case
    if (codes.contains("heb") && codes.contains("eng")) out.push_back({"tess:heb+eng", label({"heb", "eng"})});
    if (codes.contains("rus") && codes.contains("eng")) out.push_back({"tess:rus+eng", label({"rus", "eng"})});
    for (const QString& c : codes) out.push_back({"tess:" + c, tessLangName(c)});
    return out;
}

static QVector<OcrLine> ocrImageTesseract(const QImage& src, const QString& langs, QString* error) {
    QVector<OcrLine> out;
    const QString dir = tessDataDir();
    if (dir.isEmpty()) {
        if (error) *error = tr("The OCR language files (tessdata) are missing.");
        return out;
    }
    tesseract::TessBaseAPI api;
    // debug_file keeps Tesseract's diagnostics out of stdout (the MCP server speaks JSON there)
    std::vector<std::string> vars{"debug_file"}, vals{"NUL"};
    if (api.Init(QDir::toNativeSeparators(dir).toUtf8().constData(), langs.toUtf8().constData(), tesseract::OEM_LSTM_ONLY,
                 nullptr, 0, &vars, &vals, false) != 0) {
        if (error) *error = tr("Cannot load OCR language \"%1\".").arg(langs);
        return out;
    }
    api.SetPageSegMode(tesseract::PSM_AUTO);
    QImage img = src.convertToFormat(QImage::Format_RGB888);
    api.SetImage(img.constBits(), img.width(), img.height(), 3, int(img.bytesPerLine()));
    api.SetSourceResolution(300);
    if (api.Recognize(nullptr) != 0) {
        if (error) *error = tr("Text recognition failed.");
        return out;
    }
    std::unique_ptr<tesseract::ResultIterator> it(api.GetIterator());
    if (!it) return out;
    OcrLine line;
    auto flush = [&]() {
        if (line.words.isEmpty()) return;
        QStringList t;
        for (const auto& w : line.words) t << w.text;
        line.text = t.join(' ');
        out.push_back(std::move(line));
        line = OcrLine();
    };
    do {
        if (it->Empty(tesseract::RIL_WORD)) continue;
        if (it->IsAtBeginningOf(tesseract::RIL_TEXTLINE)) flush();
        std::unique_ptr<char[]> txt(it->GetUTF8Text(tesseract::RIL_WORD));
        if (!txt) continue;
        if (it->Confidence(tesseract::RIL_WORD) < 20.0f) continue;  // noise from pictures / lines
        int x1, y1, x2, y2;
        if (!it->BoundingBox(tesseract::RIL_WORD, &x1, &y1, &x2, &y2)) continue;
        const QString w = QString::fromUtf8(txt.get()).trimmed();
        if (w.isEmpty()) continue;
        line.words.push_back({w, QRectF(x1, y1, x2 - x1, y2 - y1)});
    } while (it->Next(tesseract::RIL_WORD));
    flush();
    api.End();
    return out;
}
#endif

QVector<OcrLanguage> ocrLanguages() {
    QVector<OcrLanguage> out;
#ifdef YERIA_HAVE_TESSERACT
    out = tessLanguages();
#endif
    out += inMta([]() {
        QVector<OcrLanguage> win;
        try {
            for (auto const& lang : OcrEngine::AvailableRecognizerLanguages())
                win.push_back({hs(lang.LanguageTag()), hs(lang.NativeName()) + QStringLiteral(" (Windows)")});
        } catch (...) {
        }
        return win;
    });
    return out;
}

QString defaultOcrLanguage() {
#ifdef YERIA_HAVE_TESSERACT
    const auto t = tessLanguages();
    if (!t.isEmpty()) return t.first().tag;
#endif
    return {};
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

QVector<OcrLine> ocrImage(const QImage& image, const QString& tagIn, QString* error) {
    const QString tag = tagIn.isEmpty() ? defaultOcrLanguage() : tagIn;
#ifdef YERIA_HAVE_TESSERACT
    if (tag.startsWith("tess:")) {
        QString e;
        auto r = ocrImageTesseract(image, tag.mid(5), &e);
        if (error) *error = e;
        return r;
    }
#endif
    QString err;
    auto res = inMta([&]() { return ocrImageMta(image, tag, &err); });
    if (error) *error = err;
    return res;
}

// PDF text is drawn glyph by glyph left to right, and text extraction applies the bidi
// algorithm to that visual order. A right-to-left word must therefore be stored reversed
// (by grapheme cluster, so Hebrew points and Arabic marks stay on their letter).
static QString toVisualOrder(const QString& wordIn) {
    // drop bidi control marks (LRM/RLM/embeddings/isolates) - they carry no text and
    // Tesseract adds them around words in right-to-left lines
    QString word;
    for (const QChar c : wordIn) {
        const ushort u = c.unicode();
        if (u == 0x200E || u == 0x200F || u == 0x061C || (u >= 0x202A && u <= 0x202E) || (u >= 0x2066 && u <= 0x2069)) continue;
        word += c;
    }
    bool rtl = false;
    for (const QChar c : word) {
        const auto d = c.direction();
        if (d == QChar::DirR || d == QChar::DirAL) {
            rtl = true;
            break;
        }
    }
    if (!rtl) return word;
    QStringList clusters;
    QTextBoundaryFinder bf(QTextBoundaryFinder::Grapheme, word);
    int start = 0;
    while (bf.toNextBoundary() != -1) {
        clusters << word.mid(start, bf.position() - start);
        start = bf.position();
    }
    QString out;
    for (auto it = clusters.crbegin(); it != clusters.crend(); ++it) {
        QString g = *it;
        // mirror paired punctuation when it changes side
        if (g == "(") g = ")";
        else if (g == ")") g = "(";
        else if (g == "[") g = "]";
        else if (g == "]") g = "[";
        out += g;
    }
    // numbers and English words inside a Hebrew word ("\u05EA\u05E9\u05E2\"\u05D1-2012") are drawn from the left like anywhere else
    static const QRegularExpression ltr(QStringLiteral("[0-9A-Za-z]+(?:[.,/:][0-9A-Za-z]+)*"));
    for (auto it = ltr.globalMatch(out); it.hasNext();) {
        const auto m = it.next();
        QString run = m.captured();
        std::reverse(run.begin(), run.end());
        out.replace(m.capturedStart(), run.size(), run);
    }
    return out;
}

static QByteArray loadUnicodeFont() {
    const char* candidates[] = {"C:/Windows/Fonts/arial.ttf", "C:/Windows/Fonts/segoeui.ttf", "C:/Windows/Fonts/tahoma.ttf"};
    for (const char* c : candidates) {
        QFile f(QString::fromLatin1(c));
        if (!f.open(QIODevice::ReadOnly)) continue;
        const QByteArray data = f.readAll();
        if (const ttf::Font font = ttf::parse(data); !font.valid || font.right != FontRight::Forbidden) return data;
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
                FPDFText_SetText(t, wide(toVisualOrder(w.text)));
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
