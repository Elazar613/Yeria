// Yeria - what a symbol on a page really is.
// Formula editors and old symbol fonts keep a sign under the code of an ordinary letter ("X" that is
// drawn as Ω), or under a private code that no other program knows. Copied text, search and the Word
// file then have the wrong letter. The sign is recognized here by the known tables of the Symbol and
// Wingdings fonts, and otherwise by its shape: mathematics, Greek, arrows, check marks and bullets.
#pragma once

#include <QHash>
#include <QPair>
#include <QString>

#include <fpdf_edit.h>
#include <fpdf_text.h>
#include <fpdfview.h>

namespace yeria {

// Keeps what it has already recognized; make one for each page (fonts live as long as the page's
// document). Call with the PDFium lock held.
class SymbolReader {
public:
    // What letter `index` of the page's text looks like; `code` (what the file says it is) when that
    // is what it is, or when there is nothing certain to say.
    char32_t read(FPDF_TEXTPAGE page, int index, char32_t code);

    // Hebrew fonts may keep each bracket under the code of its pair ("(" is drawn as ")"): does this one?
    static bool bracketIsTurned(FPDF_FONT font, char32_t bracket);

private:
    struct Font {
        QString name;
        bool symbols = false;  // a font of signs, by its name
        bool honest = false;   // but its letters look like themselves (Cambria Math)
    };
    QHash<FPDF_FONT, Font> m_fonts;
    FPDF_PAGEOBJECT m_plain = nullptr;  // the last object seen in a font that is not of signs
    QHash<QPair<FPDF_FONT, char32_t>, char32_t> m_known;
};

}  // namespace yeria
