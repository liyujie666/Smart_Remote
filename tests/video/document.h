#pragma once
#include <QFontInfo>
#include <QPainter>

// Both the offline codec probe and the TLS test use the same text and colors.
inline QImage scrollingDocument(int rows = 239)
{
    QImage doc(1920, (rows + 1) * 20, QImage::Format_RGB32);
    doc.fill(QColor("#18202f"));
    QPainter p(&doc);
    QFont font("Consolas");
    font.setPixelSize(16);
    if (QFontInfo(font).family() != "Consolas") return {};
    p.setFont(font);
    for (int j = 0; j < rows; ++j) {
        const int y = 20 * j + 18;
        p.setPen(QColor("#778aa9"));
        p.drawText(12, y, QString::number(j + 2040));
        for (int k = 0; k < 2; ++k) {
            const int x = 70 + 920 * k + 12 * ((j + 2 * k) % 7);
            p.setPen(QColor("#c783ed"));
            p.drawText(x, y, "const auto");
            p.setPen(QColor("#93c6ee"));
            p.drawText(x + 111, y, QString("view_%1").arg(j + 7 * k));
            p.setPen(QColor("#d7dfec"));
            p.drawText(x + 215, y, QString("= status.findWindow(%1, %2, result[%3]);")
                       .arg(j * j + 11 * k).arg(97173 * (j + 1) + k).arg(j % 13));
            p.setPen(QColor("#779c78"));
            if (j % 4) p.drawText(x + 660, y, QString("// row %1").arg(19 * j + k));
        }
    }
    p.end();
    return doc;
}
