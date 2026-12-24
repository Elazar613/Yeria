// Yeria - structural PDF tools powered by qpdf (encryption, optimization,
// metadata, sanitizing, repair).
#pragma once

#include <QByteArray>
#include <QMap>
#include <QRectF>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

namespace yeria::qpdftools {

struct EncryptOptions {
    QString userPassword;   // required to open (may be empty)
    QString ownerPassword;  // required to change permissions (must not be empty)
    bool allowPrint = true;
    bool allowHighResPrint = true;
    bool allowModify = false;
    bool allowCopy = false;
    bool allowAnnotate = false;
    bool allowFillForms = true;
    bool allowAssemble = false;
    bool allowAccessibility = true;
    bool encryptMetadata = true;
};

struct OptimizeOptions {
    bool objectStreams = true;
    bool recompressFlate = true;
    int compressionLevel = 9;
    bool linearize = false;  // "fast web view"
    bool removeUnreferenced = true;
};

struct SanitizeOptions {
    bool removeJavaScript = true;
    bool removeEmbeddedFiles = false;
    bool removeMetadata = false;
    bool removeLinks = false;
    bool removeComments = false;
    bool removeForms = false;
};

struct Result {
    QByteArray data;
    QString error;
    QStringList warnings;
    bool ok() const { return !data.isEmpty(); }
};

Result encrypt(const QByteArray& in, const QByteArray& password, const EncryptOptions& opt);
Result decrypt(const QByteArray& in, const QByteArray& password);
Result optimize(const QByteArray& in, const QByteArray& password, const OptimizeOptions& opt);
Result setInfo(const QByteArray& in, const QByteArray& password, const QMap<QString, QString>& info, bool removeXmp);
Result sanitize(const QByteArray& in, const QByteArray& password, const SanitizeOptions& opt, int* removedCount = nullptr);
Result repair(const QByteArray& in, const QByteArray& password);

// PDFium draws the brackets of Hebrew typed in a form field as they are written, not as they are read:
// ")דני(". Turns them round in how these fields are drawn. `fields`: page, index among its annotations.
Result turnFieldBrackets(const QByteArray& in, const QByteArray& password, const QSet<QPair<int, int>>& fields);

// After content was removed from pages: removes its copies elsewhere in the file (bookmarks, tags, document
// details, comments that were under the marks, form values, small page pictures, private data of other
// programs), and writes only what is still used. `removed`: page -> the words that were there;
// `flattened`: pages that became pictures.
Result scrubRemoved(const QByteArray& in, const QByteArray& password, const QMap<int, QStringList>& removed, const QSet<int>& flattened);

// ---- form building (AcroForm fields)
enum class FieldKind { Text, CheckBox, Radio, ComboBox, ListBox };

struct FieldSpec {
    FieldKind kind = FieldKind::Text;
    int page = 0;
    QRectF rect;          // PDF user space (llx, lly, width, height with y up)
    int rotation = 0;     // page /Rotate in degrees, so the field content stays upright
    QString name;         // field name; a radio button joins the group with this name
    QString tooltip;
    QString value;        // text: default text; check box / radio: "1" = on
    QString exportValue;  // check box / radio "on" value
    QStringList options;  // combo / list box
    bool multiline = false;
    bool editable = false;  // combo box accepts typed text
    bool required = false;
    bool readOnly = false;
    int maxLength = 0;
    bool comb = false;      // text: each letter in a box of its own (needs maxLength)
    double fontSize = 0;    // 0 = auto
    bool plain = false;     // no frame and no background: the printed form's own lines show
    int alignment = 0;      // 0 left, 1 centre, 2 right
};

struct FieldInfo {
    QString name;
    FieldKind kind = FieldKind::Text;
    int page = -1;
    QRectF rect;  // PDF user space
};

Result addField(const QByteArray& in, const QByteArray& password, const FieldSpec& spec);
// Removes the widget at `pdfPoint` on `page` (and its field when no widget is left).
Result removeFieldAt(const QByteArray& in, const QByteArray& password, int page, QPointF pdfPoint, QString* removedName = nullptr);
QVector<FieldInfo> listFields(const QByteArray& in, const QByteArray& password);

// Gives every font a new subset tag ("ABCDEF+Name"), so fonts copied into another document
// cannot be mistaken for fonts of the same name already there. Returns the input on failure.
QByteArray uniqueFontNames(const QByteArray& in);

// Document information dictionary (Title, Author ...)
// How the document asks to be opened ("TwoPageRight": two pages, the first one alone); empty: it does not say
QString pageLayout(const QByteArray& in, const QByteArray& password);
QMap<QString, QString> readInfo(const QByteArray& in, const QByteArray& password, QString* error = nullptr);

// Structural check; returns human-readable findings.
QStringList check(const QByteArray& in, const QByteArray& password, bool* ok);

QString version();

}  // namespace yeria::qpdftools
