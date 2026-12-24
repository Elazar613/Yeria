// Yeria - formulas, electronic symbols and graphs for documents that are written in Yeria (core/Compose.h).
//
// Everything is drawn as lines and real letters, so it stays sharp at any size and its words can be found.
#pragma once

#include <QColor>
#include <QFont>
#include <QPainter>
#include <QString>
#include <QStringList>

#include <memory>

namespace yeria::drawing {

// ---- formulas: "V_{TH} = V_{CC} \frac{R_2}{R_1 + R_2}". Known words: \frac{a}{b} \sqrt{a} _{low} ^{high} \text{upright}
// \cdot \times \approx \le \ge \ne \pm \infty \pi \Omega \mu \Delta \alpha \beta \theta \omega \sum \parallel \rightarrow \quad
class Formula {
public:
    // sizes are in the units of the device it is measured for
    static std::shared_ptr<Formula> parse(const QString& text, const QFont& font, QPaintDevice* device);
    virtual ~Formula() = default;
    double width = 0, ascent = 0, descent = 0;
    double lean = 0;  // by how much its top leans over its place (an italic V)
    virtual void draw(QPainter& p, double x, double baseline) const = 0;
};
QString formulaAsText(const QString& text);  // for screen readers and for searching

// ---- drawings, one command in a line, in points from the top left ("#" begins a remark):
//   size W H
//   color blue | red | green | orange | grey | ink | #rrggbb        (for what follows)
//   line x y x y ...  [w=1.8] [dash]          arrow x y x y [both]      rect x y w h [fill=#..] [r=6]    circle x y r [fill=..]
//   dot x y           text x y [l|m|r] [size=13] [bold] [math] words    curve x y x y ...
//   resistor x y length [h] [left] [name=R_1] [value=10 kΩ]             capacitor x y length [left] [name=C] [value=..]
//   ground x y        supply x y [words]      terminal x y [r] words
//   comparator x y size [minus-on-top]        npn x y [words]           pnp x y [words]
//   nmos x y [words]  pmos x y [words]        diode x y length [up] [led] [zener]
//   battery x y length                        source x y [words]        block x y w h words
//   and gates: and | or | not | xor | nand | nor  x y size
//   plot x y w h x0 x1 y0 y1                  begins a graph; then, in the quantities of its axes:
//     axes X-NAME | Y-NAME                    xticks 0 5=five 10        yticks ...
//     curve expression [from=] [to=] [w=] [dash]     points x,y x,y ...     level y [words]     vline x       band y0 y1 #colour
//     label x y [l|m|r] words                 mark x y
struct Problem {
    int line = 0;
    QString text;
};
QSizeF size(const QString& code);  // points
// Paints with one unit of the painter as one point. Returns what could not be understood.
QVector<Problem> paint(QPainter& p, const QString& code, const QFont& font);

// The names of the commands with an example each, for the "Insert symbol" window
struct Sample {
    QString name, code;
    QSizeF size;
};
QVector<Sample> samples();

// "sin(2*pi*x) + 0.5": numbers, x (or t), + - * / ^, brackets, pi, e and the usual functions. False: not understood
bool evaluate(const QString& expression, double x, double* value);

}  // namespace yeria::drawing
