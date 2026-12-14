// Yeria - saving a document as PDF/A-2b, the archive format (ISO 19005-2): everything needed
// to show the document in years to come is inside the file.
//
// What the conversion does, like Acrobat's "Save as PDF/A":
//  * embeds every font (fonts that are not in the file are taken from Windows; Helvetica, Times
//    and Courier from their metric twins Arial, Times New Roman and Courier New), only the
//    letters that are used
//  * adds the sRGB colour profile (and a CMYK one when CMYK colours are used)
//  * writes the XMP metadata that says "PDF/A-2b", in step with the document properties
//  * removes what an archive must not have: encryption, JavaScript and other actions,
//    attachments, comments that cannot be drawn, PostScript
#pragma once

#include "core/QpdfTools.h"

#include <QStringList>

namespace yeria {

class PdfDocument;

namespace pdfa {

struct Report {
    QStringList changes;   // what was done, in words for people
    QStringList problems;  // what could not be made PDF/A
};

qpdftools::Result convert(PdfDocument& doc, Report* report = nullptr);
// Checks the main PDF/A-2 rules (a quick check, not a full validator). Empty: no problem found.
QStringList verify(const QByteArray& pdf);
// "2B", "1A", ... when the document says it is PDF/A; empty otherwise.
QString claimedConformance(const QByteArray& pdf);

}  // namespace pdfa
}  // namespace yeria
