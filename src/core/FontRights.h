// Yeria - may a font be put inside a PDF?
// The maker of a font says it in the font itself (fsType in its OS/2 table). The OpenType specification and the
// terms of the Windows fonts ask programs to respect it.
#pragma once

#include <QByteArray>
#include <QFont>

namespace yeria {

enum class FontRight {
    Free,       // yes, also only the letters that are used
    WholeOnly,  // only the whole font
    Forbidden
};

FontRight fontRight(quint16 fsType);
FontRight fontRight(const QFont& font);  // of an installed font

// The font itself when it may be written into a PDF as only the letters in use (as Qt does); else one of Windows'
// own that may, of the same kind.
QFont embeddable(const QFont& font);

}  // namespace yeria
