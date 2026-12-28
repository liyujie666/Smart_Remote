#pragma once
#include <QFontInfo>
#include <QPainter>
#include <QRandomGenerator>
#include <QTime>
#include <cmath>

// Crop a moving viewport as in scrollingDocument(). In source coordinates,
// x < 960 and Y8 < 170 select dark text without the light row backgrounds.
// For x >= 960 use y % 480 < 320 for color detail and the rest for thin lines.
inline QImage mixedDocument()
{
    QFont code("Consolas"), labels("Microsoft YaHei");
    code.setPixelSize(15);
    labels.setPixelSize(14);
    if (QFontInfo(code).family() != "Consolas" || !QFontMetrics(labels).inFont(u'帧')) return {};
    QImage doc(1920, 4800, QImage::Format_RGB32);
    if (doc.isNull()) return {};
    doc.fill(QColor("#101e35"));

    // A false-color surface with broad gradients and fine contour detail.
    QRgb palette[256];
    for (int i = 0; i < 256; ++i)
        palette[i] = QColor::fromHsv(252 - i * 250 / 255, 208 - i / 4, 145 + i * 106 / 255).rgb();
    for (int y = 0; y < doc.height(); ++y) {
        if (y % 480 >= 320) continue;
        auto row = reinterpret_cast<QRgb *>(doc.scanLine(y)) + 960;
        for (int x = 0; x < 960; ++x) {
            const double ridge = x * .019 + y * .013 + 1.7 * std::sin(y * .03 - x * .007);
            const double level = 128 + 61 * std::sin(ridge) + 36 * std::cos(x * .035 - y * .041)
                               + 18 * std::sin(x * .14 + y * .17);
            row[x] = palette[int(level + 10 * std::cos(level * .73))];
        }
    }

    QPainter p(&doc);
    QRandomGenerator data(2718);
    const QStringList titles{"序号", "采集时间", "帧标识", "分辨率", "编码耗时", "数据量", "传输路径"};
    const int columns[]{16, 100, 264, 455, 595, 718, 842};
    const QTime start(14, 32, 17);
    for (int block = 0; block < 10; ++block) {
        const int top = block * 480;
        for (int i = 0; i < 20; ++i) {
            const int y = top + i * 24, n = block * 19 + i;
            p.fillRect(0, y, 960, 24, QColor(!i ? "#dfeafb" : i % 2 ? "#ffffff" : "#f3f7fc"));
            const QStringList cells = !i ? titles : QStringList{
                QString::number(2040 + n), start.addMSecs(n * 17).toString("hh:mm:ss.zzz"),
                QString("desktop_%1.h264").arg(82714 + n), n % 5 ? "1920 x 1080" : "1280 x 720",
                QString::number(2.1 + data.bounded(7800) / 1000., 'f', 3) + " ms",
                QString::number(data.bounded(1800, 64000)) + " B", n % 3 ? "公网直连" : "中继转发"};
            for (int c = 0; c < cells.size(); ++c) {
                p.setFont(!i || c == 6 ? labels : code);
                p.setPen(QColor(!i ? "#19325b" : c == 2 ? "#0048a5" : c == 4 ? "#a12642" : "#18233a"));
                p.drawText(columns[c], y + 17, cells[c]);
            }
        }
        const int chart = top + 320;
        p.save();
        p.setClipRect(960, chart, 960, 160);
        p.setPen(QColor("#344760"));
        for (int x = 960; x < 1920; x += 40) p.drawLine(x, chart, x, chart + 159);
        for (int y = chart; y < chart + 160; y += 20) p.drawLine(960, y, 1919, y);
        p.setRenderHint(QPainter::Antialiasing);
        for (int k = 0; k < 3; ++k) {
            QPolygonF wave;
            for (int x = 0; x < 960; ++x) {
                const double t = .017 * x + 1.3 * block + 2.1 * k;
                wave << QPointF(960 + x, chart + 48 + 32 * k + 29 * std::sin(t)
                                         + 11 * std::cos(4.3 * t) + 5 * std::sin(16 * t));
            }
            p.setPen(QPen(QColor(k == 0 ? "#58edce" : k == 1 ? "#ffbe54" : "#f683b3"), 1.0));
            p.drawPolyline(wave);
        }
        p.restore();
    }
    p.end();
    return doc;
}
