// Yeria - scanning paper straight into a PDF, like Acrobat's "Create PDF from Scanner".
// Uses Windows Image Acquisition (WIA), which every scanner driver for Windows supports, and its
// own scan window (choose colour or black and white, preview, then Scan).
#pragma once

#include <QString>

namespace yeria::scanner {

enum class Outcome { Scanned, Cancelled, Failed };

// Shows the Windows scan window and saves the scanned page as a PNG file at `imagePath`.
// The first call asks which scanner to use when there are several; later calls use the same one.
// `error` gets a message for people when the outcome is Failed (no scanner, scanner busy, ...).
Outcome scanPage(const QString& imagePath, QString* error);

}  // namespace yeria::scanner
