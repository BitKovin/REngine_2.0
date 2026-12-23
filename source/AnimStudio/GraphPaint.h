#pragma once

#include "MetaFile.h"

#include <QColor>
#include <QList>
#include <QPointF>
#include <QRectF>
#include <QStringList>

class GraphEdit;
class QPainter;

// What the canvas and the panel of the graph share: the colour of every type, the pins, and expressions in colours.
namespace GraphPaint
{
    inline const QColor Pose(0xec, 0xec, 0xef);
    inline const QColor Additive(0xf2, 0x9a, 0x4b);               // how far a pose is from another
    inline const QColor Ground(0x25, 0x26, 0x29);
    inline const QColor Body(0x1e, 0x1f, 0x21);
    inline const QColor Live(0x8f, 0xd0, 0xba);

    QColor Of(const QString& type);                               // "float", "bool", the name of an enum...
    QColor HeadOf(const Json& nodeType);                          // by its category

    QColor OfComment(const QString& name);                        // of a comment: "blue"; empty = grey
    const QStringList& CommentColors();

    void Figure(QPainter& p, const QPointF& at, const QColor& color, bool filled);              // a pose
    void Dot(QPainter& p, const QPointF& at, const QColor& color, bool filled, const QColor& ground = Body);   // a value

    struct Piece { int from = 0, length = 0; QColor color; };
    QList<Piece> Pieces(const QString& expression, const GraphEdit& graph);
    void DrawExpression(QPainter& p, const QRectF& rect, const QString& text, const GraphEdit& graph);         // cut at the end when it is too long

    QString Written(const Json& value);                           // a number as short as it is, true, a text
    int FirstNumber(const Json& fields);                          // what the poses of a list count from: 0 when a whole number chooses among them
}
