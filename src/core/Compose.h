// Yeria - documents that are written in Yeria itself, from the first word: typesetting of a plain text with a few
// signs ("# heading", "**bold**", "| table |") into a PDF. Hebrew first: right to left, numbers and foreign words
// in their place, vowel signs, page numbers in Hebrew letters, footnotes, columns as in a printed book, tables,
// formulas, circuits, graphs and forms that can be filled in.
//
// The text itself is kept inside the PDF (as an attachment), so that the PDF can be opened and written on.
//
//   ---                          settings, one in a line: "name: value"
//   title: ...   author:  subject:  keywords:  lang: he
//   page: A4 | A5 | 170x240      margins: 22 20 22 20 (mm: top right bottom left)
//   font: David   size: 12   leading: 1.45   justify: yes   heading-font:   accent: #1f4e9e
//   columns: 2   column-gap: 8   indent: 5 (mm, first lines)   space: 6 (points between paragraphs)
//   header-right: / header-center: / header-left: / footer-...: words with {page} {pages} {title} {chapter}
//   numbers: א (page numbers in Hebrew letters)   first-header: no   chapter-break: yes   heading-rule: yes
//   clauses: yes   (a contract: "# heading" is clause 1, "1. item" under it 1.1, an item inside it 1.1.1, whatever numbers are typed;
//                   {id=price} at the end of a clause names it, and [[price]] is its number, wherever it moves)
//   frame: line | double   note-font:  note-size:  notes: א (footnotes marked with letters)
//   ---
//   # heading   ## smaller   ### smaller      [toc]     ---page---     ---  (a line)     [space 10mm]    [lines 2] (empty ones)    [columns 2]
//   {align=center size=20 color=#.. font=".." b keep}     on a line of its own: for what follows it
//   - item      1. item      א. item          (two spaces before it: inside the one above)
//   | a | b |   with |---|:-:| under the heads; {:cols=2 rows=2 fill=#eee align=center digits=9 ruled=7} at the beginning of a cell;
//               before the table: {widths="3 5 2" caption=".." size=9 border=all|rows|outer|none height=8mm}
//   $$ formula $$       ![caption](picture.png){width=12cm alt=".."}
//   ```draw {caption=".." alt=".." width=12cm}  ...commands of core/Drawing.h...  ```
//   ::: tip | warn | calc | frame | center | small  title      ...      :::
//   in a line: **bold** *italic* __underlined__ $V_{REF} = 2.5 V$ ^[a footnote] [words](#heading or https://..)
//   {size=16 color=#a00 font="Guttman Rashi" b}words{/}     \  at the end of a line: a new line
//   {field name=".." w=40mm|*}  {check name=".."}  {digits name=".." n=9}  {line w=40mm|*}  {cell name=".."} (the whole cell)
#pragma once

#include <QByteArray>
#include <QMap>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QVector>

#include <memory>

namespace yeria {

class PdfDocument;

namespace compose {

struct Problem {
    int line = 0;  // of the source, from 1
    QString text;
};

struct Place {     // where something of the source is on the pages
    int line = 0;
    int page = 0;
    double y = 0;  // points from the top
    double x = 0, width = 0;  // of its column
};

struct Clause {    // of a contract: a heading or an item, with the number that it got
    int line = 0;
    int level = 0;  // 0: a heading or the first level
    QString number, text, id;
};

struct Result {
    QByteArray pdf;
    int pages = 0;
    QVector<Clause> clauses;
    QVector<Problem> problems;
    QVector<Place> places;
    bool ok() const { return !pdf.isEmpty(); }
};

struct Options {
    QString baseDir;     // where pictures are looked for
    bool byName = false; // only pictures of that folder, by their name (the text may have come from somebody else)
    bool draft = false;  // for a quick look while writing: no tags, no form fields, no source inside
};

Result write(const QString& source, const Options& options = {});

// The source that a PDF written in Yeria carries with it; empty: it was not written here
QString sourceOf(const PdfDocument& doc);
// The same, and its pictures are put in the folder
QString takeOut(const PdfDocument& doc, const QString& dir);

// The settings at the top of a source, and the text after them
struct Parts {
    QVector<QPair<QString, QString>> settings;
    QString body;
    int bodyLine = 1;  // of the source, where the text begins
    QString value(const QString& name, const QString& other = {}) const;
    void set(const QString& name, const QString& value);  // empty: it is taken out
};
Parts split(const QString& source);
QString join(const Parts& parts);

// What a careful reader would ask before the document is sent: places that were not filled in, defined words that are
// never used, clauses that are mentioned and are not there, a word written twice, a bracket that is not closed
QVector<Problem> review(const QString& source);

QString hebrewNumber(int n);  // 1: א, 15: טו, 16: טז, 344: שמד

// The beginning of a new document, with explanations in the language of the program
struct Template {
    QString id, name, source;
};
QVector<Template> templates(const QString& language);  // "he", "en"
QString help();  // all the signs, in English

}  // namespace compose
}  // namespace yeria
