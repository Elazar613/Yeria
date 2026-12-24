#include "core/FontRights.h"

#include <QFontInfo>
#include <QHash>
#include <QMutex>
#include <QRawFont>

namespace yeria {

FontRight fontRight(quint16 fsType) {
    // bits 1-3: restricted, preview and print, editable. When several are set, the least strict counts.
    if ((fsType & 0x0002) && !(fsType & 0x000C)) return FontRight::Forbidden;
    if (fsType & 0x0200) return FontRight::Forbidden;  // only its bitmaps
    if (fsType & 0x0100) return FontRight::WholeOnly;
    return FontRight::Free;
}

FontRight fontRight(const QFont& font) {
    static QHash<QString, FontRight> known;
    static QMutex mutex;
    const QString key = font.family() + QLatin1Char('|') + QString::number(font.weight()) + (font.italic() ? QStringLiteral("i") : QString());
    {
        QMutexLocker lock(&mutex);
        const auto it = known.constFind(key);
        if (it != known.cend()) return it.value();
    }
    QFont f = font;
    f.setPixelSize(20);  // (the size does not matter, but a font of size 0 is not valid)
    const QByteArray os2 = QRawFont::fromFont(f).fontTable("OS/2");
    const FontRight r = os2.size() >= 10 ? fontRight(quint16(quint8(os2[8]) << 8 | quint8(os2[9]))) : FontRight::Free;
    QMutexLocker lock(&mutex);
    known.insert(key, r);
    return r;
}

QFont embeddable(const QFont& font) {
    if (fontRight(font) == FontRight::Free) return font;
    QFont other = font;
    other.setFamilies({font.styleHint() == QFont::Serif || font.family().contains(QLatin1String("serif"), Qt::CaseInsensitive) ? QStringLiteral("Times New Roman")
                                                                                                                                : QStringLiteral("Arial")});
    return other;
}

}  // namespace yeria
