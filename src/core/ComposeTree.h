// Yeria - a document as it was read from its text (core/Compose.h): paragraphs, headings, items, tables. The typesetter makes
// pages of it, and core/ComposeDoc.h what a person writes on.
#pragma once

#include "core/Compose.h"

#include <QColor>
#include <QMap>
#include <QMarginsF>
#include <QSizeF>
#include <QString>
#include <QVector>

namespace yeria::compose {

namespace tree {

using Opts = QMap<QString, QString>;

Opts parseOpts(const QString& s);   // key=value key="two words" flag
bool yes(const QString& v, bool other = false);
double points(const QString& length, double other = 0);  // "40mm", "4cm", "12pt", "40" (millimetres)

struct Paper {  // points
    QSizeF size;
    QMarginsF margins;
};
Paper paper(const Opts& settings);

struct Look {
    bool bold = false, italic = false, underline = false;
    bool light = false;  // not bold, inside a bold paragraph
    double size = 0;     // points; 0: as around it
    QColor color;
    QString font;
};

struct Span {
    enum Kind { Text, Math, Note, Object, Break } kind = Text;
    QString text;    // of an object: its name (field, check, digits, line, cell)
    Look look;
    QString link;    // #place or https://...
    Opts opts;
    QString ref;     // the name of a clause: the text is its number
};
using Spans = QVector<Span>;

struct Cell {
    Spans spans;
    Opts opts;
    int cols = 1, rows = 1;
};

struct Block {
    enum Kind { Paragraph, Heading, Item, Table, Formula, Picture, Drawing, Group, PageBreak, Rule, Toc, Space, Lines, Columns } kind = Paragraph;
    int line = 0, level = 0;
    Spans spans;
    QString text;      // the marker of an item, the code of a drawing, the file of a picture, the kind of a group
    Opts opts;
    QVector<QVector<Cell>> rows;
    QVector<int> rowLines;
    int headRows = 0;
    QString columnAligns;  // l c r or space, one for each column
    QVector<Block> children;
};

QVector<Block> read(const QString& source, Opts* settings, QVector<Problem>* problems = nullptr);
Spans readInline(const QString& text);

}  // namespace tree
}  // namespace yeria::compose
