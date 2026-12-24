// Yeria - corrections that somebody marked on the PDF (core/Proof.h), found again in the text that it was written from
// (core/Compose.h), so that they can be carried out there with one click.
#pragma once

#include "core/Compose.h"
#include "core/Proof.h"

namespace yeria::compose {

struct Correction {
    int from = -1, to = -1;  // in the body of the source; -1: the place was not found
    QString put;             // what stands there afterwards
    bool sure = false;       // false: the same words are there more than once, and this is the likely place
    bool change = false;     // false: a remark, that a person has to deal with
};

// `places` and `clauses`: of the same source, as it was typeset. `firstLine`: the line of the source where the body begins
QVector<Correction> locate(const QString& body, int firstLine, const QVector<Place>& places, const QVector<Clause>& clauses, const QVector<proof::Comment>& comments);

}  // namespace yeria::compose
