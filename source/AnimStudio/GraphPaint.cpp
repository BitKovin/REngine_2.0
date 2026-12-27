#include "GraphPaint.h"

#include "GraphEdit.h"

#include <QPainter>
#include <QPainterPath>
#include <QRegularExpression>

QColor GraphPaint::Of(const QString& type)
{
    static const QHash<QString, QColor> colors = {
        { "bool", QColor(0xd0, 0x34, 0x2c) }, { "int", QColor(0x1f, 0xde, 0xac) }, { "float", QColor(0x96, 0xeb, 0x40) }, { "vec2", QColor(0xd6, 0xd8, 0x3c) },
        { "vec3", QColor(0xf6, 0xc4, 0x28) }, { "mask", QColor(0xec, 0x28, 0xc4) }, { "clip", QColor(0x00, 0xa6, 0xee) }, { "blend space", QColor(0x00, 0xa6, 0xee) },
        { "pose", Pose }, { "additive", Additive }, { "any", QColor(0x9d, 0x9f, 0xa6) }, { "", QColor(0x9d, 0x9f, 0xa6) } };
    return colors.value(type, QColor(0xe1, 0x8f, 0x9f));          // the rest are enums
}

QColor GraphPaint::HeadOf(const Json& type)
{
    static const QHash<QString, QColor> colors = { { "Clips", QColor(0x2f, 0x5a, 0x86) }, { "Blends", QColor(0x5c, 0x4a, 0x80) }, { "Bones", QColor(0x7c, 0x58, 0x28) }, { "Additive", QColor(0x92, 0x4c, 0x22) }, { "Cached Poses", QColor(0x4a, 0x5d, 0x78) } };
    if (Text(type, "type") == "StateMachine") return QColor(0x25, 0x6a, 0x5e);
    if (Text(type, "type") == "Slot") return QColor(0x5c, 0x4a, 0x80);
    return colors.value(Text(type, "category"), QColor(0x5a, 0x7e, 0x54));
}

const QStringList& GraphPaint::CommentColors()
{
    static const QStringList names = { "", "blue", "green", "yellow", "red", "purple" };
    return names;
}

QColor GraphPaint::OfComment(const QString& name)
{
    static const QHash<QString, QColor> colors = { { "blue", QColor(0x3d, 0x7a, 0xc8) }, { "green", QColor(0x3f, 0x96, 0x6a) }, { "yellow", QColor(0xb8, 0x90, 0x34) }, { "red", QColor(0xb8, 0x4a, 0x46) }, { "purple", QColor(0x86, 0x62, 0xbe) } };
    return colors.value(name, QColor(0x80, 0x83, 0x8b));
}

void GraphPaint::Figure(QPainter& p, const QPointF& at, const QColor& color, bool filled)
{
    p.setPen(QPen(color, 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(filled ? color : Body);
    QPainterPath body(at + QPointF(-4.6, 7.4));
    body.lineTo(at + QPointF(-4.6, 3.2));
    body.arcTo(QRectF(at.x() - 4.6, at.y() - 1.4, 9.2, 9.2), 180, -180);
    body.lineTo(at + QPointF(4.6, 7.4));
    body.closeSubpath();
    p.drawPath(body);
    p.drawEllipse(at + QPointF(0, -4.2), 3.1, 3.1);
}

void GraphPaint::Dot(QPainter& p, const QPointF& at, const QColor& color, bool filled, const QColor& ground)
{
    p.setPen(Qt::NoPen);
    p.setBrush(color);
    const QPointF tip[] = { at + QPointF(3.9, -2.6), at + QPointF(7.1, 0), at + QPointF(3.9, 2.6) };
    p.drawPolygon(tip, 3);
    if (filled) { p.drawEllipse(at, 4.5, 4.5); return; }
    p.setPen(QPen(color, 1.5));
    p.setBrush(ground);
    p.drawEllipse(at, 3.75, 3.75);
}

QList<GraphPaint::Piece> GraphPaint::Pieces(const QString& text, const GraphEdit& graph)
{
    static const QRegularExpression word("[A-Za-z_]\\w*|[\\d.]+|\"[^\"]*\"?|\\s+|>=|<=|!=|==|.");
    const QColor quiet(0x8d, 0x90, 0x98), plain(0xe3, 0xe4, 0xe7);
    QList<Piece> pieces;
    for (auto each = word.globalMatch(text); each.hasNext();)
    {
        const QRegularExpressionMatch match = each.next();
        const QString part = match.captured();
        QColor color = quiet;
        if (part == "and" || part == "or" || part == "not") color = quiet;
        else if (const Json* variable = graph.Known(part)) color = Text(*variable, "type") == "bool" ? QColor(0xff, 0x7a, 0x6e) : Of(Text(*variable, "type"));
        else if (part[0].isLetterOrNumber() || part[0] == '"' || part[0] == '_')
        {
            const bool call = std::any_of(graph.Functions().begin(), graph.Functions().end(), [&](const Json& function) { return Text(function, "name") == part; });
            color = call ? QColor(0xa9, 0xd3, 0x9e) : plain;
        }
        pieces.push_back({ int(match.capturedStart()), int(match.capturedLength()), color });
    }
    return pieces;
}

void GraphPaint::DrawExpression(QPainter& p, const QRectF& rect, const QString& text, const GraphEdit& graph)
{
    double x = rect.left();
    const double dots = p.fontMetrics().horizontalAdvance(QChar(0x2026));
    const QFontMetricsF metrics(p.font());
    const bool cut = metrics.horizontalAdvance(text) > rect.width() + 0.5;
    const double end = rect.right() - (cut ? dots : 0);
    for (const Piece& piece : Pieces(text, graph))
    {
        QString part = text.mid(piece.from, piece.length);
        const double wide = metrics.horizontalAdvance(part);
        const bool last = cut && x + wide > end;
        if (last) part = metrics.elidedText(part + "    ", Qt::ElideRight, rect.right() - x);
        p.setPen(piece.color);
        p.drawText(QRectF(x, rect.top(), rect.right() - x + 2, rect.height()), Qt::AlignVCenter, part);
        if (last) return;
        x += wide;
    }
}

int GraphPaint::FirstNumber(const Json& fields)
{
    return std::any_of(fields.begin(), fields.end(), [](const Json& each) { return Text(each, "name") == "value" && Text(each, "type") == "int"; }) ? 0 : 1;
}

QString GraphPaint::Written(const Json& value)
{
    if (value.is_string()) return Text(value);
    if (value.is_boolean()) return value.get<bool>() ? "true" : "false";
    if (value.is_number())
    {
        QString text = QString::number(value.get<double>(), 'f', 3);
        while (text.endsWith('0')) text.chop(1);
        if (text.endsWith('.')) text.chop(1);
        return text == "-0" ? "0" : text;
    }
    if (value.is_object())
    {
        // Of the clips of a blend space, how much there is of each.
        QStringList parts;
        for (const auto& [name, share] : value.items()) parts.push_back(QString("%1 %2%").arg(QString::fromStdString(name)).arg(share.is_number() ? qRound(share.get<double>() * 100) : 0));
        return parts.join(", ");
    }
    if (value.is_array())
    {
        QStringList parts;
        for (const Json& each : value) parts.push_back(Written(each));
        return parts.join(", ");
    }
    return QString();
}
