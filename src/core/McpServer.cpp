#include "core/PreSend.h"
#include "core/FormDetect.h"
#include "core/TextEdit.h"
#include "core/Translate.h"
#include "core/McpServer.h"

#include "core/Accessibility.h"
#include "core/Compare.h"
#include "core/Compose.h"
#include "core/Convert.h"
#include "core/FolderSearch.h"

#include "core/Exporter.h"
#include "core/Ocr.h"
#include "core/PdfA.h"
#include "core/PdfDocument.h"
#include "core/QpdfTools.h"
#include "core/Redactor.h"
#include "core/Signer.h"
#include "core/Tools.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QHash>
#include <QJsonDocument>
#include <QSaveFile>

#include <fpdf_annot.h>

#include <cstdio>
#include <functional>
#include <iostream>
#include <map>
#include <string>

#include <fcntl.h>
#include <io.h>
#include <windows.h>

namespace yeria {

namespace {

struct ToolError : std::runtime_error {
    using std::runtime_error::runtime_error;
    explicit ToolError(const QString& s) : std::runtime_error(s.toStdString()) {}
};

QJsonObject prop(const char* type, const char* desc) { return {{"type", type}, {"description", desc}}; }
QJsonObject arrProp(const char* itemType, const char* desc) {
    return {{"type", "array"}, {"items", QJsonObject{{"type", itemType}}}, {"description", desc}};
}

QJsonObject toolDef(const char* name, const char* title, const char* desc, const QJsonObject& props, const QStringList& required,
                    bool readOnly) {
    QJsonObject schema{{"type", "object"}, {"properties", props}};
    if (!required.isEmpty()) schema["required"] = QJsonArray::fromStringList(required);
    return {{"name", name},
            {"title", title},
            {"description", desc},
            {"inputSchema", schema},
            {"annotations", QJsonObject{{"readOnlyHint", readOnly}, {"destructiveHint", false}, {"openWorldHint", false}}}};
}

QJsonObject textResult(const QString& text, bool isError = false) {
    return {{"content", QJsonArray{QJsonObject{{"type", "text"}, {"text", text}}}}, {"isError", isError}};
}

QString str(const QJsonObject& a, const char* k, const QString& def = {}) {
    return a.contains(k) ? a.value(k).toVariant().toString() : def;
}

QStringList strList(const QJsonObject& a, const char* k) {
    QStringList out;
    QJsonValue v = a.value(k);
    if (v.isArray())
        for (const auto& x : v.toArray()) out << x.toVariant().toString();
    else if (v.isString())
        for (const QString& s : v.toString().split(QLatin1Char(';'), Qt::SkipEmptyParts)) out << s.trimmed();
    return out;
}

}  // namespace

// Where a path really leads: links and junctions anywhere on the way are followed. The end of the path
// may not exist yet (a file to be written).
static QString realPath(const QString& abs) {
    QString dir = abs, rest;
    for (;;) {
        HANDLE h = CreateFileW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(dir).utf16()), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            std::wstring buf(33000, L'\0');
            const DWORD n = GetFinalPathNameByHandleW(h, buf.data(), DWORD(buf.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
            CloseHandle(h);
            if (n == 0 || n >= buf.size()) return {};
            QString p = QString::fromWCharArray(buf.data(), int(n));
            if (p.startsWith(QLatin1String("\\\\?\\UNC\\"))) p = QStringLiteral("\\\\") + p.mid(8);
            else if (p.startsWith(QLatin1String("\\\\?\\"))) p = p.mid(4);
            return QDir::cleanPath(QDir::fromNativeSeparators(p) + rest);
        }
        // only a part that is not there yet may be left out; one that cannot be looked at may not
        const DWORD e = GetLastError();
        const qsizetype cut = dir.lastIndexOf('/');
        if ((e != ERROR_FILE_NOT_FOUND && e != ERROR_PATH_NOT_FOUND) || cut <= 0) return {};
        rest = dir.mid(cut) + rest;
        dir = dir.left(cut);
        if (dir.endsWith(':')) dir += '/';
    }
}

McpServer::McpServer() = default;

void McpServer::setAllowedRoots(const QStringList& roots) {
    m_roots.clear();
    for (const QString& r : roots) m_roots << realPath(QDir::cleanPath(QFileInfo(r).absoluteFilePath()));
}

QString McpServer::checkPath(const QString& path, bool forWrite, bool* ok, QString* error) const {
    *ok = false;
    if (path.isEmpty()) {
        *error = QStringLiteral("missing path");
        return {};
    }
    // (before anything touches it: asking about a network path already contacts that computer)
    QString abs = QDir::cleanPath(QFileInfo(QDir::fromNativeSeparators(path)).absoluteFilePath());
    if (abs.startsWith(QLatin1String("//")) || QDir::fromNativeSeparators(path).startsWith(QLatin1String("//"))) {
        *error = QStringLiteral("network paths are not allowed");
        return {};
    }
    abs = realPath(abs);
    if (abs.isEmpty()) {
        *error = QStringLiteral("cannot look at this path: %1").arg(path);
        return {};
    }
    if (!m_roots.isEmpty()) {
        bool inside = false;
        for (const QString& r : m_roots)
            if (abs.compare(r, Qt::CaseInsensitive) == 0 || abs.startsWith(r + '/', Qt::CaseInsensitive)) inside = true;
        if (!inside) {
            *error = QStringLiteral("path is outside the allowed folders: %1").arg(abs);
            return {};
        }
    }
    if (forWrite && m_readOnly) {
        *error = QStringLiteral("server is read-only");
        return {};
    }
    *ok = true;
    return abs;
}

QJsonArray McpServer::toolList() const {
    const QJsonObject path = prop("string", "Absolute path of the input PDF file");
    const QJsonObject password = prop("string", "Password if the PDF is encrypted");
    const QJsonObject output = prop("string", "Absolute path of the output file (must not exist unless overwrite is true)");
    const QJsonObject overwrite = prop("boolean", "Allow replacing an existing output file");
    const QJsonObject pages = prop("string", "Pages, 1-based ranges like \"1-3,5,8-\", \"odd\", \"even\" or \"all\" (default all)");
    QJsonArray t;
    t << toolDef("pdf_info", "PDF information", "Page count, sizes, metadata, encryption, forms, signatures, bookmarks count.",
                 {{"path", path}, {"password", password}}, {"path"}, true);
    t << toolDef("pdf_extract_text", "Extract text", "Extract the text of a PDF (any language incl. Hebrew, Arabic, Russian).",
                 {{"path", path}, {"password", password}, {"pages", pages}, {"max_chars", prop("integer", "Truncate output (default 200000)")}},
                 {"path"}, true);
    t << toolDef("convert_to_markdown", "Convert to Markdown",
                 "Convert a document to Markdown text: PDF, Word (.docx), Excel (.xlsx), PowerPoint (.pptx), CSV or text. "
                 "Keeps headings, lists and tables; Hebrew and other right-to-left text come out in reading order.",
                 {{"path", prop("string", "Document path")}, {"password", password}, {"max_chars", prop("integer", "Truncate output (default 200000)")},
                  {"output", prop("string", "Optional .md file to write (the text is still returned)")}, {"overwrite", overwrite}},
                 {"path"}, true);
    t << toolDef("pdf_to_word", "Convert PDF to Word", "Convert a PDF to an editable Word document (.docx) with headings, lists and pictures.",
                 {{"path", path}, {"password", password}, {"pages", pages}, {"output", output}, {"overwrite", overwrite}},
                 {"path", "output"}, false);
    t << toolDef("pdf_to_excel", "Convert PDF tables to Excel",
                 "Put the tables of a PDF into an Excel workbook (.xlsx), one sheet per table; numbers become numbers. "
                 "A table that continues over several pages stays on one sheet.",
                 {{"path", path}, {"password", password}, {"pages", pages}, {"output", output}, {"overwrite", overwrite}},
                 {"path", "output"}, false);
    t << toolDef("pdf_accessibility_check", "Accessibility check",
                 "Check a PDF for accessibility (tags, title, language, scanned pages, tab order, form field and link descriptions, "
                 "bookmarks, alternate text, table headers), like Acrobat's accessibility check. With 'output', also fixes everything "
                 "that can be fixed automatically (adds tags from the layout, title, language, descriptions, bookmarks) and saves the result.",
                 {{"path", path}, {"password", password}, {"output", prop("string", "Optional: where to save the fixed document")}, {"overwrite", overwrite}},
                 {"path"}, true);
    t << toolDef("pdf_to_pdfa", "Save as PDF/A (archive)",
                 "Save a copy of a PDF as PDF/A-2b, the archive format: all fonts embedded (missing ones taken from Windows), "
                 "colour profile, PDF/A metadata; JavaScript, attachments, actions and encryption removed. Returns what was changed "
                 "and anything that could not be made PDF/A. Without 'output' it only checks whether the file is PDF/A.",
                 {{"path", path}, {"password", password}, {"output", prop("string", "Where to save the PDF/A copy")}, {"overwrite", overwrite}},
                 {"path"}, false);
    t << toolDef("pdf_prepare_form", "Prepare a fillable form",
                 "Turn a printed form into a fillable one: finds the places to write (underscores after a label, lines, empty "
                 "boxes beside or under a label, check boxes) and adds a form field to each, named after its label. "
                 "Without 'output' it only lists what it found.",
                 {{"path", path}, {"password", password}, {"output", prop("string", "Where to save the fillable copy")}, {"overwrite", overwrite}},
                 {"path"}, false);
    t << toolDef("pdf_replace_text", "Find and replace text",
                 "Replace words in the text of a PDF itself (not comments), on every page, like Find and Replace in a word "
                 "processor: a name, a date or a number that appears in many places. Hebrew and other languages work. The rest "
                 "of each changed line keeps its font where the font has the letters.",
                 {{"path", path}, {"password", password}, {"find", prop("string", "The words to find")},
                  {"replace", prop("string", "What to put instead (may be empty to delete)")},
                  {"match_case", prop("boolean", "Match capital and small letters (default false)")},
                  {"whole_word", prop("boolean", "Whole words only (default true)")}, {"output", output}, {"overwrite", overwrite}},
                 {"path", "find", "replace", "output"}, false);
    t << toolDef("pdf_list_paragraphs", "List the paragraphs",
                 "The paragraphs of a PDF's text, as Yeria edits and translates them (page, text), in reading order. "
                 "To translate a document yourself: translate these, then call pdf_translate with 'translations'. 'fits_letters_per_line' "
                 "and 'fits_lines' say about how much text fits in a paragraph's place: for a form's labels, choose a wording "
                 "that fits (an abbreviation if needed), as a translator would.",
                 {{"path", path}, {"password", password}, {"page", prop("integer", "Optional 1-based page (default: all)")}}, {"path"}, true);
    t << toolDef("pdf_translate", "Translate a document",
                 "Translate a PDF into another language in place: every paragraph is replaced by its translation, in the same "
                 "place and look (smaller letters where a translation is longer), like a translated copy of the document. "
                 "Give 'translations' (each paragraph's text from pdf_list_paragraphs -> its translation) to use your own "
                 "translation; without it the AI on this computer (Ollama) translates, which takes about a minute a page.",
                 {{"path", path}, {"password", password}, {"language", prop("string", "The language to translate into, in English: English, Russian, Hebrew, Arabic, French ...")},
                  {"translations", prop("object", "Optional: paragraph text (exactly as pdf_list_paragraphs gave it) -> its translation")},
                  {"model", prop("string", "Optional Ollama model, without 'translations' (default: the best installed one)")}, {"output", output}, {"overwrite", overwrite}},
                 {"path", "language", "output"}, false);
    t << toolDef("pdf_list_fields", "List form fields",
                 "List the fillable fields of a PDF form: name, description, kind (text, check box, ...), current value and page.",
                 {{"path", path}, {"password", password}}, {"path"}, true);
    t << toolDef("pdf_fill_form", "Fill in a form",
                 "Fill in the fields of a PDF form, like typing into them (Hebrew and other languages included). 'values' maps a "
                 "field name - or its description - to the text to type; for a check box use \"yes\" or \"no\".",
                 {{"path", path}, {"password", password},
                  {"values", prop("object", "Field name (or description) -> value, e.g. {\"First name\": \"Dana\", \"Agree\": \"yes\"}")},
                  {"output", output}, {"overwrite", overwrite}},
                 {"path", "values", "output"}, false);
    t << toolDef("pdf_compare", "Compare two versions",
                 "Compare the text of two versions of a PDF word by word (Hebrew and other right-to-left text included). "
                 "Returns every change (added, deleted, changed) with its page. Optionally saves a copy of the newer version "
                 "with the changes highlighted and explained in comments.",
                 {{"path", prop("string", "The older version (PDF)")}, {"newer", prop("string", "The newer version (PDF)")},
                  {"password", password}, {"ignore_case", prop("boolean", "Ignore capital and small letters")},
                  {"ignore_punctuation", prop("boolean", "Ignore punctuation")},
                  {"output", prop("string", "Optional: where to save the newer version with the changes marked")}, {"overwrite", overwrite}},
                 {"path", "newer"}, true);
    t << toolDef("search_folder", "Search a folder",
                 "Find words in every document of a folder (PDF, and Word/Excel/PowerPoint/text files) without opening them one by one. "
                 "Returns the files, pages and the text around each match.",
                 {{"folder", prop("string", "Folder to search")}, {"query", prop("string", "Words to find")},
                  {"subfolders", prop("boolean", "Include subfolders (default true)")}, {"match_case", prop("boolean", "Case sensitive")},
                  {"whole_word", prop("boolean", "Whole words only")}, {"office_files", prop("boolean", "Also Word, Excel, PowerPoint and text files (default true)")},
                  {"max_results", prop("integer", "Stop after this many matches (default 500)")}},
                 {"folder", "query"}, true);
    t << toolDef("office_to_pdf", "Office file to PDF",
                 "Convert a Word, Excel or PowerPoint file (doc, docx, rtf, odt, xls, xlsx, csv, ppt, pptx ...) to PDF using the "
                 "installed Microsoft Office (or LibreOffice).",
                 {{"path", prop("string", "Office file path")}, {"output", output}, {"overwrite", overwrite}}, {"path", "output"}, false);
    t << toolDef("pdf_search", "Search text", "Find text in a PDF; returns page numbers and context.",
                 {{"path", path}, {"password", password}, {"query", prop("string", "Text to find")},
                  {"match_case", prop("boolean", "Case sensitive")}, {"whole_word", prop("boolean", "Whole words only")}},
                 {"path", "query"}, true);
    t << toolDef("write_document", "Write a document",
                 "Typesets a text into a PDF: headings, **bold**, lists, | tables |, $formulas$, circuits and graphs, footnotes, columns, form fields, Hebrew. "
                 "Call it without `source` and `input` for the full description of the signs.",
                 {{"source", prop("string", "The text")}, {"input", prop("string", "Or: a text file with it (pictures are looked for beside it), or a PDF that was written in Yeria")}, {"output", output}, {"overwrite", overwrite}}, {}, false);
    t << toolDef("pdf_check_before_sending", "Check before sending",
                 "What should not leave the office: words under a black box that can still be copied, comments, empty form fields, files and names inside the PDF, "
                 "empty or scanned pages, signatures that are not valid.",
                 {{"path", path}, {"password", password}}, {"path"}, true);
    t << toolDef("pdf_outline", "Bookmarks", "List the bookmarks (table of contents) with page numbers.",
                 {{"path", path}, {"password", password}}, {"path"}, true);
    t << toolDef("pdf_list_annotations", "List annotations", "List comments/annotations per page.",
                 {{"path", path}, {"password", password}, {"pages", pages}}, {"path"}, true);
    t << toolDef("pdf_render_page", "Render page to image", "Render one page to a PNG/JPG image file.",
                 {{"path", path}, {"password", password}, {"page", prop("integer", "1-based page number")},
                  {"dpi", prop("integer", "Resolution (default 150, max 600)")}, {"output", output}, {"overwrite", overwrite}},
                 {"path", "page", "output"}, false);
    t << toolDef("pdf_merge", "Merge PDFs", "Merge several PDF files into one.",
                 {{"inputs", arrProp("string", "Input PDF paths in order")}, {"output", output}, {"overwrite", overwrite}},
                 {"inputs", "output"}, false);
    t << toolDef("pdf_extract_pages", "Extract pages", "Write selected pages (in the given order) to a new PDF.",
                 {{"path", path}, {"password", password}, {"pages", pages}, {"output", output}, {"overwrite", overwrite}},
                 {"path", "pages", "output"}, false);
    t << toolDef("pdf_split", "Split PDF", "Split into several files: every N pages, or at top-level bookmarks.",
                 {{"path", path}, {"password", password}, {"output_dir", prop("string", "Folder for the parts")},
                  {"every", prop("integer", "Pages per part")}, {"by_bookmarks", prop("boolean", "Split at top-level bookmarks")}},
                 {"path", "output_dir"}, false);
    t << toolDef("pdf_rotate", "Rotate pages", "Rotate pages by 90/180/270 degrees clockwise.",
                 {{"path", path}, {"password", password}, {"pages", pages}, {"angle", prop("integer", "90, 180 or 270")},
                  {"output", output}, {"overwrite", overwrite}},
                 {"path", "angle", "output"}, false);
    t << toolDef("pdf_delete_pages", "Delete pages", "Remove pages from a PDF.",
                 {{"path", path}, {"password", password}, {"pages", pages}, {"output", output}, {"overwrite", overwrite}},
                 {"path", "pages", "output"}, false);
    t << toolDef("pdf_encrypt", "Protect with password", "Encrypt with AES-256 and set permissions.",
                 {{"path", path}, {"password", password}, {"user_password", prop("string", "Password to open (may be empty)")},
                  {"owner_password", prop("string", "Password to change permissions")},
                  {"allow_print", prop("boolean", "default true")}, {"allow_copy", prop("boolean", "default false")},
                  {"allow_modify", prop("boolean", "default false")}, {"allow_annotate", prop("boolean", "default false")},
                  {"allow_fill_forms", prop("boolean", "default true")}, {"output", output}, {"overwrite", overwrite}},
                 {"path", "owner_password", "output"}, false);
    t << toolDef("pdf_decrypt", "Remove password", "Remove encryption (requires the owner password, or a document without restrictions).",
                 {{"path", path}, {"password", password}, {"output", output}, {"overwrite", overwrite}}, {"path", "output"}, false);
    t << toolDef("pdf_compress", "Compress", "Reduce file size: downsample images, recompress streams, object streams.",
                 {{"path", path}, {"password", password}, {"image_dpi", prop("integer", "Max image resolution (default 150, 0 = keep images)")},
                  {"jpeg_quality", prop("integer", "1-100 (default 70)")}, {"grayscale", prop("boolean", "Convert images to grayscale")},
                  {"linearize", prop("boolean", "Fast web view")}, {"output", output}, {"overwrite", overwrite}},
                 {"path", "output"}, false);
    t << toolDef("pdf_watermark", "Watermark", "Add a diagonal text watermark (any language).",
                 {{"path", path}, {"password", password}, {"text", prop("string", "Watermark text")},
                  {"opacity", prop("number", "0..1 (default 0.25)")}, {"angle", prop("number", "Degrees (default 45)")},
                  {"color", prop("string", "Color name or #RRGGBB (default #C80000)")}, {"pages", pages}, {"output", output},
                  {"overwrite", overwrite}},
                 {"path", "text", "output"}, false);
    t << toolDef("pdf_header_footer", "Header / footer / page numbers",
                 "Add header/footer text. Tokens: {page} {pages} {date} {time} {file} {title} {bates}.",
                 {{"path", path}, {"password", password}, {"header_left", prop("string", "")}, {"header_center", prop("string", "")},
                  {"header_right", prop("string", "")}, {"footer_left", prop("string", "")},
                  {"footer_center", prop("string", "Default: \"{page} / {pages}\" when nothing else is given")},
                  {"footer_right", prop("string", "")}, {"font_size", prop("number", "Default 10")},
                  {"start_number", prop("integer", "First page/Bates number (default 1)")}, {"bates_prefix", prop("string", "")},
                  {"pages", pages}, {"output", output}, {"overwrite", overwrite}},
                 {"path", "output"}, false);
    t << toolDef("pdf_set_metadata", "Set metadata", "Set title/author/subject/keywords (empty string removes a field).",
                 {{"path", path}, {"password", password}, {"title", prop("string", "")}, {"author", prop("string", "")},
                  {"subject", prop("string", "")}, {"keywords", prop("string", "")}, {"output", output}, {"overwrite", overwrite}},
                 {"path", "output"}, false);
    t << toolDef("pdf_sanitize", "Sanitize", "Remove JavaScript/actions and optionally attachments, metadata, links, comments.",
                 {{"path", path}, {"password", password}, {"remove_attachments", prop("boolean", "")}, {"remove_metadata", prop("boolean", "")},
                  {"remove_links", prop("boolean", "")}, {"remove_comments", prop("boolean", "")}, {"output", output}, {"overwrite", overwrite}},
                 {"path", "output"}, false);
    t << toolDef("pdf_redact_text", "Redact text", "Permanently remove all occurrences of the given words/phrases (true redaction).",
                 {{"path", path}, {"password", password}, {"terms", arrProp("string", "Words or phrases to remove")},
                  {"match_case", prop("boolean", "")}, {"rasterize", prop("boolean", "Rasterize affected pages (strongest)")},
                  {"output", output}, {"overwrite", overwrite}},
                 {"path", "terms", "output"}, false);
    t << toolDef("pdf_ocr", "OCR (make searchable)", "Recognize text in scanned pages (bundled Tesseract engine: Hebrew, English, Russian; or Windows OCR) and add an invisible text layer.",
                 {{"path", path}, {"password", password}, {"language", prop("string", "tess:heb+eng, tess:rus+eng, tess:heb, tess:eng, tess:rus (bundled), or a Windows OCR tag such as en-US (default: tess:heb+eng)")},
                  {"pages", pages}, {"output", output}, {"overwrite", overwrite}},
                 {"path", "output"}, false);
    t << toolDef("pdf_verify_signatures", "Verify signatures", "Check digital signatures: integrity, signer, trust, timestamp.",
                 {{"path", path}}, {"path"}, true);
    t << toolDef("images_to_pdf", "Images to PDF", "Create a PDF from image files (one per page).",
                 {{"images", arrProp("string", "Image paths")}, {"page_size", prop("string", "A4, Letter or \"fit\" (default fit)")},
                  {"output", output}, {"overwrite", overwrite}},
                 {"images", "output"}, false);
    t << toolDef("pdf_export_images", "Export pages as images", "Render pages to image files in a folder.",
                 {{"path", path}, {"password", password}, {"pages", pages}, {"output_dir", prop("string", "Folder")},
                  {"format", prop("string", "png (default), jpg, tiff, webp")}, {"dpi", prop("integer", "Default 150")}},
                 {"path", "output_dir"}, false);
    return t;
}

QJsonObject McpServer::callTool(const QString& name, const QJsonObject& a) {
    try {
        auto inPath = [&](const char* key = "path") {
            bool ok;
            QString err;
            QString p = checkPath(str(a, key), false, &ok, &err);
            if (!ok) throw ToolError(err);
            if (!QFileInfo::exists(p)) throw ToolError(QStringLiteral("file not found: %1").arg(p));
            return p;
        };
        auto outPath = [&](const char* key = "output") {
            bool ok;
            QString err;
            QString p = checkPath(str(a, key), true, &ok, &err);
            if (!ok) throw ToolError(err);
            if (QFileInfo::exists(p) && !a.value("overwrite").toBool())
                throw ToolError(QStringLiteral("output exists (set overwrite=true to replace): %1").arg(p));
            QDir().mkpath(QFileInfo(p).absolutePath());
            return p;
        };
        auto outDir = [&](const char* key = "output_dir") {
            bool ok;
            QString err;
            QString p = checkPath(str(a, key), true, &ok, &err);
            if (!ok) throw ToolError(err);
            QDir().mkpath(p);
            return p;
        };
        auto openDoc = [&](const QString& p) {
            PdfDocument::OpenStatus st;
            auto d = PdfDocument::open(p, str(a, "password").toUtf8(), &st);
            if (!d) {
                if (st == PdfDocument::OpenStatus::PasswordRequired) throw ToolError("the PDF is encrypted: a correct password is required");
                throw ToolError(QStringLiteral("cannot open PDF: %1").arg(p));
            }
            // what the author of a protected document does not allow (with the owner password everything is)
            if (d->isEncrypted()) {
                constexpr unsigned long modify = 1u << 3, copy = 1u << 4, annotate = 1u << 5, fill = 1u << 8, assemble = 1u << 10;
                static const QHash<QString, unsigned long> needs{
                    {"pdf_extract_text", copy}, {"convert_to_markdown", copy}, {"pdf_to_word", copy}, {"pdf_to_excel", copy}, {"pdf_to_pdfa", copy},
                    {"pdf_export_images", copy}, {"pdf_translate", copy}, {"pdf_list_paragraphs", copy}, {"pdf_extract_pages", copy}, {"pdf_split", copy},
                    {"pdf_replace_text", modify}, {"pdf_redact_text", modify}, {"pdf_watermark", modify}, {"pdf_header_footer", modify},
                    {"pdf_prepare_form", modify}, {"pdf_set_metadata", modify}, {"pdf_ocr", modify}, {"pdf_sanitize", modify},
                    {"pdf_fill_form", modify | annotate | fill}, {"pdf_delete_pages", modify | assemble}, {"pdf_rotate", modify | assemble}};
                const unsigned long need = needs.value(name, 0);
                if (need && !(d->permissions() & need)) throw ToolError("the author of this PDF does not allow this; the owner password is needed (parameter \"password\")");
            }
            return d;
        };
        auto pageList = [&](const PdfDocument& d, const char* key = "pages") {
            bool ok;
            QList<int> l = tools::parsePageRange(str(a, key), d.pageCount(), &ok);
            if (!ok) throw ToolError(QStringLiteral("invalid page range: %1").arg(str(a, key)));
            return l;
        };
        auto saveDoc = [&](PdfDocument& d, const QString& out) {
            QString err;
            if (!d.saveAs(out, &err)) throw ToolError(err);
            return QStringLiteral("Saved %1 (%2 pages)").arg(out).arg(d.pageCount());
        };
        auto writeBytes = [&](const QByteArray& b, const QString& out) {
            QSaveFile f(out);
            if (!f.open(QIODevice::WriteOnly) || f.write(b) != b.size() || !f.commit()) throw ToolError(f.errorString());
            return QStringLiteral("Saved %1 (%2 bytes)").arg(out).arg(b.size());
        };
        auto readFile = [&](const QString& p) {
            QFile f(p);
            if (!f.open(QIODevice::ReadOnly)) throw ToolError(f.errorString());
            return f.readAll();
        };

        if (name == "pdf_info") {
            auto d = openDoc(inPath());
            QJsonObject o;
            o["file"] = d->filePath();
            o["pages"] = d->pageCount();
            o["pdf_version"] = QStringLiteral("%1.%2").arg(d->fileVersion() / 10).arg(d->fileVersion() % 10);
            QJsonObject meta;
            for (const char* k : {"Title", "Author", "Subject", "Keywords", "Creator", "Producer", "CreationDate", "ModDate"}) {
                QString v = d->metadata(k);
                if (!v.isEmpty()) meta[k] = v;
            }
            o["metadata"] = meta;
            o["encrypted"] = d->isEncrypted();
            o["tagged"] = d->isTagged();
            o["has_form"] = d->hasForm();
            o["signatures"] = d->signatureCount();
            o["attachments"] = int(d->attachments().size());
            o["bookmarks"] = int(d->outline().size());
            QSizeF s = d->pageSize(0);
            o["first_page_size_pt"] = QStringLiteral("%1 x %2").arg(s.width(), 0, 'f', 1).arg(s.height(), 0, 'f', 1);
            return textResult(QString::fromUtf8(QJsonDocument(o).toJson()));
        }
        if (name == "pdf_extract_text") {
            auto d = openDoc(inPath());
            int maxChars = a.value("max_chars").toInt(200000);
            QString out;
            for (int p : pageList(*d)) {
                out += QStringLiteral("--- page %1 ---\n").arg(p + 1) + d->readableText(p) + "\n";
                if (out.size() > maxChars) {
                    out.truncate(maxChars);
                    out += QStringLiteral("\n[truncated]");
                    break;
                }
            }
            return textResult(out);
        }
        if (name == "convert_to_markdown") {
            if (QFileInfo(inPath()).suffix().compare(QLatin1String("pdf"), Qt::CaseInsensitive) == 0) openDoc(inPath());  // (may its content be taken out?)
            QString err;
            QString md = convert::toMarkdown(inPath(), &err, str(a, "password").toUtf8());
            if (md.isEmpty() && !err.isEmpty()) throw ToolError(err);
            if (a.contains("output")) writeBytes(md.toUtf8(), outPath());  // outPath refuses in read-only mode
            const int maxChars = a.value("max_chars").toInt(200000);
            if (md.size() > maxChars) md = md.left(maxChars) + QStringLiteral("\n[truncated]");
            return textResult(md);
        }
        if (name == "pdf_to_word") {
            auto d = openDoc(inPath());
            const QString out = outPath();
            QString err;
            if (!convert::pdfToDocx(*d, out, &err, a.contains("pages") ? pageList(*d) : QList<int>())) throw ToolError(err);
            return textResult(QStringLiteral("Saved %1").arg(out));
        }
        if (name == "pdf_to_excel") {
            auto d = openDoc(inPath());
            const QString out = outPath();
            QString err;
            int tables = 0;
            if (!convert::pdfToXlsx(*d, out, &err, a.contains("pages") ? pageList(*d) : QList<int>(), &tables)) throw ToolError(err);
            return textResult(QStringLiteral("Saved %1 (%2 tables)").arg(out).arg(tables));
        }
        if (name == "pdf_accessibility_check") {
            auto d = openDoc(inPath());
            auto describe = [](const access::Report& r) {
                QString out = QStringLiteral("%1 failed, %2 passed, %3 to check by eye\n").arg(r.failed).arg(r.passed).arg(r.manual);
                for (const auto& it : r.items) {
                    const char* s = it.status == access::Status::Passed ? "PASS" : it.status == access::Status::Failed ? "FAIL"
                                    : it.status == access::Status::Manual ? "CHECK" : "N/A";
                    out += QStringLiteral("- [%1] %2 / %3%4\n").arg(QLatin1String(s), it.category, it.name, it.detail.isEmpty() ? QString() : QStringLiteral(": ") + it.detail);
                }
                return out;
            };
            const access::Report r = access::check(*d);
            QString text = describe(r);
            if (a.contains("output")) {
                const QString out = outPath();
                const auto fixed = access::fixAll(*d, r);
                if (!fixed.ok()) throw ToolError(fixed.error);
                writeBytes(fixed.data, out);
                PdfDocument::OpenStatus st;
                auto fd = PdfDocument::fromData(fixed.data, str(a, "password").toUtf8(), &st);
                if (fd) text += QStringLiteral("\nAfter fixing (saved to %1):\n").arg(out) + describe(access::check(*fd));
            }
            return textResult(text);
        }
        if (name == "pdf_list_paragraphs") {
            auto d = openDoc(inPath());
            const int page = a.value("page").toInt(0) - 1;
            QJsonArray list;
            for (const auto& i : translate::paragraphs(*d, page))
                list << QJsonObject{{"page", i.page + 1}, {"text", i.text}, {"fits_letters_per_line", i.lettersPerLine}, {"fits_lines", i.lines}};
            return textResult(QString::fromUtf8(QJsonDocument(list).toJson(QJsonDocument::Indented)));
        }
        if (name == "pdf_translate") {
            auto d = openDoc(inPath());
            const QString out = outPath();
            translate::Options o;
            o.language = str(a, "language");
            if (o.language.isEmpty()) throw ToolError("language: say which language to translate into");
            static const QStringList rtl{"hebrew", "arabic", "persian", "farsi", "yiddish", "urdu"};
            o.rightToLeft = rtl.contains(o.language.toLower());
            QString err;
            QHash<QString, QString> table;
            const QJsonObject given = a.value("translations").toObject();
            for (auto it = given.begin(); it != given.end(); ++it) table.insert(it.key(), it.value().toString());
            const int n = translate::translateDocument(*d, table.isEmpty() ? translate::ollama(translate::ollamaUrl(), str(a, "model"), o.language) : translate::fromTable(table), o, &err);
            if (n < 0) throw ToolError("The translation failed: " + err);
            writeBytes(d->saveToBytes(), out);
            return textResult(QStringLiteral("Translated %1 paragraph(s) into %2. Saved %3\n").arg(n).arg(o.language, out));
        }
        if (name == "pdf_replace_text") {
            auto d = openDoc(inPath());
            textedit::ReplaceOptions o;
            o.matchCase = a.value("match_case").toBool(false);
            o.wholeWord = a.value("whole_word").toBool(true);
            const QString find = str(a, "find");
            if (find.isEmpty()) throw ToolError("find: give the words to find");
            const QString out = outPath();
            QList<int> pages;
            const int n = textedit::replaceAll(*d, find, str(a, "replace"), o, &pages);
            if (n == 0)
                return textResult(textedit::countMatches(*d, find, o) > 0
                                      ? QStringLiteral("\"%1\" is only in scanned pages (a picture of the words with recognized text over it); "
                                                       "it cannot be replaced there. Nothing saved.\n").arg(find)
                                      : QStringLiteral("\"%1\" was not found in the text; nothing saved.\n").arg(find));
            writeBytes(d->saveToBytes(), out);
            QStringList ps;
            for (int p : pages) ps << QString::number(p + 1);
            return textResult(QStringLiteral("Replaced %1 time(s) on page(s) %2. Saved %3\n").arg(n).arg(ps.join(QStringLiteral(", ")), out));
        }
        if (name == "pdf_list_fields" || name == "pdf_fill_form") {
            auto d = openDoc(inPath());
            auto kind = [](int t) {
                switch (t) {
                case FPDF_FORMFIELD_TEXTFIELD: return QStringLiteral("text");
                case FPDF_FORMFIELD_CHECKBOX: return QStringLiteral("check box");
                case FPDF_FORMFIELD_RADIOBUTTON: return QStringLiteral("radio button");
                case FPDF_FORMFIELD_COMBOBOX: return QStringLiteral("combo box");
                case FPDF_FORMFIELD_LISTBOX: return QStringLiteral("list box");
                case FPDF_FORMFIELD_PUSHBUTTON: return QStringLiteral("button");
                case FPDF_FORMFIELD_SIGNATURE: return QStringLiteral("signature");
                default: return QStringLiteral("field");
                }
            };
            const auto fields = d->formFields();
            if (name == "pdf_list_fields") {
                QString text = QStringLiteral("%1 field(s):\n").arg(fields.size());
                for (const auto& f : fields)
                    text += QStringLiteral("- \"%1\"%2 (%3, page %4)%5\n")
                                .arg(f.name, f.label.isEmpty() || f.label == f.name ? QString() : QStringLiteral(" - ") + f.label, kind(f.type))
                                .arg(f.page + 1)
                                .arg(f.type == FPDF_FORMFIELD_CHECKBOX || f.type == FPDF_FORMFIELD_RADIOBUTTON
                                         ? (f.checked ? QStringLiteral(": checked") : QString())
                                         : (f.value.isEmpty() ? QString() : QStringLiteral(": ") + f.value));
                return textResult(text);
            }
            // values: an object, or (from the command line) the same as JSON text
            QJsonObject values = a.value("values").toObject();
            if (a.value("values").isString()) values = QJsonDocument::fromJson(a.value("values").toString().toUtf8()).object();
            if (values.isEmpty()) throw ToolError("values: give at least one field name and value");
            const QString out = outPath();
            QStringList done, missing;
            for (auto it = values.begin(); it != values.end(); ++it) {
                const QString v = it.value().isString() ? it.value().toString() : it.value().toVariant().toString();
                bool any = false;
                for (const auto& f : fields)
                    if (f.name == it.key() || (!f.label.isEmpty() && f.label == it.key())) {
                        if (f.type == FPDF_FORMFIELD_PUSHBUTTON || f.type == FPDF_FORMFIELD_SIGNATURE) continue;
                        any = d->setFormFieldValue(f.page, f.annotIndex, v) || any;
                    }
                (any ? done : missing) << it.key();
            }
            writeBytes(d->saveToBytes(), out);
            QString text = QStringLiteral("Saved %1. Filled %2 field(s).\n").arg(out).arg(done.size());
            if (!missing.isEmpty()) text += QStringLiteral("Not found: %1\n").arg(missing.join(QStringLiteral(", ")));
            return textResult(text);
        }
        if (name == "pdf_prepare_form") {
            auto d = openDoc(inPath());
            const auto found = formdetect::detect(*d);
            QString text = QStringLiteral("%1 place(s) to fill in:\n").arg(found.size());
            for (const auto& g : found)
                text += QStringLiteral("- page %1: %2 \"%3\" at %4,%5 (%6)\n")
                            .arg(g.page + 1)
                            .arg(g.kind == formdetect::Guess::Kind::CheckBox ? QStringLiteral("check box") : QStringLiteral("text"), g.label)
                            .arg(qRound(g.rect.x()))
                            .arg(qRound(g.rect.y()))
                            .arg(g.source);
            if (!a.contains("output") || found.isEmpty()) return textResult(text);
            const QString out = outPath();
            int added = 0;
            const QByteArray bytes = formdetect::makeFields(*d, found, &added);
            writeBytes(bytes, out);
            return textResult(QStringLiteral("Saved %1 with %2 new field(s).\n").arg(out).arg(added) + text);
        }
        if (name == "pdf_to_pdfa") {
            if (!a.contains("output")) {
                QFile f(inPath());
                if (!f.open(QIODevice::ReadOnly)) throw ToolError("cannot read the file");
                const QByteArray bytes = f.readAll();
                const QString claim = pdfa::claimedConformance(bytes);
                const QStringList problems = pdfa::verify(bytes);
                QString text = claim.isEmpty() ? QStringLiteral("Not PDF/A.\n") : QStringLiteral("Says PDF/A-%1.\n").arg(claim);
                for (const QString& p : problems) text += QStringLiteral("- ") + p + QLatin1Char('\n');
                return textResult(text);
            }
            auto d = openDoc(inPath());
            const QString out = outPath();
            pdfa::Report rep;
            const auto r = pdfa::convert(*d, &rep);
            if (!r.ok()) throw ToolError(r.error);
            writeBytes(r.data, out);
            QString text = QStringLiteral("Saved %1\nChanges:\n").arg(out);
            for (const QString& c : rep.changes) text += QStringLiteral("- ") + c + QLatin1Char('\n');
            if (!rep.problems.isEmpty()) {
                text += QStringLiteral("Problems:\n");
                for (const QString& p : rep.problems) text += QStringLiteral("- ") + p + QLatin1Char('\n');
            }
            const QStringList left = pdfa::verify(r.data);
            text += left.isEmpty() ? QStringLiteral("Quick check: no problem found.\n") : QStringLiteral("Quick check found:\n- ") + left.join(QStringLiteral("\n- ")) + QLatin1Char('\n');
            return textResult(text);
        }
        if (name == "pdf_compare") {
            auto older = openDoc(inPath());
            const QString newerPath = str(a, "newer");
            if (newerPath.isEmpty() || !QFileInfo(newerPath).isFile()) throw ToolError("newer: file not found");
            PdfDocument::OpenStatus st;
            auto newer = PdfDocument::open(newerPath, str(a, "password").toUtf8(), &st);
            if (!newer) throw ToolError("cannot open the newer version");
            compare::Options opt;
            opt.ignoreCase = a.value("ignore_case").toBool();
            opt.ignorePunctuation = a.value("ignore_punctuation").toBool();
            const compare::Result r = compare::compare(*older, *newer, opt);
            QString text = compare::report(r, QFileInfo(inPath()).fileName(), QFileInfo(newerPath).fileName());
            if (a.contains("output")) {
                const QString out = outPath();
                compare::markChanges(*newer, r);
                QString err;
                if (!newer->saveAs(out, &err)) throw ToolError(err);
                text += QStringLiteral("\nSaved the marked copy to %1").arg(out);
            }
            return textResult(text);
        }
        if (name == "search_folder") {
            const QString folder = str(a, "folder");
            const QString query = str(a, "query");
            if (!QFileInfo(folder).isDir()) throw ToolError("folder not found");
            if (query.trimmed().isEmpty()) throw ToolError("empty query");
            foldersearch::Options opt;
            opt.subfolders = a.value("subfolders").toBool(true);
            opt.matchCase = a.value("match_case").toBool();
            opt.wholeWord = a.value("whole_word").toBool();
            opt.officeFiles = a.value("office_files").toBool(true);
            const int maxResults = a.value("max_results").toInt(500);
            QString out;
            int total = 0, files = 0;
            const QStringList list = foldersearch::files(folder, opt);
            for (const QString& f : list) {
                const foldersearch::FileResult r = foldersearch::searchFile(f, query, opt, maxResults);
                if (r.hits.isEmpty()) continue;
                ++files;
                out += QStringLiteral("## %1\n").arg(QDir::toNativeSeparators(f));
                for (const foldersearch::Hit& h : r.hits) {
                    if (total >= maxResults) break;
                    ++total;
                    out += h.page >= 0 ? QStringLiteral("- page %1: %2\n").arg(h.page + 1).arg(h.context) : QStringLiteral("- %1\n").arg(h.context);
                }
                if (total >= maxResults) break;
            }
            out.prepend(QStringLiteral("%1 matches in %2 of %3 files\n\n").arg(total).arg(files).arg(list.size()));
            return textResult(out);
        }
        if (name == "office_to_pdf") {
            const QString in = inPath();
            const QString out = outPath();
            QString err;
            if (!convert::officeToPdf(in, out, &err)) throw ToolError(err);
            return textResult(QStringLiteral("Saved %1").arg(out));
        }
        if (name == "pdf_search") {
            auto d = openDoc(inPath());
            QString q = str(a, "query");
            if (q.isEmpty()) throw ToolError("empty query");
            auto hits = d->search(q, a.value("match_case").toBool(), a.value("whole_word").toBool());
            QString out = QStringLiteral("%1 matches\n").arg(hits.size());
            int shown = 0;
            for (const auto& h : hits) {
                if (++shown > 200) break;
                int from = std::max(0, h.charIndex - 40);
                QString ctx = h.charIndex < 0 ? h.line : d->textRange(h.page, from, h.charCount + 80).simplified();
                out += QStringLiteral("page %1: …%2…\n").arg(h.page + 1).arg(ctx);
            }
            return textResult(out);
        }
        if (name == "write_document") {
            if (str(a, "source").isEmpty() && str(a, "input").isEmpty()) return textResult(compose::help());
            QString source = str(a, "source");
            compose::Options o;
            std::unique_ptr<QTemporaryDir> written;
            if (!str(a, "input").isEmpty()) {
                const QString in = inPath("input");
                if (in.endsWith(QLatin1String(".pdf"), Qt::CaseInsensitive)) {  // one that was written in Yeria: its text, typeset again
                    auto d = openDoc(in);
                    written = std::make_unique<QTemporaryDir>();
                    source = compose::takeOut(*d, written->path());
                    if (source.isEmpty()) throw ToolError(QStringLiteral("this PDF was not written in Yeria; it does not carry its text"));
                    o.baseDir = written->path();
                    o.byName = true;
                }
                QFile f(in);
                if (!written) {
                    if (!f.open(QIODevice::ReadOnly)) throw ToolError(QStringLiteral("cannot open %1").arg(in));
                    source = QString::fromUtf8(f.readAll());
                    o.baseDir = QFileInfo(in).absolutePath();
                }
            }
            const compose::Result r = compose::write(source, o);
            QString said;
            for (const auto& p : r.problems) said += p.line > 0 ? QStringLiteral("line %1: %2\n").arg(p.line).arg(p.text) : p.text + QLatin1Char('\n');
            if (!r.ok()) throw ToolError(said);
            const QString out = outPath();
            QFile file(out);
            if (!file.open(QIODevice::WriteOnly) || file.write(r.pdf) != r.pdf.size()) throw ToolError(QStringLiteral("cannot write %1").arg(out));
            file.close();
            return textResult(QStringLiteral("Saved %1 (%2 pages)\n%3").arg(out).arg(r.pages).arg(said));
        }
        if (name == "pdf_check_before_sending") {
            auto d = openDoc(inPath());
            const auto found = presend::check(*d, QFileInfo(inPath()).size());
            QString out;
            for (const auto& f : found) out += (f.serious ? QStringLiteral("! ") : QStringLiteral("- ")) + f.text + QLatin1Char('\n');
            return textResult(out.isEmpty() ? QStringLiteral("Nothing was found.") : out);
        }
        if (name == "pdf_outline") {
            auto d = openDoc(inPath());
            QString out;
            std::function<void(const QVector<OutlineNode>&, int)> walk = [&](const QVector<OutlineNode>& nodes, int depth) {
                for (const auto& n : nodes) {
                    out += QString(depth * 2, ' ') + n.title + (n.page >= 0 ? QStringLiteral("  (p. %1)").arg(n.page + 1) : QString()) + "\n";
                    walk(n.children, depth + 1);
                }
            };
            walk(d->outline(), 0);
            return textResult(out.isEmpty() ? QStringLiteral("No bookmarks") : out);
        }
        if (name == "pdf_list_annotations") {
            auto d = openDoc(inPath());
            QString out;
            for (int p : pageList(*d))
                for (const auto& an : d->annotations(p)) {
                    if (an.subtype == FPDF_ANNOT_LINK || an.subtype == FPDF_ANNOT_POPUP || an.subtype == FPDF_ANNOT_WIDGET) continue;
                    out += QStringLiteral("page %1: %2%3%4\n").arg(p + 1).arg(annotSubtypeName(an.subtype))
                               .arg(an.author.isEmpty() ? QString() : QStringLiteral(" [%1]").arg(an.author))
                               .arg(an.contents.isEmpty() ? QString() : QStringLiteral(": ") + an.contents);
                }
            return textResult(out.isEmpty() ? QStringLiteral("No annotations") : out);
        }
        if (name == "pdf_render_page") {
            auto d = openDoc(inPath());
            int page = a.value("page").toInt(1) - 1;
            if (page < 0 || page >= d->pageCount()) throw ToolError("page out of range");
            int dpi = std::clamp(a.value("dpi").toInt(150), 18, 600);
            QString out = outPath();
            QImage img = d->render(page, dpi / 72.0, true);
            if (img.isNull() || !img.save(out)) throw ToolError("render failed");
            return textResult(QStringLiteral("Saved %1 (%2x%3)").arg(out).arg(img.width()).arg(img.height()));
        }
        if (name == "pdf_merge") {
            QStringList files;
            for (const QString& f : strList(a, "inputs")) {
                bool ok;
                QString err;
                QString p = checkPath(f, false, &ok, &err);
                if (!ok) throw ToolError(err);
                files << p;
            }
            if (files.size() < 1) throw ToolError("no inputs");
            QString err;
            auto d = tools::mergeFiles(files, &err);
            if (!d) throw ToolError(err);
            return textResult(saveDoc(*d, outPath()));
        }
        if (name == "pdf_extract_pages") {
            auto d = openDoc(inPath());
            auto sub = d->extractPages(pageList(*d));
            if (!sub) throw ToolError("extraction failed");
            return textResult(saveDoc(*sub, outPath()));
        }
        if (name == "pdf_split") {
            auto d = openDoc(inPath());
            QString dir = outDir();
            QString base = QFileInfo(d->filePath()).completeBaseName();
            QStringList files = a.value("by_bookmarks").toBool() ? splitByBookmarks(*d, dir, base)
                                                                 : splitEvery(*d, std::max(1, a.value("every").toInt(1)), dir, base);
            return textResult(QStringLiteral("%1 files:\n%2").arg(files.size()).arg(files.join('\n')));
        }
        if (name == "pdf_rotate") {
            auto d = openDoc(inPath());
            int angle = a.value("angle").toInt();
            if (angle % 90 != 0) throw ToolError("angle must be a multiple of 90");
            d->rotatePages(pageList(*d), angle / 90);
            return textResult(saveDoc(*d, outPath()));
        }
        if (name == "pdf_delete_pages") {
            auto d = openDoc(inPath());
            if (!d->deletePages(pageList(*d))) throw ToolError("cannot delete these pages (a PDF must keep at least one page)");
            return textResult(saveDoc(*d, outPath()));
        }
        if (name == "pdf_encrypt") {
            QString in = inPath();
            qpdftools::EncryptOptions o;
            o.userPassword = str(a, "user_password");
            o.ownerPassword = str(a, "owner_password");
            if (o.ownerPassword.isEmpty()) throw ToolError("owner_password is required");
            o.allowPrint = a.value("allow_print").toBool(true);
            o.allowCopy = a.value("allow_copy").toBool(false);
            o.allowModify = a.value("allow_modify").toBool(false);
            o.allowAnnotate = a.value("allow_annotate").toBool(false);
            o.allowFillForms = a.value("allow_fill_forms").toBool(true);
            auto r = qpdftools::encrypt(readFile(in), str(a, "password").toUtf8(), o);
            if (!r.ok()) throw ToolError(r.error);
            return textResult(writeBytes(r.data, outPath()));
        }
        if (name == "pdf_decrypt") {
            auto r = qpdftools::decrypt(readFile(inPath()), str(a, "password").toUtf8());
            if (!r.ok()) throw ToolError(r.error);
            return textResult(writeBytes(r.data, outPath()));
        }
        if (name == "pdf_compress") {
            QString in = inPath();
            QByteArray original = readFile(in);
            auto d = openDoc(in);
            int changed = 0;
            int dpi = a.value("image_dpi").toInt(150);
            if (dpi > 0) {
                tools::CompressImagesOptions co;
                co.maxDpi = dpi;
                co.jpegQuality = std::clamp(a.value("jpeg_quality").toInt(70), 1, 100);
                co.grayscale = a.value("grayscale").toBool();
                changed = tools::compressImages(*d, co);
            }
            qpdftools::OptimizeOptions oo;
            oo.linearize = a.value("linearize").toBool();
            auto r = qpdftools::optimize(d->saveToBytes(), d->password(), oo);
            if (!r.ok()) throw ToolError(r.error);
            QByteArray best = r.data.size() < original.size() ? r.data : original;
            QString msg = writeBytes(best, outPath());
            return textResult(QStringLiteral("%1\nOriginal %2 bytes -> %3 bytes (%4 images recompressed)")
                                  .arg(msg).arg(original.size()).arg(best.size()).arg(changed));
        }
        if (name == "pdf_watermark") {
            auto d = openDoc(inPath());
            tools::WatermarkOptions o;
            o.text = str(a, "text");
            if (o.text.isEmpty()) throw ToolError("text is required");
            o.opacity = std::clamp(a.value("opacity").toDouble(0.25), 0.02, 1.0);
            o.angle = a.value("angle").toDouble(45);
            if (a.contains("color")) o.color = QColor(str(a, "color"));
            if (!o.color.isValid()) o.color = QColor(200, 0, 0);
            if (a.contains("pages")) o.pages = pageList(*d);
            if (!tools::addWatermark(*d, o)) throw ToolError("watermark failed");
            return textResult(saveDoc(*d, outPath()));
        }
        if (name == "pdf_header_footer") {
            auto d = openDoc(inPath());
            tools::HeaderFooterOptions o;
            o.headerLeft = str(a, "header_left");
            o.headerCenter = str(a, "header_center");
            o.headerRight = str(a, "header_right");
            o.footerLeft = str(a, "footer_left");
            o.footerCenter = str(a, "footer_center");
            o.footerRight = str(a, "footer_right");
            if ((o.headerLeft + o.headerCenter + o.headerRight + o.footerLeft + o.footerCenter + o.footerRight).isEmpty())
                o.footerCenter = QStringLiteral("{page} / {pages}");
            o.font.setPointSizeF(a.value("font_size").toDouble(10));
            o.startNumber = a.value("start_number").toInt(1);
            o.batesPrefix = str(a, "bates_prefix");
            if (a.contains("pages")) o.pages = pageList(*d);
            if (!tools::addHeaderFooter(*d, o)) throw ToolError("nothing was added");
            return textResult(saveDoc(*d, outPath()));
        }
        if (name == "pdf_set_metadata") {
            QMap<QString, QString> info;
            for (auto [k, key] : {std::pair{"title", "Title"}, {"author", "Author"}, {"subject", "Subject"}, {"keywords", "Keywords"}})
                if (a.contains(k)) info[key] = str(a, k);
            info["Producer"] = QStringLiteral("Yeria %1").arg(YERIA_VERSION);
            auto r = qpdftools::setInfo(readFile(inPath()), str(a, "password").toUtf8(), info, false);
            if (!r.ok()) throw ToolError(r.error);
            return textResult(writeBytes(r.data, outPath()));
        }
        if (name == "pdf_sanitize") {
            qpdftools::SanitizeOptions o;
            o.removeEmbeddedFiles = a.value("remove_attachments").toBool();
            o.removeMetadata = a.value("remove_metadata").toBool();
            o.removeLinks = a.value("remove_links").toBool();
            o.removeComments = a.value("remove_comments").toBool();
            int removed = 0;
            auto r = qpdftools::sanitize(readFile(inPath()), str(a, "password").toUtf8(), o, &removed);
            if (!r.ok()) throw ToolError(r.error);
            return textResult(writeBytes(r.data, outPath()) + QStringLiteral("\nRemoved %1 items").arg(removed));
        }
        if (name == "pdf_redact_text") {
            auto d = openDoc(inPath());
            QMap<int, QVector<QRectF>> marks;
            int count = 0;
            for (const QString& term : strList(a, "terms")) {
                if (term.isEmpty()) continue;
                for (const auto& h : d->search(term, a.value("match_case").toBool(), false)) {
                    for (const QRectF& r : h.rects) marks[h.page] << r.adjusted(-0.5, -0.5, 0.5, 0.5);
                    ++count;
                }
            }
            if (marks.isEmpty()) return textResult(QStringLiteral("No occurrences found; nothing changed."));
            RedactionResult rr;
            if (!applyRedactions(*d, marks, a.value("rasterize").toBool() ? RedactMode::Rasterize : RedactMode::RemoveObjects, Qt::black, &rr))
                throw ToolError(QStringLiteral("the file is damaged and could not be cleaned; nothing was saved"));
            QString msg = saveDoc(*d, outPath());
            return textResult(QStringLiteral("%1\nRedacted %2 occurrences on %3 pages (text objects removed: %4, images masked: %5)")
                                  .arg(msg).arg(count).arg(marks.size()).arg(rr.removedText).arg(rr.maskedImages));
        }
        if (name == "pdf_ocr") {
            auto d = openDoc(inPath());
            QString err;
            int words = 0;
            if (!ocrDocument(*d, pageList(*d), str(a, "language"), 300, {}, &err, &words)) throw ToolError(err);
            QString msg = saveDoc(*d, outPath());
            return textResult(QStringLiteral("%1\nRecognized %2 words%3").arg(msg).arg(words).arg(err.isEmpty() ? QString() : "\n" + err));
        }
        if (name == "pdf_verify_signatures") {
            auto list = verifySignatures(readFile(inPath()));
            if (list.isEmpty()) return textResult(QStringLiteral("The document has no digital signatures."));
            QString out;
            for (const auto& s : list) {
                out += QStringLiteral("#%1 %2\n  signer: %3 (issuer: %4)\n  time: %5%6\n  integrity: %7\n  trusted: %8%9\n  covers whole document: %10\n")
                           .arg(s.index + 1).arg(s.fieldName, s.signerName, s.issuer)
                           .arg(s.signingTime.toString(Qt::ISODate))
                           .arg(s.hasTimestamp ? QStringLiteral(" (timestamp %1)").arg(s.timestampTime.toString(Qt::ISODate)) : QString())
                           .arg(s.integrityOk ? "OK" : "FAILED " + s.error)
                           .arg(s.certificateTrusted ? "yes" : "no")
                           .arg(s.certificateProblem.isEmpty() ? QString() : " - " + s.certificateProblem)
                           .arg(s.coversWholeDocument ? "yes" : "no (changes were made after signing)");
            }
            return textResult(out);
        }
        if (name == "images_to_pdf") {
            QStringList files;
            for (const QString& f : strList(a, "images")) {
                bool ok;
                QString err;
                QString p = checkPath(f, false, &ok, &err);
                if (!ok) throw ToolError(err);
                files << p;
            }
            QString ps = str(a, "page_size", "fit").toLower();
            QSizeF size = ps == "a4" ? QSizeF(595.28, 841.89) : ps == "letter" ? QSizeF(612, 792) : QSizeF();
            QString err;
            auto d = tools::imagesToPdf(files, size, size.isEmpty() ? 0 : 28, &err);
            if (!d) throw ToolError(err.isEmpty() ? QStringLiteral("no images") : err);
            return textResult(saveDoc(*d, outPath()));
        }
        if (name == "pdf_export_images") {
            auto d = openDoc(inPath());
            QString fmt = str(a, "format", "png").toLower();
            if (!QStringList{"png", "jpg", "jpeg", "tiff", "webp", "bmp"}.contains(fmt)) throw ToolError("unsupported format");
            QStringList files = exportPagesAsImages(*d, pageList(*d), outDir(), QFileInfo(d->filePath()).completeBaseName(), fmt,
                                                    std::clamp(a.value("dpi").toInt(150), 18, 600));
            return textResult(QStringLiteral("%1 files:\n%2").arg(files.size()).arg(files.join('\n')));
        }
        return textResult(QStringLiteral("Unknown tool: %1").arg(name), true);
    } catch (const std::exception& e) {
        return textResult(QString::fromUtf8(e.what()), true);
    }
}

QJsonObject McpServer::handle(const QJsonObject& msg) {
    const QString method = msg.value("method").toString();
    const QJsonValue id = msg.value("id");
    const bool isNotification = !msg.contains("id");
    auto reply = [&](const QJsonObject& result) { return QJsonObject{{"jsonrpc", "2.0"}, {"id", id}, {"result", result}}; };
    auto error = [&](int code, const QString& m) {
        return QJsonObject{{"jsonrpc", "2.0"}, {"id", id}, {"error", QJsonObject{{"code", code}, {"message", m}}}};
    };
    if (method == "initialize") {
        QString requested = msg.value("params").toObject().value("protocolVersion").toString();
        static const QStringList supported = {"2025-06-18", "2025-03-26", "2024-11-05"};
        QString version = supported.contains(requested) ? requested : supported.first();
        return reply({{"protocolVersion", version},
                      {"capabilities", QJsonObject{{"tools", QJsonObject{{"listChanged", false}}}}},
                      {"serverInfo", QJsonObject{{"name", "yeria"}, {"title", "Yeria PDF"}, {"version", YERIA_VERSION}}},
                      {"instructions", "Yeria PDF tools. Use absolute paths. Outputs are new files; inputs are never modified."}});
    }
    if (method.startsWith("notifications/")) return {};
    if (method == "ping") return reply({});
    if (method == "tools/list") return reply({{"tools", toolList()}});
    if (method == "tools/call") {
        QJsonObject p = msg.value("params").toObject();
        return reply(callTool(p.value("name").toString(), p.value("arguments").toObject()));
    }
    if (method == "resources/list") return reply({{"resources", QJsonArray()}});
    if (method == "prompts/list") return reply({{"prompts", QJsonArray()}});
    if (isNotification) return {};
    return error(-32601, QStringLiteral("Method not found: %1").arg(method));
}

int McpServer::runStdio() {
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    std::string line;
    while (std::getline(std::cin, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        QJsonParseError pe;
        QJsonDocument doc = QJsonDocument::fromJson(QByteArray::fromStdString(line), &pe);
        auto send = [](const QJsonObject& o) {
            QByteArray out = QJsonDocument(o).toJson(QJsonDocument::Compact);
            out += '\n';
            fwrite(out.constData(), 1, size_t(out.size()), stdout);
            fflush(stdout);
        };
        if (pe.error != QJsonParseError::NoError) {
            send({{"jsonrpc", "2.0"}, {"id", QJsonValue::Null}, {"error", QJsonObject{{"code", -32700}, {"message", "Parse error"}}}});
            continue;
        }
        if (doc.isArray()) {  // batch
            QJsonArray responses;
            for (const auto& v : doc.array()) {
                QJsonObject r = handle(v.toObject());
                if (!r.isEmpty()) responses << r;
            }
            if (!responses.isEmpty()) {
                QByteArray out = QJsonDocument(responses).toJson(QJsonDocument::Compact) + '\n';
                fwrite(out.constData(), 1, size_t(out.size()), stdout);
                fflush(stdout);
            }
            continue;
        }
        QJsonObject r = handle(doc.object());
        if (!r.isEmpty()) send(r);
    }
    return 0;
}

}  // namespace yeria
