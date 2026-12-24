// Yeria - a list of fonts for writing into a PDF: a font whose maker does not allow it is not taken.
#pragma once

#include "core/FontRights.h"

#include <QCoreApplication>
#include <QFontComboBox>
#include <QMessageBox>

namespace yeria {

// (call it before connecting anything else to the list)
inline void onlyEmbeddable(QFontComboBox* list) {
    list->setProperty("lastAllowed", QStringLiteral("Arial"));
    QObject::connect(list, &QFontComboBox::currentFontChanged, list, [list](const QFont& f) {
        if (fontRight(f) == FontRight::Free) {
            list->setProperty("lastAllowed", f.family());
            return;
        }
        const QString last = list->property("lastAllowed").toString();
        list->setCurrentFont(QFont(last));
        QMessageBox::information(list, QCoreApplication::translate("FontChoice", "Font"),
                                 QCoreApplication::translate("FontChoice", "The maker of the font \"%1\" does not allow putting it inside files, so \"%2\" is used.")
                                     .arg(f.family(), last));
    });
}

}  // namespace yeria
