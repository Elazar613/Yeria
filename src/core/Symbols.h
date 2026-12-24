// Yeria - what a symbol on a page really is.
// Formula editors and old symbol fonts keep a sign under the code of an ordinary letter ("X" that is
// drawn as Ω), or under a private code that no other program knows. Copied text, search and the Word
// file then have the wrong letter. The sign is recognized here by the known tables of the Symbol and
// Wingdings fonts, and otherwise by its shape: mathematics, Greek, arrows, check marks and bullets.
#pragma once

#include <QHash>
#include <QPair>
#include <QRectF>
#include <QString>

#include <functional>

#include <fpdf_edit.h>
#include <fpdf_text.h>
#include <fpdfview.h>

namespace yeria {

// Keeps what it has already recognized; make one for each page (fonts live as long as the page's
// document). Call with the PDFium lock held.
class SymbolReader {
public:
    // With the page, digits are checked too: some files say that a "4" is a "1", and "section 24" would be
    // read "section 21". (`toView`: from PDF coordinates to points of the page as it is seen.)
    SymbolReader() = default;
    SymbolReader(FPDF_PAGE page, std::function<QRectF(const QRectF&)> toView) : m_page(page), m_toView(std::move(toView)) {}
    // What letter `index` of the page's text looks like; `code` (what the file says it is) when that
    // is what it is, or when there is nothing certain to say.
    char32_t read(FPDF_TEXTPAGE page, int index, char32_t code);

    // Is the page written in an old Hebrew font (its letters kept under other codes)?
    bool oldHebrewPage(FPDF_TEXTPAGE page);
    // Is this vowel point drawn as a letter of its own? (Old Mac fonts: it stands under its letter by its place.)
    static bool isPoint(char32_t sign) { return sign >= 0x05B0 && sign <= 0x05C7 && sign != 0x05BE; }
    // Hebrew fonts may keep each bracket under the code of its pair ("(" is drawn as ")"): does this one?
    static bool bracketIsTurned(FPDF_FONT font, char32_t bracket);

private:
    struct Font {
        QString name;
        bool symbols = false;  // a font of signs, by its name
        bool honest = false;   // but its letters look like themselves (Cambria Math)
    };
    // Old Hebrew fonts keep the letters under other codes: Windows' places are "\u00E0".."\u00FA", a Mac's
    // "\u2021".."\u02D9" with its own punctuation, digits and vowel points. Seen from the whole page.
    char32_t oldHebrew(FPDF_TEXTPAGE page, int index, char32_t code);
    char32_t sign(FPDF_TEXTPAGE page, int index, char32_t code);
    char32_t digit(FPDF_TEXTPAGE page, int index, char32_t code);
    FPDF_PAGE m_page = nullptr;
    std::function<QRectF(const QRectF&)> m_toView;
    struct Digit {
        double width = 0, height = 0;  // of its outline, for a size of 1
        bool itself = false;           // the outline is this digit
        int checked = 0;               // drawn and found right, one after the other
    };
    QHash<QPair<FPDF_FONT, char32_t>, Digit> m_digits;
    int m_old = -1;  // -1: not looked at yet, 0: no, 1: Windows' places, 2: a Mac's
    QHash<FPDF_FONT, int> m_kind;  // the same for each font of the page (0: the font of its English words)
    QHash<FPDF_FONT, Font> m_fonts;
    FPDF_PAGEOBJECT m_plain = nullptr;  // the last object seen in a font that is not of signs
    QHash<QPair<FPDF_FONT, char32_t>, char32_t> m_known;
};

}  // namespace yeria
