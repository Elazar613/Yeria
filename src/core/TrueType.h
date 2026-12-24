// Yeria - just enough of TrueType to embed a font in a PDF: metrics for the font descriptor,
// glyph widths, the Unicode cmap, and a subset (unused glyphs emptied, so the file stays small).
#pragma once

#include "core/FontRights.h"

#include <QByteArray>
#include <QHash>
#include <QSet>
#include <QString>
#include <QVector>

namespace yeria::ttf {

struct Font {
    QByteArray data;
    bool valid = false;
    int unitsPerEm = 1000;
    int xMin = 0, yMin = 0, xMax = 0, yMax = 0;
    int ascent = 0, descent = 0, capHeight = 0;
    double italicAngle = 0;
    bool fixedPitch = false;
    bool symbolic = false;    // has a (3,0) symbol cmap and no (3,1) Unicode one
    int numGlyphs = 0;
    FontRight right = FontRight::Free;  // may it be put in a PDF?
    QString postScriptName;
    QString familyName;  // "Arial", for people

    int glyphFor(uint unicode) const;  // 0 when missing
    int advance(int glyph) const;      // font units
    int width1000(int glyph) const { return unitsPerEm ? int(advance(glyph) * 1000.0 / unitsPerEm + 0.5) : 0; }

    QHash<uint, int> cmap;  // Unicode (or symbol code) -> glyph
    QVector<int> advances;
};

Font parse(const QByteArray& data);
// A copy of the font with only the glyphs in `keep` (and the parts of kept composite glyphs).
// Without `renumber` the other glyphs are left empty and every glyph keeps its number (needed when
// the PDF names glyphs by number); with it, the kept glyphs are numbered 0, 1, 2... and the font
// is much smaller (fine when the PDF finds glyphs through the cmap). Tables a PDF does not need
// are dropped.
QByteArray subset(const Font& font, QSet<int> keep, bool renumber = false);

}  // namespace yeria::ttf
