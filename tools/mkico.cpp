// Generates resources/app/yeria.ico from the SVG logo (run once when the logo changes).
#include <QBuffer>
#include <QFile>
#include <QGuiApplication>
#include <QImage>
#include <QPainter>
#include <QSvgRenderer>

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    if (argc < 3) return 2;
    QSvgRenderer svg(QString::fromLocal8Bit(argv[1]));
    const int sizes[] = {16, 20, 24, 32, 40, 48, 64, 128, 256};
    QList<QByteArray> pngs;
    for (int s : sizes) {
        QImage img(s, s, QImage::Format_ARGB32);
        img.fill(Qt::transparent);
        QPainter p(&img);
        p.setRenderHint(QPainter::Antialiasing);
        svg.render(&p);
        p.end();
        QByteArray b;
        QBuffer buf(&b);
        buf.open(QIODevice::WriteOnly);
        img.save(&buf, "PNG");
        pngs << b;
    }
    QByteArray ico;
    auto u16 = [&](int v) { ico.append(char(v & 0xff)).append(char((v >> 8) & 0xff)); };
    auto u32 = [&](quint32 v) { for (int i = 0; i < 4; ++i) ico.append(char((v >> (8 * i)) & 0xff)); };
    u16(0); u16(1); u16(int(pngs.size()));
    quint32 offset = 6 + 16 * quint32(pngs.size());
    for (int i = 0; i < pngs.size(); ++i) {
        int s = sizes[i];
        ico.append(char(s >= 256 ? 0 : s)).append(char(s >= 256 ? 0 : s)).append(char(0)).append(char(0));
        u16(1); u16(32); u32(quint32(pngs[i].size())); u32(offset);
        offset += quint32(pngs[i].size());
    }
    for (const auto& p : pngs) ico.append(p);
    QFile f(QString::fromLocal8Bit(argv[2]));
    if (!f.open(QIODevice::WriteOnly)) return 1;
    f.write(ico);
    return 0;
}
