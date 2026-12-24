#include "core/Drawing.h"

#include "core/FontRights.h"

#include <QCoreApplication>
#include <QFontDatabase>
#include <QHash>
#include <QPainterPath>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>

namespace yeria::drawing {

namespace {

const QHash<QString, QString>& words() {
    static const QHash<QString, QString> w{
        {"cdot", "·"}, {"times", "×"}, {"div", "÷"}, {"approx", "≈"}, {"le", "≤"}, {"ge", "≥"}, {"ne", "≠"}, {"pm", "±"}, {"infty", "∞"}, {"pi", "π"}, {"Omega", "Ω"},
        {"omega", "ω"}, {"mu", "µ"}, {"Delta", "Δ"}, {"delta", "δ"}, {"alpha", "α"}, {"beta", "β"}, {"gamma", "γ"}, {"theta", "θ"}, {"lambda", "λ"}, {"phi", "φ"}, {"tau", "τ"},
        {"sigma", "σ"}, {"eta", "η"}, {"rho", "ρ"}, {"epsilon", "ε"}, {"parallel", "∥"}, {"rightarrow", "→"}, {"Rightarrow", "⇒"}, {"leftarrow", "←"}, {"degree", "°"},
        {"quad", QStringLiteral(" ")}, {"sum", "∑"}, {"int", "∫"}, {"partial", "∂"}, {"in", "∈"}, {"cap", "∩"}, {"cup", "∪"}, {"wedge", "∧"}, {"vee", "∨"}, {"oplus", "⊕"}, {"neg", "¬"},
        {"ln", "ln"}, {"log", "log"}, {"sin", "sin"}, {"cos", "cos"}, {"tan", "tan"}, {"max", "max"}, {"min", "min"}, {"lim", "lim"}, {"exp", "exp"}};
    return w;
}

QFont mathFont(const QFont& base, bool italic) {
    static const bool cambria = QFontDatabase::hasFamily(QStringLiteral("Cambria"));
    QFont f(cambria ? QStringLiteral("Cambria") : QStringLiteral("Times New Roman"));
    f.setPointSizeF(base.pointSizeF());
    f.setItalic(italic);
    f.setBold(base.bold());
    f.setHintingPreference(QFont::PreferNoHinting);
    return embeddable(f);
}
QFont scaled(QFont f, double k) {
    f.setPointSizeF(f.pointSizeF() * k);
    return f;
}

using Box = std::shared_ptr<Formula>;

struct Letters : Formula {
    QString s;
    QFont f;
    double lead = 0;
    Letters(const QString& text, const QFont& font, QPaintDevice* d, bool operatorSpace = false) : s(text), f(font) {
        const QFontMetricsF m(f, d);
        width = m.horizontalAdvance(s);
        // (an italic letter leans over its place)
        if (f.italic() && !s.isEmpty()) {
            const double w = std::max(width, m.boundingRect(s).right() + m.averageCharWidth() * 0.06);
            lean = w - width;
            width = w;
        }
        if (operatorSpace) lead = m.averageCharWidth() * 0.5, width += 2 * lead;
        ascent = m.ascent() * 0.82;
        descent = m.descent() * 0.85;
    }
    void draw(QPainter& p, double x, double y) const override {
        p.setFont(f);
        p.drawText(QPointF(x + lead, y), s);
    }
};

struct Row : Formula {
    std::vector<Box> parts;
    void add(Box b) {
        if (!b) return;
        width += b->width;
        ascent = std::max(ascent, b->ascent);
        descent = std::max(descent, b->descent);
        parts.push_back(std::move(b));
    }
    void draw(QPainter& p, double x, double y) const override {
        for (const Box& b : parts) {
            b->draw(p, x, y);
            x += b->width;
        }
    }
};

struct Script : Formula {
    Box base, low, high;
    double down = 0, up = 0, gap = 0;
    Script(Box b, Box l, Box h, double em) : base(std::move(b)), low(std::move(l)), high(std::move(h)) {
        gap = em * 0.04;
        down = em * 0.18;
        up = em * 0.38;
        width = base->width + gap + std::max(low ? low->width - base->lean : 0, high ? high->width : 0) + em * 0.03;
        ascent = std::max(base->ascent, high ? up + high->ascent : 0);
        descent = std::max(base->descent, low ? down + low->descent : 0);
    }
    void draw(QPainter& p, double x, double y) const override {
        base->draw(p, x, y);
        if (low) low->draw(p, x + base->width - base->lean + gap, y + down);
        if (high) high->draw(p, x + base->width + gap, y - up);
    }
};

struct Fraction : Formula {
    Box top, bottom;
    double axis, line, gap;
    Fraction(Box a, Box b, double em) : top(std::move(a)), bottom(std::move(b)) {
        axis = em * 0.26;
        line = em * 0.055;
        gap = em * 0.10;
        width = std::max(top->width, bottom->width) + em * 0.35;
        ascent = axis + line / 2 + gap + top->descent + top->ascent;
        descent = -axis + line / 2 + gap + bottom->ascent + bottom->descent;
    }
    void draw(QPainter& p, double x, double y) const override {
        top->draw(p, x + (width - top->width) / 2, y - axis - line / 2 - gap - top->descent);
        bottom->draw(p, x + (width - bottom->width) / 2, y - axis + line / 2 + gap + bottom->ascent);
        const double in = (width - std::max(top->width, bottom->width)) / 4;
        p.fillRect(QRectF(x + in, y - axis - line / 2, width - 2 * in, line), p.pen().color());
    }
};

struct Root : Formula {
    Box in;
    double sign, over, thick;
    Root(Box b, double em) : in(std::move(b)) {
        sign = em * 0.62;
        over = em * 0.12;
        thick = em * 0.055;
        width = sign + in->width + em * 0.08;
        ascent = in->ascent + over + thick;
        descent = in->descent;
    }
    void draw(QPainter& p, double x, double y) const override {
        QPainterPath path;
        const double top = y - ascent + thick / 2, h = ascent + descent;
        path.moveTo(x + sign * 0.10, y - h * 0.18);
        path.lineTo(x + sign * 0.30, y - h * 0.26);
        path.lineTo(x + sign * 0.58, y + descent * 0.85);
        path.lineTo(x + sign * 0.98, top);
        path.lineTo(x + width, top);
        p.save();
        p.setPen(QPen(p.pen().color(), thick, Qt::SolidLine, Qt::FlatCap, Qt::MiterJoin));
        p.setBrush(Qt::NoBrush);
        p.drawPath(path);
        p.restore();
        in->draw(p, x + sign, y);
    }
};

struct Fence : Formula {  // brackets as tall as what is in them
    Box in;
    QChar open, close;
    double w, em;
    Fence(Box b, QChar o, QChar c, double e) : in(std::move(b)), open(o), close(c), w(e * 0.32), em(e) {
        width = in->width + 2 * w;
        ascent = in->ascent;
        descent = in->descent;
    }
    void side(QPainter& p, double x, double y, bool left, QChar c) const {
        const double t = y - ascent, b = y + descent, a = left ? x + w * 0.85 : x + w * 0.15, m = left ? x + w * 0.2 : x + w * 0.8;
        QPainterPath path;
        path.moveTo(a, t);
        if (c == '[' || c == ']') {
            path.lineTo(m, t);
            path.lineTo(m, b);
            path.lineTo(a, b);
        } else path.cubicTo(m, t + (b - t) * 0.25, m, b - (b - t) * 0.25, a, b);
        p.save();
        p.setPen(QPen(p.pen().color(), em * 0.06));
        p.setBrush(Qt::NoBrush);
        p.drawPath(path);
        p.restore();
    }
    void draw(QPainter& p, double x, double y) const override {
        side(p, x, y, true, open);
        in->draw(p, x + w, y);
        side(p, x + w + in->width, y, false, close);
    }
};

class Parser {
public:
    Parser(const QString& s, QPaintDevice* d) : m_s(s), m_d(d) {}
    Box row(const QFont& f, QChar until = {}) {
        auto r = std::make_shared<Row>();
        const double em = QFontMetricsF(f, m_d).height() * 0.78;
        const QFontMetricsF fm(f, m_d);
        r->ascent = fm.ascent() * 0.75;
        r->descent = fm.descent() * 0.6;
        while (m_i < m_s.size()) {
            const QChar c = m_s[m_i];
            if (!until.isNull() && c == until) {
                ++m_i;
                break;
            }
            Box b = atom(f, em);
            if (!b) continue;
            Box low, high;
            while (m_i < m_s.size() && (m_s[m_i] == '_' || m_s[m_i] == '^')) {
                const bool isLow = m_s[m_i++] == '_';
                (isLow ? low : high) = argument(scaled(f, 0.68), isLow);
            }
            if (low || high) b = std::make_shared<Script>(b, low, high, em);
            r->add(b);
        }
        return r;
    }

private:
    Box argument(const QFont& f, bool upright) {
        while (m_i < m_s.size() && m_s[m_i].isSpace()) ++m_i;
        if (m_i < m_s.size() && m_s[m_i] == '{') {
            ++m_i;
            // the name of a quantity (REF, TH, 1) is upright; what is computed (n, 2n) is not
            if (upright) {
                const qsizetype e = m_s.indexOf('}', m_i);
                const QString t = e < 0 ? QString() : m_s.mid(m_i, e - m_i);
                if (!t.isEmpty() && !t.contains('\\') && !t.contains('_') && !t.contains('^')) {
                    m_i = int(e) + 1;
                    return std::make_shared<Letters>(t, mathFont(f, false), m_d);
                }
            }
            return row(f, '}');
        }
        const QString one = m_i < m_s.size() ? QString(m_s[m_i++]) : QString();
        return std::make_shared<Letters>(one, mathFont(f, !upright && one.size() == 1 && one[0].isLetter()), m_d);
    }
    Box atom(const QFont& f, double em) {
        const QChar c = m_s[m_i];
        if (c.isSpace()) {
            ++m_i;
            return nullptr;
        }
        if (c == '{') {
            ++m_i;
            return row(f, '}');
        }
        if (c == '\\') {
            int e = ++m_i;
            while (e < m_s.size() && m_s[e].isLetter()) ++e;
            const QString w = m_s.mid(m_i, e - m_i);
            m_i = e;
            if (w.isEmpty()) return m_i < m_s.size() ? std::make_shared<Letters>(QString(m_s[m_i++]), mathFont(f, false), m_d) : nullptr;
            if (w == QLatin1String("frac")) {
                const QFont in = m_depth++ > 0 ? scaled(f, 0.75) : f;
                Box a = argument(in, false), b = argument(in, false);
                --m_depth;
                return std::make_shared<Fraction>(a, b, em);
            }
            if (w == QLatin1String("sqrt")) return std::make_shared<Root>(argument(f, false), em);
            if (w == QLatin1String("text")) {
                if (m_i >= m_s.size() || m_s[m_i] != '{') return nullptr;
                const qsizetype end = m_s.indexOf('}', m_i);
                const QString t = m_s.mid(m_i + 1, end < 0 ? -1 : end - m_i - 1);
                m_i = end < 0 ? int(m_s.size()) : int(end) + 1;
                return std::make_shared<Letters>(t, mathFont(f, false), m_d);
            }
            const QString sign = words().value(w, w);
            const bool op = sign.size() == 1 && QStringLiteral("·×÷≈≤≥≠±∥→⇒←∈∩∪∧∨⊕").contains(sign);
            const bool greek = sign.size() == 1 && sign[0].isLetter() && sign[0].isLower() && sign != QLatin1String("µ");
            return std::make_shared<Letters>(sign, mathFont(sign == QLatin1String("∑") ? scaled(f, 1.3) : f, greek), m_d, op);
        }
        if (c == '(' || c == '[') {
            ++m_i;
            Box in = row(f, c == '(' ? ')' : ']');
            const QFontMetricsF fm(f, m_d);
            if (in->ascent < fm.ascent() * 1.05 && in->descent < fm.descent() * 1.3) {  // of the usual height: the letters themselves
                auto r = std::make_shared<Row>();
                r->add(std::make_shared<Letters>(QString(c), mathFont(f, false), m_d));
                r->add(in);
                r->add(std::make_shared<Letters>(c == '(' ? QStringLiteral(")") : QStringLiteral("]"), mathFont(f, false), m_d));
                return r;
            }
            return std::make_shared<Fence>(in, c, c == '(' ? ')' : ']', em);
        }
        ++m_i;
        if (c.isDigit() || c == '.' || c == ',') {
            QString n(c);
            while (m_i < m_s.size() && (m_s[m_i].isDigit() || ((m_s[m_i] == '.' || m_s[m_i] == ',') && m_i + 1 < m_s.size() && m_s[m_i + 1].isDigit()))) n += m_s[m_i++];
            // a number and its unit: "4 mA"
            static const QRegularExpression unit(QStringLiteral("^ ?(kΩ|MΩ|Ω|mV|kV|V/µs|V|mA|µA|nA|A|nF|pF|µF|mH|H|ms|µs|ns|s|kHz|MHz|Hz|mW|W|%|°C|dB|lux|mm|cm|m|kg|g)(?![A-Za-z_^{])"));
            const auto m = unit.match(m_s.mid(m_i));
            if (m.hasMatch()) {
                m_i += int(m.capturedLength());
                n += (m.captured(1) == QLatin1String("%") ? QString() : QStringLiteral(" ")) + m.captured(1);
            }
            return std::make_shared<Letters>(n, mathFont(f, false), m_d);
        }
        const QString s = c == '-' ? QStringLiteral("−") : c == '*' ? QStringLiteral("·") : QString(c);
        const bool op = QStringLiteral("+−=<>·×÷≈≤≥≠±∥→∧∨").contains(s);
        return std::make_shared<Letters>(s, mathFont(f, c.isLetter() && c.unicode() < 0x250), m_d, op);
    }
    QString m_s;
    QPaintDevice* m_d;
    int m_i = 0, m_depth = 0;
};

// ------------------------------------------------------------------ expressions
class Expression {
public:
    Expression(const QString& s, double x) : m_s(s), m_x(x) {}
    bool run(double* v) {
        *v = sum();
        blank();
        return m_ok && m_i == m_s.size();
    }

private:
    void blank() {
        while (m_i < m_s.size() && m_s[m_i].isSpace()) ++m_i;
    }
    bool take(QChar c) {
        blank();
        if (m_i < m_s.size() && m_s[m_i] == c) return ++m_i, true;
        return false;
    }
    double sum() {
        double v = product();
        for (;;) {
            if (take('+')) v += product();
            else if (take('-')) v -= product();
            else return v;
        }
    }
    double product() {
        double v = sign();
        for (;;) {
            if (take('*')) v *= sign();
            else if (take('/')) v /= sign();
            else return v;
        }
    }
    double sign() { return take('-') ? -sign() : power(); }
    double power() {
        const double v = value();
        return take('^') ? std::pow(v, sign()) : v;
    }
    double value() {
        blank();
        if (m_i >= m_s.size() || ++m_steps > 500) return m_ok = false, 0;
        if (take('(')) {
            const double v = sum();
            m_ok = take(')') && m_ok;
            return v;
        }
        int e = m_i;
        if (m_s[m_i].isDigit() || m_s[m_i] == '.') {
            while (e < m_s.size() && (m_s[e].isDigit() || m_s[e] == '.')) ++e;
            bool ok = false;
            const double v = m_s.mid(m_i, e - m_i).toDouble(&ok);
            m_i = e;
            m_ok = m_ok && ok;
            return v;
        }
        while (e < m_s.size() && m_s[e].isLetterOrNumber()) ++e;
        const QString w = m_s.mid(m_i, e - m_i);
        if (w.isEmpty()) return m_ok = false, 0;
        m_i = e;
        if (w == QLatin1String("x") || w == QLatin1String("t")) return m_x;
        if (w == QLatin1String("pi")) return M_PI;
        if (w == QLatin1String("e")) return M_E;
        if (!take('(')) return m_ok = false, 0;
        const double a = sum();
        const double b = take(',') ? sum() : 0;
        m_ok = take(')') && m_ok;
        static const QHash<QString, double (*)(double, double)> f{
            {"sin", [](double a, double) { return std::sin(a); }}, {"cos", [](double a, double) { return std::cos(a); }}, {"tan", [](double a, double) { return std::tan(a); }},
            {"exp", [](double a, double) { return std::exp(a); }}, {"ln", [](double a, double) { return std::log(a); }}, {"log", [](double a, double) { return std::log10(a); }},
            {"sqrt", [](double a, double) { return std::sqrt(a); }}, {"abs", [](double a, double) { return std::abs(a); }}, {"min", [](double a, double b) { return std::min(a, b); }},
            {"max", [](double a, double b) { return std::max(a, b); }}, {"mod", [](double a, double b) { return a - b * std::floor(a / b); }},
            {"step", [](double a, double) { return a > 0 ? 1.0 : 0.0; }},                                            // 1 when it is positive
            {"tri", [](double a, double) { return 1 - std::abs(2 * (a - std::floor(a)) - 1); }},                     // a triangle wave, 0 to 1
            {"square", [](double a, double) { return a - std::floor(a) < 0.5 ? 1.0 : 0.0; }}, {"floor", [](double a, double) { return std::floor(a); }}};
        const auto it = f.constFind(w);
        return it == f.cend() ? (m_ok = false, 0) : (*it)(a, b);
    }
    QString m_s;
    double m_x;
    int m_i = 0, m_steps = 0;
    bool m_ok = true;
};

// ------------------------------------------------------------------ drawings
QColor colorOf(const QString& s) {
    static const QHash<QString, QColor> c{{"ink", QColor("#1b2a3a")}, {"blue", QColor("#145aeb")}, {"red", QColor("#d6243a")}, {"green", QColor("#1d7a46")},
                                          {"orange", QColor("#d97706")}, {"grey", QColor("#6b7885")}, {"light", QColor("#dfe5ec")}, {"white", Qt::white}, {"black", Qt::black}};
    return c.contains(s) ? c[s] : QColor(s);
}

struct Pen {
    QPainter& p;
    QFont font;
    QColor ink = colorOf("ink");

    void stroke(const QColor& c, double w, bool dash = false, Qt::PenCapStyle cap = Qt::RoundCap) {
        QPen q(c, w, Qt::SolidLine, dash ? Qt::FlatCap : cap, Qt::RoundJoin);
        if (dash) q.setDashPattern({5 / w, 4 / w});
        p.setPen(q);
        p.setBrush(Qt::NoBrush);
    }
    void line(std::initializer_list<double> v, double w = 1.8, Qt::PenCapStyle cap = Qt::RoundCap) { line(QVector<double>(v), w, false, cap); }
    void line(const QVector<double>& v, double w = 1.8, bool dash = false, Qt::PenCapStyle cap = Qt::RoundCap) {
        QPolygonF q;
        for (int i = 0; i + 1 < v.size(); i += 2) q << QPointF(v[i], v[i + 1]);
        stroke(ink, w, dash, cap);
        p.drawPolyline(q);
    }
    void shape(const QPainterPath& path, const QColor& fill, double w = 1.8) {
        stroke(ink, w);
        p.setBrush(fill.isValid() ? QBrush(fill) : QBrush(Qt::NoBrush));
        p.drawPath(path);
    }
    void rect(double x, double y, double w, double h, const QColor& fill = {}, double r = 0, double sw = 1.8) {
        QPainterPath q;
        r > 0 ? q.addRoundedRect(QRectF(x, y, w, h), r, r) : q.addRect(QRectF(x, y, w, h));
        shape(q, fill, sw);
    }
    void circle(double x, double y, double r, const QColor& fill = {}, double w = 1.8) {
        QPainterPath q;
        q.addEllipse(QPointF(x, y), r, r);
        shape(q, fill, w);
    }
    void dot(double x, double y) { circle(x, y, 2.6, ink, 0.6); }
    void head(double x0, double y0, double x1, double y1, double size = 7) {
        const double a = std::atan2(y1 - y0, x1 - x0);
        QPainterPath q;
        q.moveTo(x1, y1);
        q.lineTo(x1 - size * std::cos(a - 0.4), y1 - size * std::sin(a - 0.4));
        q.lineTo(x1 - size * std::cos(a + 0.4), y1 - size * std::sin(a + 0.4));
        q.closeSubpath();
        shape(q, ink, 0.6);
    }
    void arrow(double x0, double y0, double x1, double y1, bool both = false, double size = 7, double w = 1.6) {
        line({x0, y0, x1, y1}, w);
        head(x0, y0, x1, y1, size);
        if (both) head(x1, y1, x0, y0, size);
    }
    // words, or a quantity with a lowered index (V_{REF})
    void text(double x, double y, const QString& s, double size = 13, QChar side = 'm', bool bold = false, bool math = false, QColor c = {}) {
        QFont f = font;
        f.setPointSizeF(size * 72.0 / p.device()->logicalDpiY());
        f.setBold(bold);
        f.setHintingPreference(QFont::PreferNoHinting);
        p.setPen(c.isValid() ? c : ink);
        if (math || s.contains(QLatin1String("_{")) || s.contains(QLatin1Char('\\'))) {
            const auto m = Formula::parse(s, f, p.device());
            m->draw(p, side == 'l' ? x : side == 'r' ? x - m->width : x - m->width / 2, y);
            return;
        }
        p.setFont(embeddable(f));
        const double w = QFontMetricsF(p.font(), p.device()).horizontalAdvance(s);
        p.drawText(QPointF(side == 'l' ? x : side == 'r' ? x - w : x - w / 2, y), s);
    }
};

struct Graph {
    QRectF box;
    double x0 = 0, x1 = 1, y0 = 0, y1 = 1;
    bool on = false;
    double X(double v) const { return box.left() + (v - x0) / (x1 - x0) * box.width(); }
    double Y(double v) const { return box.bottom() - (v - y0) / (y1 - y0) * box.height(); }
};

QStringList splitWords(const QString& line) {  // name=10 kΩ keeps its space: up to the next name= or the end
    QStringList out;
    static const QRegularExpression named(QStringLiteral("^(name|value)=(.*?)(?=\\s+(?:name|value)=|$)"));
    int i = 0;
    while (i < line.size()) {
        if (line[i].isSpace()) {
            ++i;
            continue;
        }
        const auto m = named.match(line.mid(i));
        if (m.hasMatch()) {
            out << m.captured(1) + '=' + m.captured(2).trimmed();
            i += int(m.capturedLength());
            continue;
        }
        int e = i;
        while (e < line.size() && !line[e].isSpace()) ++e;
        out << line.mid(i, e - i);
        i = e;
    }
    return out;
}

struct Args {
    QVector<double> n;       // the numbers at the beginning
    QHash<QString, QString> named;
    QSet<QString> flags;
    QString words;           // what is left
    double at(int i, double other = 0) const { return n.value(i, other); }
    double number(const char* key, double other) const {
        bool ok = false;
        const double v = named.value(QLatin1String(key)).toDouble(&ok);
        return ok ? v : other;
    }
};

Args argsOf(const QString& rest, const QSet<QString>& flags, int most) {
    Args a;
    QStringList words;
    bool numbers = true;
    for (const QString& w : splitWords(rest)) {
        bool ok = false;
        const double v = w.toDouble(&ok);
        const qsizetype eq = w.indexOf('=');
        static const QSet<QString> keys{"name", "value", "w", "fill", "r", "size", "from", "to"};
        if (numbers && ok && a.n.size() < most) a.n << v;
        else if (eq > 0 && keys.contains(w.left(eq)) && words.isEmpty()) a.named.insert(w.left(eq), w.mid(eq + 1)), numbers = false;
        else if (words.isEmpty() && flags.contains(w)) a.flags << w, numbers = false;
        else words << w, numbers = false;
    }
    a.words = words.join(' ');
    return a;
}

}  // namespace

std::shared_ptr<Formula> Formula::parse(const QString& text, const QFont& font, QPaintDevice* device) { return Parser(text, device).row(font); }

QString formulaAsText(const QString& text) {
    QString s = text;
    static const QRegularExpression frac(QStringLiteral("\\\\frac\\{((?:[^{}]|\\{[^{}]*\\})*)\\}\\{((?:[^{}]|\\{[^{}]*\\})*)\\}")), sqrt(QStringLiteral("\\\\sqrt\\{((?:[^{}]|\\{[^{}]*\\})*)\\}")),
        plain(QStringLiteral("\\\\text\\{([^}]*)\\}")), word(QStringLiteral("\\\\([A-Za-z]+)"));
    for (int k = 0; k < 6 && s.contains(frac); ++k) s.replace(frac, QStringLiteral("(\\1)/(\\2)"));
    s.replace(sqrt, QStringLiteral("√(\\1)")).replace(plain, QStringLiteral("\\1"));
    for (auto m = word.match(s); m.hasMatch(); m = word.match(s)) s.replace(m.capturedStart(), m.capturedLength(), words().value(m.captured(1), m.captured(1)));
    return s.remove('{').remove('}').remove('_').simplified();
}

bool evaluate(const QString& expression, double x, double* value) { return Expression(expression, x).run(value) && std::isfinite(*value); }

QSizeF size(const QString& code) {
    static const QRegularExpression re(QStringLiteral("^\\s*size\\s+([\\d.]+)\\s+([\\d.]+)"), QRegularExpression::MultilineOption);
    const auto m = re.match(code);
    return m.hasMatch() ? QSizeF(std::clamp(m.captured(1).toDouble(), 10.0, 3000.0), std::clamp(m.captured(2).toDouble(), 10.0, 3000.0)) : QSizeF(400, 200);
}

QVector<Problem> paint(QPainter& painter, const QString& code, const QFont& font) {
    QVector<Problem> bad;
    Pen d{painter, font};
    Graph g;
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    const QColor soft("#f3f7ff");
    int number = 0;
    for (const QString& raw : code.split('\n')) {
        ++number;
        QString line = raw.trimmed();
        if (line.isEmpty() || line.startsWith('#')) continue;
        const qsizetype cut = line.indexOf(' ');
        const QString cmd = cut < 0 ? line : line.left(cut), rest = cut < 0 ? QString() : line.mid(cut + 1).trimmed();
        auto fail = [&](const QString& why) { bad << Problem{number, why}; };
        static const QSet<QString> flags{"l", "m", "r", "h", "left", "up", "led", "zener", "bold", "math", "dash", "both", "minus-on-top"};
        // ("supply 110 45 12 V": the third number is already a word)
        static const QHash<QString, int> counts{{"text", 2}, {"supply", 2}, {"terminal", 2}, {"npn", 2}, {"pnp", 2}, {"nmos", 2}, {"pmos", 2}, {"source", 2}, {"battery", 3}, {"block", 4}, {"level", 1}, {"label", 2}, {"span", 4}};
        const Args a = argsOf(rest, flags, counts.value(cmd, 100000));
        const double x = a.at(0), y = a.at(1);
        auto has = [&](const char* f) { return a.flags.contains(QLatin1String(f)); };
        const QChar side = has("l") ? 'l' : has("r") ? 'r' : 'm';
        const QString name = a.named.value(QStringLiteral("name")), value = a.named.value(QStringLiteral("value"));
        const QColor fill = a.named.contains(QStringLiteral("fill")) ? colorOf(a.named.value(QStringLiteral("fill"))) : QColor();

        if (cmd == QLatin1String("size")) continue;
        if (cmd == QLatin1String("color")) d.ink = colorOf(rest);
        // ---- inside a graph
        else if (cmd == QLatin1String("plot")) {
            if (a.n.size() < 8 || a.at(5) == a.at(4) || a.at(7) == a.at(6)) {
                fail(QCoreApplication::translate("Drawing", "plot needs 8 numbers: x y width height, and the ends of both axes"));
                continue;
            }
            g = {QRectF(x, y, a.at(2), a.at(3)), a.at(4), a.at(5), a.at(6), a.at(7), true};
            painter.fillRect(g.box, QColor("#fbfcfe"));
            d.ink = colorOf("ink");
        } else if (g.on && (cmd == QLatin1String("xticks") || cmd == QLatin1String("yticks"))) {
            const bool isX = cmd[0] == 'x';
            const QColor was = d.ink;
            for (const QString& t : rest.split(' ', Qt::SkipEmptyParts)) {
                const double v = t.section('=', 0, 0).toDouble();
                const QString s = t.contains('=') ? t.section('=', 1).replace('~', ' ') : t;
                d.ink = colorOf("light");
                if (isX) d.line({g.X(v), g.box.top(), g.X(v), g.box.bottom()}, 0.9);
                else d.line({g.box.left(), g.Y(v), g.box.right(), g.Y(v)}, 0.9);
                d.ink = QColor("#44515e");
                if (isX) d.text(g.X(v), g.box.bottom() + 15, s, 11);
                else d.text(g.box.left() - 6, g.Y(v) + 4, s, 11, 'r');
            }
            d.ink = was;
        } else if (g.on && cmd == QLatin1String("axes")) {
            const QString xn = rest.section('|', 0, 0).trimmed().replace('~', ' '), yn = rest.section('|', 1).trimmed().replace('~', ' ');
            const QColor was = d.ink;
            d.ink = colorOf("ink");
            d.arrow(g.box.left(), g.box.bottom(), g.box.left(), g.box.top() - 10);
            d.arrow(g.box.left(), g.box.bottom(), g.box.right() + 10, g.box.bottom());
            if (!xn.isEmpty()) d.text(g.box.right() + 14, g.box.bottom() + 4, xn, 13, 'l', false, true);
            if (!yn.isEmpty()) d.text(g.box.left(), g.box.top() - 16, yn, 13, 'm', false, true);
            d.ink = was;
        } else if (g.on && cmd == QLatin1String("curve")) {
            static const QRegularExpression opt(QStringLiteral("\\s+(from|to|w)=([-\\d.]+)|\\s+dash\\b"));
            QString e = rest;
            e.remove(opt);
            double from = g.x0, to = g.x1, w = 2.2, v = 0;
            for (auto it = opt.globalMatch(' ' + rest); it.hasNext();) {
                const auto m = it.next();
                if (m.captured(1) == QLatin1String("from")) from = m.captured(2).toDouble();
                if (m.captured(1) == QLatin1String("to")) to = m.captured(2).toDouble();
                if (m.captured(1) == QLatin1String("w")) w = m.captured(2).toDouble();
            }
            QVector<double> pts;
            bool any = false;
            const int steps = 1200;
            painter.save();
            painter.setClipRect(g.box.adjusted(-2, -3, 2, 3));
            for (int i = 0; i <= steps; ++i) {
                const double at = from + (to - from) * i / steps;
                if (evaluate(e, at, &v)) {
                    pts << g.X(at) << std::clamp(g.Y(v), g.box.top() - 500, g.box.bottom() + 500);
                    any = true;
                } else if (!pts.isEmpty()) {
                    d.line(pts, w, rest.contains(QLatin1String(" dash")), Qt::FlatCap);
                    pts.clear();
                }
            }
            if (!pts.isEmpty()) d.line(pts, w, rest.contains(QLatin1String(" dash")), Qt::FlatCap);
            painter.restore();
            if (!any) fail(QCoreApplication::translate("Drawing", "this expression is not understood: %1").arg(e));
        } else if (g.on && cmd == QLatin1String("points")) {
            QVector<double> pts;
            double w = 2.2;
            for (const QString& t : rest.split(' ', Qt::SkipEmptyParts)) {
                if (t.startsWith(QLatin1String("w="))) w = t.mid(2).toDouble();
                else if (t.contains(',')) pts << g.X(t.section(',', 0, 0).toDouble()) << g.Y(t.section(',', 1).toDouble());
            }
            d.line(pts, w, rest.contains(QLatin1String("dash")), Qt::FlatCap);
        } else if (g.on && cmd == QLatin1String("level")) {
            d.line({g.box.left(), g.Y(x), g.box.right(), g.Y(x)}, 1.3, true);
            if (!a.words.isEmpty()) d.text(has("l") ? g.box.left() + 4 : g.box.right() - 4, g.Y(x) - 5, a.words, 12, has("l") ? 'l' : 'r');
        } else if (g.on && cmd == QLatin1String("vline")) {
            d.line({g.X(x), g.box.top(), g.X(x), g.box.bottom() + a.at(1)}, 1.0, true);
        } else if (g.on && cmd == QLatin1String("band")) {
            painter.fillRect(QRectF(g.box.left(), g.Y(y), g.box.width(), g.Y(x) - g.Y(y)), colorOf(a.words));
        } else if (g.on && cmd == QLatin1String("label")) {
            d.text(g.X(x), g.Y(y), a.words, a.number("size", 12), side, has("bold"), has("math"));
        } else if (g.on && cmd == QLatin1String("span")) {  // an arrow with two heads between two places, with words over it
            d.arrow(g.X(x), g.Y(y), g.X(a.at(2)), g.Y(a.at(3)), true);
            if (!a.words.isEmpty()) d.text((g.X(x) + g.X(a.at(2))) / 2 + (x == a.at(2) ? 8 : 0), (g.Y(y) + g.Y(a.at(3))) / 2 - (x == a.at(2) ? -4 : 7), a.words, 13, x == a.at(2) ? 'l' : 'm', false, true);
        } else if (g.on && cmd == QLatin1String("mark")) {
            d.circle(g.X(x), g.Y(y), 4.5, Qt::white);
        } else if (cmd == QLatin1String("endplot")) {
            g.on = false;
        }
        // ---- plain shapes
        else if (cmd == QLatin1String("line")) d.line(a.n, a.number("w", 1.8), has("dash"));
        else if (cmd == QLatin1String("arrow")) d.arrow(x, y, a.at(2), a.at(3), has("both"), a.number("size", 7), a.number("w", 1.6));
        else if (cmd == QLatin1String("rect")) d.rect(x, y, a.at(2), a.at(3), fill, a.number("r", 0), a.number("w", 1.8));
        else if (cmd == QLatin1String("circle")) d.circle(x, y, a.at(2, 5), fill, a.number("w", 1.8));
        else if (cmd == QLatin1String("dot")) d.dot(x, y);
        else if (cmd == QLatin1String("text")) d.text(x, y, a.words, a.number("size", 13), side, has("bold"), has("math"));
        else if (cmd == QLatin1String("block")) {
            d.rect(x, y, a.at(2, 80), a.at(3, 40), fill.isValid() ? fill : QColor("#eef4ff"), 8);
            d.text(x + a.at(2, 80) / 2, y + a.at(3, 40) / 2 + 5, a.words, 14, 'm', true);
        }
        // ---- electronic symbols
        else if (cmd == QLatin1String("resistor")) {
            const double n = a.at(2, 48), lead = n * 0.18, body = n * 0.64, s = has("left") ? -1 : 1;
            if (has("h")) {
                d.line({x, y, x + lead, y});
                d.rect(x + lead, y - 7, body, 14, Qt::white);
                d.line({x + lead + body, y, x + n, y});
                if (!name.isEmpty()) d.text(x + n / 2, y - 13, name, 13, 'm', false, true);
                if (!value.isEmpty()) d.text(x + n / 2, y + 21, value, 11, 'm', false, false, colorOf("grey"));
            } else {
                d.line({x, y, x, y + lead});
                d.rect(x - 7, y + lead, 14, body, Qt::white);
                d.line({x, y + lead + body, x, y + n});
                if (!name.isEmpty()) d.text(x + 13 * s, y + n / 2 + (value.isEmpty() ? 4 : 0), name, 13, s > 0 ? 'l' : 'r', false, true);
                if (!value.isEmpty()) d.text(x + 13 * s, y + n / 2 + 15, value, 11, s > 0 ? 'l' : 'r', false, false, colorOf("grey"));
            }
        } else if (cmd == QLatin1String("capacitor")) {
            const double n = a.at(2, 40), m = y + n / 2, s = has("left") ? -1 : 1;
            d.line({x, y, x, m - 3.5});
            d.line({x, m + 3.5, x, y + n});
            d.line({x - 12, m - 3.5, x + 12, m - 3.5}, 2.6, Qt::FlatCap);
            d.line({x - 12, m + 3.5, x + 12, m + 3.5}, 2.6, Qt::FlatCap);
            if (!name.isEmpty()) d.text(x + 18 * s, m + (value.isEmpty() ? 4 : 0), name, 13, s > 0 ? 'l' : 'r', false, true);
            if (!value.isEmpty()) d.text(x + 18 * s, m + 15, value, 11, s > 0 ? 'l' : 'r', false, false, colorOf("grey"));
        } else if (cmd == QLatin1String("ground")) {
            d.line({x, y, x, y + 8});
            for (int i = 0; i < 3; ++i) d.line({x - 12 + i * 4.5, y + 8 + i * 5.0, x + 12 - i * 4.5, y + 8 + i * 5.0});
        } else if (cmd == QLatin1String("supply")) {
            d.line({x, y, x, y - 8});
            d.line({x - 10, y - 8, x + 10, y - 8}, 2.4);
            d.text(x, y - 14, a.words.isEmpty() ? QStringLiteral("V_{CC}") : a.words, 13, 'm', false, a.words.isEmpty() || a.words.contains('_'));
        } else if (cmd == QLatin1String("terminal")) {
            d.circle(x, y, 3.4, Qt::white);
            d.text(x + (has("r") ? 8 : -8), y + 4.5, a.words, 13, has("r") ? 'l' : 'r', false, true);
        } else if (cmd == QLatin1String("comparator")) {
            const double s = a.at(2, 60), h = s * 0.55, q = h / 2;
            QPainterPath t;
            t.moveTo(x, y - h);
            t.lineTo(x, y + h);
            t.lineTo(x + s, y);
            t.closeSubpath();
            d.shape(t, soft, 2.1);
            const double yp = has("minus-on-top") ? y + q : y - q, ym = has("minus-on-top") ? y - q : y + q;
            d.line({x + 6, yp, x + 14, yp}, 1.6);
            d.line({x + 10, yp - 4, x + 10, yp + 4}, 1.6);
            d.line({x + 6, ym, x + 14, ym}, 1.6);
        } else if (cmd == QLatin1String("npn") || cmd == QLatin1String("pnp")) {  // the base at (x, y), the collector up
            const double s = cmd == QLatin1String("npn") ? 1 : -1;                  // a PNP has its emitter up
            const double dir = has("left") ? -1 : 1;
            auto X = [&](double v) { return x + v * dir; };
            d.circle(X(20), y, 18, Qt::white);
            d.line({x, y, X(13), y});
            d.line({X(13), y - 10, X(13), y + 10}, 2.8, Qt::FlatCap);
            d.line({X(13), y - 4, X(27), y - 13, X(27), y - 26});
            d.line({X(13), y + 4, X(27), y + 13, X(27), y + 26});
            if (s > 0) d.head(X(13), y + 4, X(27), y + 13, 6);
            else d.head(X(27), y - 13, X(13), y - 4, 6);
            if (!a.words.isEmpty()) d.text(X(42), y + 5, a.words, 13, dir > 0 ? 'l' : 'r', false, true);
        } else if (cmd == QLatin1String("nmos") || cmd == QLatin1String("pmos")) {  // the gate at (x, y), the drain at (x+30, y-30)
            const bool pm = cmd == QLatin1String("pmos");
            d.line({x, y, x + (pm ? 9.0 : 14.0), y});
            if (pm) d.circle(x + 11.5, y, 2.6, Qt::white, 1.5);
            d.line({x + 14, y - 13, x + 14, y + 13}, 2.2, Qt::FlatCap);
            d.line({x + 20, y - 14, x + 20, y + 14}, 2.8, Qt::FlatCap);
            d.line({x + 20, y - 10, x + 34, y - 10, x + 34, y - 26});
            d.line({x + 20, y + 10, x + 34, y + 10, x + 34, y + 26});
            if (!a.words.isEmpty()) d.text(x + 44, y + 5, a.words, 13, 'l', false, true);
        } else if (cmd == QLatin1String("diode")) {
            const double n = a.at(2, 36), m = y + n / 2, k = has("up") ? -1 : 1;
            d.line({x, y, x, m - 7});
            d.line({x, m + 7, x, y + n});
            QPainterPath t;
            t.moveTo(x - 9, m - 7 * k);
            t.lineTo(x + 9, m - 7 * k);
            t.lineTo(x, m + 7 * k);
            t.closeSubpath();
            d.shape(t, has("led") ? QColor("#ffe3e3") : QColor(Qt::white));
            d.line({x - 9, m + 7 * k, x + 9, m + 7 * k}, 2.4);
            if (has("zener")) {
                d.line({x - 9, m + 7 * k, x - 12, m + 3 * k});
                d.line({x + 9, m + 7 * k, x + 12, m + 11 * k});
            }
            if (has("led")) {
                const QColor was = d.ink;
                d.ink = colorOf("red");
                for (int i : {0, 7}) d.arrow(x + 12, m - 2 + i, x + 22, m - 10 + i, false, 4.5, 1.2);
                d.ink = was;
            }
            if (!name.isEmpty()) d.text(x + 26, m + 4, name, 13, 'l', false, true);
        } else if (cmd == QLatin1String("battery")) {
            const double n = a.at(2, 80), m = y + n / 2;
            d.line({x, y, x, m - 12});
            d.line({x, m + 12, x, y + n});
            d.line({x - 14, m - 12, x + 14, m - 12}, 2.4);
            d.line({x - 7, m - 4, x + 7, m - 4}, 4, Qt::FlatCap);
            d.line({x - 14, m + 4, x + 14, m + 4}, 2.4);
            d.line({x - 7, m + 12, x + 7, m + 12}, 4, Qt::FlatCap);
            if (!a.words.isEmpty()) d.text(x - 20, m + 4, a.words, 13, 'r', false, true);
        } else if (cmd == QLatin1String("source")) {  // of current, from (x, y) down, 60 long
            d.line({x, y, x, y + 15});
            d.circle(x, y + 30, 15, Qt::white);
            d.arrow(x, y + 22, x, y + 39, false, 6);
            d.line({x, y + 45, x, y + 60});
            if (!a.words.isEmpty()) d.text(x + 22, y + 35, a.words, 13, 'l', false, true);
        } else if (QStringList{"and", "or", "not", "xor", "nand", "nor"}.contains(cmd)) {
            const double s = a.at(2, 50), h = s * 0.4;
            QPainterPath t;
            if (cmd == QLatin1String("not")) {
                t.moveTo(x, y - h);
                t.lineTo(x, y + h);
                t.lineTo(x + s * 0.8, y);
                t.closeSubpath();
            } else if (cmd.endsWith(QLatin1String("and"))) {
                t.moveTo(x, y - h);
                t.lineTo(x + s * 0.45, y - h);
                t.arcTo(QRectF(x + s * 0.45 - h, y - h, 2 * h, 2 * h), 90, -180);
                t.lineTo(x, y + h);
                t.closeSubpath();
            } else {
                t.moveTo(x, y - h);
                t.quadTo(x + s * 0.55, y - h, x + s * 0.85, y);
                t.quadTo(x + s * 0.55, y + h, x, y + h);
                t.quadTo(x + s * 0.22, y, x, y - h);
            }
            d.shape(t, soft, 2);
            if (cmd == QLatin1String("xor")) {
                QPainterPath b;
                b.moveTo(x - 6, y - h);
                b.quadTo(x - 6 + s * 0.22, y, x - 6, y + h);
                d.shape(b, {});
            }
            if (cmd == QLatin1String("not") || cmd == QLatin1String("nand") || cmd == QLatin1String("nor")) d.circle(x + (cmd == QLatin1String("not") ? s * 0.8 : s * 0.85) + 3.4, y, 3.4, Qt::white);
        } else fail(QCoreApplication::translate("Drawing", "unknown command: %1").arg(cmd));
    }
    painter.restore();
    return bad;
}

QVector<Sample> samples() {
    auto t = [](const char* s) { return QCoreApplication::translate("Drawing", s); };
    return {{t(QT_TRANSLATE_NOOP("Drawing", "Resistor")), "resistor 40 20 60 name=R_{1} value=10 kΩ", {110, 100}},
            {t(QT_TRANSLATE_NOOP("Drawing", "Capacitor")), "capacitor 40 25 50 name=C value=100 nF", {110, 100}},
            {t(QT_TRANSLATE_NOOP("Drawing", "Diode")), "diode 50 25 50 name=D", {110, 100}},
            {t(QT_TRANSLATE_NOOP("Drawing", "Light-emitting diode")), "diode 50 25 50 led", {110, 100}},
            {t(QT_TRANSLATE_NOOP("Drawing", "Zener diode")), "diode 50 25 50 up zener", {110, 100}},
            {t(QT_TRANSLATE_NOOP("Drawing", "NPN transistor")), "npn 30 50 Q_{1}", {110, 100}},
            {t(QT_TRANSLATE_NOOP("Drawing", "PNP transistor")), "pnp 30 50 Q_{2}", {110, 100}},
            {t(QT_TRANSLATE_NOOP("Drawing", "MOSFET")), "nmos 30 50 M", {110, 100}},
            {t(QT_TRANSLATE_NOOP("Drawing", "Comparator, amplifier")), "comparator 25 50 60", {110, 100}},
            {t(QT_TRANSLATE_NOOP("Drawing", "Supply")), "supply 55 60 5 V", {110, 100}},
            {t(QT_TRANSLATE_NOOP("Drawing", "Ground")), "ground 55 40", {110, 100}},
            {t(QT_TRANSLATE_NOOP("Drawing", "Battery")), "battery 60 10 80 V_{B}", {110, 100}},
            {t(QT_TRANSLATE_NOOP("Drawing", "Current source")), "source 45 20 I_{0}", {110, 100}},
            {t(QT_TRANSLATE_NOOP("Drawing", "Terminal")), "line 45 50 90 50\nterminal 42 50 V_{in}", {110, 100}},
            {t(QT_TRANSLATE_NOOP("Drawing", "AND gate")), "and 30 50 55", {110, 100}},
            {t(QT_TRANSLATE_NOOP("Drawing", "OR gate")), "or 30 50 55", {110, 100}},
            {t(QT_TRANSLATE_NOOP("Drawing", "NOT gate")), "not 30 50 50", {110, 100}},
            {t(QT_TRANSLATE_NOOP("Drawing", "Graph")), "plot 25 20 70 55 0 2 -1.2 1.2\naxes t | V\ncolor blue\ncurve sin(2*pi*x)", {120, 100}}};
}

}  // namespace yeria::drawing
