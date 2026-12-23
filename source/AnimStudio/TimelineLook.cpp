#include "TimelineLook.h"

#include <QPainter>

#include <utility>

void TimelineLook::PaintRuler(QPainter& p, const QFont& font, const QRect& area, int height, double x, double scale, double length, double head)
{
    // Numbers at least so far apart that they can be read at a glance; between them one, four or no finer lines.
    double step = 60.0, fine = 30.0;
    for (const auto& [s, f] : { std::pair(30.0, 10.0), std::pair(20.0, 10.0), std::pair(10.0, 5.0), std::pair(5.0, 1.0), std::pair(2.0, 1.0), std::pair(1.0, 0.5), std::pair(0.5, 0.1),
             std::pair(0.2, 0.1), std::pair(0.1, 0.05), std::pair(0.05, 0.01), std::pair(0.02, 0.01), std::pair(0.01, 0.005) })
        if (s * scale >= 110.0) { step = s; fine = f; }

    const int decimals = step >= 1.0 ? 0 : step >= 0.1 ? 1 : 2;
    p.save();
    p.setClipRect(area);
    p.setFont(Sized(font, 13));
    for (int i = qMax(0, int(std::floor((area.left() - x) / scale / fine)) - 1); i * fine <= length + 0.0005; ++i)
    {
        const double time = i * fine, at = x + time * scale;
        if (at < area.left()) continue;
        if (at > area.right() + 1) break;
        const bool numbered = qAbs(time / step - std::round(time / step)) < 0.001;
        p.fillRect(QRectF(at - 0.5, numbered ? 34 : 38, 1, numbered ? 10 : 6), TickInk);
        p.fillRect(QRectF(at - 0.5, height, 1, area.bottom() + 1 - height), numbered ? Grid : FineGrid);
        if (!numbered || qAbs((time - head) * scale) < 40.0) continue;
        p.setPen(Small);
        p.drawText(QRectF(at - 40, 12, 80, 20), Qt::AlignCenter, QString::number(time, 'f', decimals));
    }
    p.restore();
}

void TimelineLook::PaintPlayhead(QPainter& p, const QFont& font, double x, double time, int bottom)
{
    p.fillRect(QRectF(x - 0.75, 30, 1.5, bottom - 30), Qt::white);
    const QString text = QString::number(time, 'f', 2);
    p.setFont(Sized(font, 13, true));
    const double wide = qMax(46.0, p.fontMetrics().horizontalAdvance(text) + 18.0);
    p.setPen(Qt::NoPen);
    p.setBrush(Qt::white);
    p.drawRoundedRect(QRectF(x - wide / 2, 10, wide, 22), 5, 5);
    p.setPen(QColor(0x11, 0x11, 0x11));
    p.drawText(QRectF(x - wide / 2, 10, wide, 22), Qt::AlignCenter, text);
}
