#pragma once

#include <QColor>
#include <QFont>
#include <QHash>
#include <QList>
#include <QPolygonF>
#include <QRect>

#include <algorithm>
#include <cmath>

class QPainter;

// What the timeline of a clip and that of a montage have in common.
namespace TimelineLook
{
    inline const QColor Track(0x16, 0x16, 0x17), Grid(0x24, 0x24, 0x26), FineGrid(0x1c, 0x1c, 0x1e), RowLine(0x22, 0x22, 0x24);
    inline const QColor Name(0xb9, 0xb9, 0xbe), Small(0x85, 0x85, 0x8a), Mark(0xc9, 0xc9, 0xce), TickInk(0x55, 0x55, 0x5a);
    inline const QColor RangeInk(0x7a, 0x6c, 0xc0);

    inline QColor Faded(QColor color, double alpha) { color.setAlphaF(float(alpha)); return color; }
    inline double RoundTo(double value, double step) { return std::round(value / step) * step; }

    inline QFont Sized(const QFont& base, int pixels, bool strong = false)
    {
        QFont font = base;
        font.setPixelSize(pixels);
        if (strong) font.setWeight(QFont::DemiBold);
        return font;
    }

    inline QPolygonF Diamond(const QPointF& at, double half)
    {
        return QPolygonF({ at + QPointF(0, -half), at + QPointF(half, 0), at + QPointF(0, half), at + QPointF(-half, 0) });
    }

    // Things that would lie on each other go below each other: the lane of each of them.
    template<class List, class Start, class End>
    QHash<int, int> Lanes(const List& list, Start start, End end)
    {
        QList<int> order(int(list.size()));
        for (int i = 0; i < order.size(); ++i) order[i] = i;
        std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return start(list[size_t(a)]) < start(list[size_t(b)]); });
        QHash<int, int> lanes;
        QList<double> ends;
        for (const int i : order)
        {
            int lane = 0;
            while (lane < ends.size() && ends[lane] > start(list[size_t(i)]) + 0.0001) ++lane;
            if (lane == ends.size()) ends.push_back(0.0);
            ends[lane] = end(list[size_t(i)]);
            lanes[i] = lane;
        }
        return lanes;
    }

    // The numbers over the tracks and the lines down through them. `x`: where the time 0 is; `head`: the time that is played,
    // whose own number hides the others.
    void PaintRuler(QPainter& p, const QFont& font, const QRect& area, int height, double x, double scale, double length, double head);
    void PaintPlayhead(QPainter& p, const QFont& font, double x, double time, int bottom);
}
