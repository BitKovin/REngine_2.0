#pragma once

#include <QColor>
#include <QPixmap>
#include <QString>

class QApplication;
class QPainter;
class QRectF;

// The look of the app in one place: colours, the font, and the line icons.
namespace Theme
{
    inline const QColor Back(0x1b, 0x1b, 0x1c);
    inline const QColor Edge(0x11, 0x11, 0x11);
    inline const QColor Well(0x12, 0x12, 0x13);        // under a row of choices
    inline const QColor Field(0x29, 0x29, 0x2b);
    inline const QColor FieldHover(0x31, 0x31, 0x34);
    inline const QColor Raised(0x3a, 0x3a, 0x3d);      // the chosen one of a row, the track of a slider
    inline const QColor Text(0xdc, 0xdc, 0xde);
    inline const QColor Muted(0x9a, 0x9a, 0x9f);
    inline const QColor Faint(0x7d, 0x7d, 0x82);
    inline const QColor Chosen(0x2b, 0x4f, 0x8f);
    inline const QColor Accent(0x4a, 0x8c, 0xff);
    inline const QColor Bad(0xff, 0x62, 0x57);
    inline const QColor Hit(0xff, 0xd1, 0x54);
    inline const QColor Limit(0xff, 0x9f, 0x3d);

    void Apply(QApplication& app);

    // A line icon in one colour, sharp on every display.
    void DrawIcon(QPainter& painter, const QString& name, const QRectF& rect, const QColor& color);
    QPixmap Icon(const QString& name, int size, const QColor& color, qreal pixelRatio);
}
