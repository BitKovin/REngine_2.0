#include "GraphCanvas.h"

#include "GraphFields.h"
#include "GraphPaint.h"
#include "ListPopup.h"
#include "Theme.h"
#include "Widgets.h"

#include <QContextMenuEvent>
#include <QDropEvent>
#include <QHelpEvent>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QRegularExpression>
#include <QTimer>
#include <QToolTip>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

namespace
{
    using Kind = GraphEdit::Item::Kind;

    // The measures of the visual scripting editor, so that both look like one tool.
    constexpr double RowHeight = 26.0, Inset = 16.0, Gap = 12.0, Grid = 13.0;
    constexpr double Smallest = 0.25, Largest = 2.0;
    constexpr double DragStart = 4.0;
    constexpr double Field = 396.0;                         // half a blend space, on the paper
    constexpr double Strip = 64.0;                          // half the height of one with a single axis
    const QSizeF StateSize(172, 66);

    QFont Sized(int pixels, bool strong = false, bool slanted = false)
    {
        QFont font("Segoe UI");
        font.setPixelSize(pixels);
        if (strong) font.setWeight(QFont::DemiBold);
        font.setItalic(slanted);
        return font;
    }
    double Wide(const QString& text, int pixels, bool strong = false) { return QFontMetricsF(Sized(pixels, strong)).horizontalAdvance(text); }

    const QHash<QString, QString>& Signs()
    {
        static const QHash<QString, QString> signs = { { "Add", "+" }, { "Subtract", QString(QChar(0x2212)) }, { "Multiply", QString(QChar(0x00d7)) }, { "Divide", QString(QChar(0x00f7)) }, { "Remainder", "%" },
            { "Less", "<" }, { "LessEqual", QString(QChar(0x2264)) }, { "Greater", ">" }, { "GreaterEqual", QString(QChar(0x2265)) }, { "Equal", "==" }, { "NotEqual", "!=" }, { "And", "AND" }, { "Or", "OR" }, { "Not", "NOT" } };
        return signs;
    }

    QPointF AtOf(const Json& object, const char* key = "at")
    {
        const auto at = object.find(key);
        return at != object.end() && at->is_array() && at->size() == 2 ? QPointF((*at)[0].get<double>(), (*at)[1].get<double>()) : QPointF();
    }

    // Where a line from the middle of a box, moved aside, leaves it.
    QPointF Leaves(const QRectF& box, const QPointF& from, const QPointF& to)
    {
        const QLineF way(from, to);
        QPointF at = from;
        const QPointF corners[] = { box.topLeft(), box.topRight(), box.bottomRight(), box.bottomLeft(), box.topLeft() };
        for (int i = 0; i < 4; ++i)
        {
            QPointF cross;
            if (way.intersects(QLineF(corners[i], corners[i + 1]), &cross) == QLineF::BoundedIntersection) at = cross;
        }
        return at;
    }

    // The lists of what can be added: what goes together stands together, under a heading.
    void InSections(QList<ListEntry>& entries)
    {
        static const QStringList order = { "Clips", "Blends", "Cached Poses", "Additive", "Bones", "Functions", "Inputs", "Variables", "Values", "Math", "Compare", "Logic" };
        const auto place = [](const ListEntry& entry) { const int at = int(order.indexOf(entry.detail)); return at < 0 ? int(order.size()) : at; };
        // Nodes by name. Math and what follows keeps its own order: + before -, < before >.
        std::stable_sort(entries.begin(), entries.end(), [&](const ListEntry& a, const ListEntry& b)
        {
            if (place(a) != place(b)) return place(a) < place(b);
            if (a.detail != b.detail) return a.detail < b.detail;
            return place(a) < 5 && a.text.compare(b.text, Qt::CaseInsensitive) < 0;
        });
        for (ListEntry& entry : entries) entry.group = entry.detail;
    }

    double ToLine(const QPointF& point, const QPointF& a, const QPointF& b)
    {
        const QPointF way = b - a;
        const double length = QPointF::dotProduct(way, way), along = length > 0 ? qBound(0.0, QPointF::dotProduct(point - a, way) / length, 1.0) : 0.0;
        return QLineF(point, a + way * along).length();
    }
}

GraphCanvas::GraphCanvas(GraphEdit& graph, QWidget* parent) : QWidget(parent), m_graph(graph)
{
    setMouseTracking(true);
    setAcceptDrops(true);
    setFocusPolicy(Qt::ClickFocus);
    connect(&graph, &GraphEdit::Changed, this, &GraphCanvas::Refresh);
    connect(&graph, &GraphEdit::Ticked, this, [this] { update(); });
}

// ---------------------------------------------------------------------------------------------------------------------
// Places

void GraphCanvas::Remember()
{
    if (m_placed) m_places[m_graph.Path() + m_view.Key()] = { m_zoom, ToGraph(QPointF(width(), height()) / 2.0) };
}

void GraphCanvas::Refresh()
{
    if (!(m_view == m_graph.Shown()) || !m_placed)
    {
        Remember();
        m_view = m_graph.Shown();
        m_placed = false;
        if (m_line) { m_line->deleteLater(); m_line = nullptr; }
        if (m_heading) { m_heading->deleteLater(); m_heading = nullptr; }
        m_hovered = m_hoveredPin = -1;
        if (m_doing != Doing::Pan) m_doing = Doing::Nothing;
    }
    Lay();
    if (!m_placed && m_graph.IsOpen() && width() > 50 && isVisible())
    {
        const auto known = m_places.constFind(m_graph.Path() + m_view.Key());
        if (known != m_places.constEnd())
        {
            m_zoom = known->first;
            m_origin = QPointF(width(), height()) / 2.0 - known->second * m_zoom;
            m_placed = true;
        }
        else if (!m_graph.NodeTypes().empty()) { m_placed = true; ShowAll(); }
    }
    update();
}

void GraphCanvas::resizeEvent(QResizeEvent* e)
{
    if (e->oldSize().isValid() && m_placed) m_origin += QPointF(e->size().width() - e->oldSize().width(), e->size().height() - e->oldSize().height()) / 2.0;
    if (!m_placed) Refresh();
}

void GraphCanvas::Lay()
{
    m_boxes.clear();
    m_wires.clear();
    m_states.clear();
    m_arrows.clear();
    if (!m_graph.IsOpen()) return;
    if (m_view.IsPose()) LayPose();
    else if (m_view.IsMachine()) LayMachine();
    LayComments();
}

void GraphCanvas::LayComments()
{
    m_comments.clear();
    for (const Json& comment : m_graph.Comments(m_view))
    {
        const QPointF size = AtOf(comment, "size");
        m_comments.push_back({ Text(comment, "id"), Text(comment, "text"), GraphPaint::OfComment(Text(comment, "color")), QRectF(AtOf(comment), QSizeF(qMax(65.0, size.x()), qMax(39.0, size.y()))) });
    }
    std::stable_sort(m_comments.begin(), m_comments.end(), [](const Comment& a, const Comment& b) { return a.rect.width() * a.rect.height() > b.rect.width() * b.rect.height(); });
}

QString GraphCanvas::SubOf(const Json& node) const
{
    const QString type = Text(node, "type");
    if (type == "Slot") return Text(node, "name");
    if (type == "SavedPose" || type == "CachePose" || type == "UseCachedPose" || type == "MakeVirtualBone") return Text(node, "name");
    if (type == "ModifyBone" || type == "TwoBoneIk") return Text(node, "bone");
    if (type == "Fabrik") return Text(node, "tip").isEmpty() || Text(node, "targetBone").isEmpty() ? Text(node, "tip") : Text(node, "tip") + " to " + Text(node, "targetBone");
    if (type == "CopyBone") return Text(node, "from").isEmpty() || Text(node, "bone").isEmpty() ? QString() : Text(node, "from") + " to " + Text(node, "bone");
    if (const QString space = m_graph.AdditiveOf(m_graph.EngineId(m_view, Text(node, "id"))); !space.isEmpty()) return "Additive, " + space.toLower();
    if (type == "StateMachine")
    {
        const Json* live = m_graph.Now(m_graph.EngineId(m_view, Text(node, "id")));
        return live && live->contains("now") ? Text((*live)["now"], "State") : Text(node, "start");
    }
    QStringList bones;
    for (const Json& bone : node.value("bones", Json::array())) if (!Text(bone, "bone").isEmpty()) bones.push_back(Text(bone, "bone"));
    if (type == "LayeredBlend")
        for (const Json& layer : node.value("layers", Json::array()))
            for (const Json& branch : layer.value("branches", Json::array())) bones.push_back(Text(branch, "bone"));
    QString text = bones.mid(0, 3).join(", ");
    if (bones.size() > 3) text += QString(" +%1").arg(bones.size() - 3);
    return text;
}

// Poses first, then the values that are on the node.
void GraphCanvas::AddPins(Box& box, const Json& fields, const Json& object, const QString& path, const Json& pins, const QString& layer)
{
    const auto isPose = [](const Json& field) {
        if (Text(field, "kind") == "pose") return true;
        return Text(field, "type") == "list" && std::any_of(field["fields"].begin(), field["fields"].end(), [](const Json& each) { return Text(each, "kind") == "pose"; });
    };
    for (const bool poses : { true, false })
        for (const Json& field : fields)
        {
            if (isPose(field) != poses) continue;
            const QString name = Text(field, "name"), type = Text(field, "type"), kind = Text(field, "kind");
            const auto held = object.is_object() ? object.find(name.toStdString()) : object.end();
            const Json* value = object.is_object() && held != object.end() && !held->is_null() ? &*held : nullptr;
            if (type == "list")
            {
                for (int i = 0; value && i < int(value->size()); ++i)
                {
                    const Json& each = (*value)[size_t(i)];
                    const QString own = Text(each, "value");
                    AddPins(box, field["fields"], each, QString("%1%2.%3.").arg(path, name).arg(i), pins, !own.isEmpty() ? own : value->size() > 1 ? QString("%1 %2").arg(Text(field, "label")).arg(i + GraphPaint::FirstNumber(fields)) : Text(field, "label"));
                }
                continue;
            }
            if (static const Json none = Json::object(); name == "inputs" && !value) value = &none;
            if (type == "struct") { if (value) AddPins(box, field["fields"], *value, path + name + '.', pins, layer); continue; }

            Pin pin;
            pin.path = path + name;
            pin.label = Text(field, "label");
            if (path.isEmpty() && !m_graph.HasPin(object, name)) continue;
            if (const QString axis = path.isEmpty() ? m_graph.AxisOf(object, name) : QString(); !axis.isEmpty()) pin.label = axis;
            if (kind == "pose")
            {
                pin.pose = true;
                pin.type = field.value("additive", false) ? "additive" : "pose";
                if (!layer.isEmpty()) pin.label = layer;
                box.pins.push_back(pin);
                continue;
            }
            if (kind != "pin") continue;
            pin.wired = value && value->is_object();
            const bool turned = std::find(pins.begin(), pins.end(), Json(pin.path.toStdString())) != pins.end();
            if (!pin.wired && field.value("inPanel", false) != turned) continue;
            pin.type = type;
            if (type == "enum" && field.contains("entries")) for (const Json& entry : field["entries"]) pin.entries.push_back(Text(entry));
            if (layer.size() > 0 && layer[layer.size() - 1].isDigit()) pin.label += ' ' + layer.section(' ', -1);
            if (!pin.wired)
            {
                pin.value = value ? *value : field.value("default", Json());
                pin.written = pin.value.is_boolean() ? QString() : GraphPaint::Written(pin.value);
                if (pin.written.isEmpty() && !pin.value.is_boolean()) pin.written = type == "mask" ? "All bones" : "None";
            }
            box.pins.push_back(pin);
        }
}

// The size of a box and the places of its pins. `at` is its left edge and the line of its first pin, so that nodes that
// stand at the same height have straight wires.
void GraphCanvas::Place(Box& box, const QPointF& at)
{
    const auto valueWidth = [](const Pin& pin) {
        if (pin.value.is_boolean()) return 12.0;
        const double wide = QFontMetricsF(Sized(11)).horizontalAdvance(pin.written);
        return pin.value.is_string() ? qBound(28.0, wide + 12, 216.0) : qBound(28.0, wide + 10, 110.0);
    };
    int ins = 0, outs = 0;
    double left = 0, right = 0;
    const bool sign = box.look == Box::Look::Sign, get = box.look == Box::Look::Get;
    for (const Pin& pin : box.pins)
    {
        pin.out ? ++outs : ++ins;
        double wide = pin.label.isEmpty() || sign ? Inset + 8 : Inset + Gap + Wide(pin.label, 12);
        if (!pin.out && !pin.wired && !pin.pose) wide += (sign ? 4 : 6) + valueWidth(pin);
        (pin.out ? right : left) = std::max(pin.out ? right : left, wide + (pin.out ? 0 : 8));
    }
    const int rows = std::max(1, std::max(ins, outs));

    double width, top;
    if (get) { width = std::max(64.0, 12 + Wide(box.title, 12) + Gap + Inset); top = 5; }
    else if (sign) { width = std::max(76.0, left + Inset + 8 + Wide(box.sign, box.sign.size() < 3 ? 22 : 14, true) + 16); top = 5; }
    else
    {
        box.headHeight = box.sub.isEmpty() ? 24 : 38;
        const double title = (box.function ? 28 : 10) + std::max(Wide(box.title, 12, true), box.sub.isEmpty() ? 0.0 : QFontMetricsF(Sized(11, false, true)).horizontalAdvance(box.sub)) + 14;
        width = std::max({ 84.0, left + right + (left > 0 && right > 0 ? 20 : 0), title });
        top = box.headHeight + 3;
    }
    width = 2 * std::ceil(width / 2);
    box.rect = QRectF(at.x(), at.y() - top - RowHeight / 2, width, top + rows * RowHeight + 5);

    int in = 0, out = 0;
    for (Pin& pin : box.pins)
    {
        const double y = at.y() + RowHeight * (pin.out ? out++ : in++);
        pin.at = QPointF(pin.out ? box.rect.right() - Inset : box.rect.left() + Inset, y);
        if (pin.out || pin.wired || pin.pose) continue;
        const double x = pin.at.x() + (sign ? Gap : pin.label.isEmpty() ? Gap : Gap + Wide(pin.label, 12) + 6);
        pin.box = pin.value.is_boolean() ? QRectF(x, y - 6, 12, 12) : QRectF(x, y - 8, valueWidth(pin), 16);
    }
}

void GraphCanvas::LayPose()
{
    const Json* graph = m_graph.GraphAt(m_view);
    if (!graph) return;
    static const Json none = Json::array();
    const Json& nodes = graph->contains("nodes") ? (*graph)["nodes"] : none;

    // What a value node gives: its own type, or that of what goes into it.
    const std::function<QString(const QString&, const QString&, int)> typeOf = [&](const QString& id, const QString& out, int depth) -> QString {
        const Json* node = m_graph.NodeAt(m_view, id);
        const Json* type = node ? m_graph.TypeOf(Text(*node, "type")) : nullptr;
        if (node && Text(*node, "type") == "Input") return Text(*node, "valueType");
        if (!type || depth > 20 || !type->contains("outs")) return "any";
        QString gives = "any";
        for (const Json& each : (*type)["outs"]) if (Text(each, "name") == out) gives = Text(each, "type");
        if (gives != "any") return gives;
        if (Text(*node, "type") == "Variable") { const Json* variable = m_graph.Known(Text(*node, "name")); return variable ? Text(*variable, "type") : "any"; }
        for (const Json& field : (*type)["fields"])
        {
            const auto held = node->find(Text(field, "name").toStdString());
            if (Text(field, "kind") != "pin" || Text(field, "name") == "condition") continue;
            if (held != node->end() && held->is_object()) return typeOf(Text(*held, "node"), Text(*held, "out"), depth + 1);
        }
        return Text(*node, "type") == "Expression" || Text(*node, "type") == "Select" ? "any" : "float";
    };

    for (const Json& node : nodes)
    {
        Box box;
        box.id = Text(node, "id");
        box.engineId = m_graph.EngineId(m_view, box.id);
        const QString type = Text(node, "type");
        const Json* known = m_graph.TypeOf(type);
        box.title = m_graph.TitleOf(node);
        const Json pins = node.value("pins", Json::array());

        if (type == "Function")
        {
            box.function = true;
            box.head = QColor(0x54, 0x50, 0x70);
            AddPins(box, m_graph.PinsOf(node), node, QString(), pins, QString());
            box.pins.push_back({ QString(), QString(), "pose", true, true });
        }
        else if (type == "Parent")
        {
            box.function = true;
            box.head = QColor(0x7a, 0x5c, 0x1e);
            AddPins(box, m_graph.PinsOf(node), node, QString(), pins, QString());
            box.pins.push_back({ QString(), QString(), "pose", true, true });
        }
        else if (type == "Input")
        {
            const QString gives = Text(node, "valueType");
            box.head = QColor(0x54, 0x54, 0x5a);
            box.pins.push_back({ QString(), QString(), gives.isEmpty() ? "pose" : gives, gives.isEmpty(), true });
        }
        else if (!known)
        {
            box.look = Box::Look::Missing;
            box.head = QColor(0x8a, 0x34, 0x30);
            box.pins.push_back({ QString(), QString(), "pose", true, true });
        }
        else
        {
            box.head = GraphPaint::HeadOf(*known);
            if (known->value("value", false))
            {
                box.function = true;
                if (type == "Variable" || type == "Expression")
                {
                    box.look = Box::Look::Get;
                    box.title = Text(node, type == "Variable" ? "name" : "text");
                    if (box.title.isEmpty()) box.title = "None";
                }
                else if (Signs().contains(type)) { box.look = Box::Look::Sign; box.sign = Signs()[type]; }
                else if (known->contains("outs") && (*known)["fields"].size() == 1 && Text((*known)["fields"][0], "kind") == "setting") box.sub = Text(node, Text((*known)["fields"][0], "name").toStdString().c_str());
            }
            else box.sub = SubOf(node);
            if (type != "StateMachine") AddPins(box, (*known)["fields"], node, QString(), pins, QString());      // its states are inside of it
            if (known->contains("outs"))
                for (const Json& out : (*known)["outs"]) box.pins.push_back({ Text(out, "name"), Text(out, "label"), typeOf(box.id, Text(out, "name"), 0), false, true });
            else box.pins.push_back({ QString(), QString(), "pose", true, true });
            if (box.look == Box::Look::Get) box.head = GraphPaint::Of(box.pins.last().type);

            // An "any" shows the type it has here.
            for (Pin& pin : box.pins)
                if (!pin.out && (pin.type == "any" || pin.type == "enum"))
                {
                    const Json* value = GraphEdit::At(node, pin.path);
                    if (value && value->is_object()) pin.type = typeOf(Text(*value, "node"), Text(*value, "out"), 0);
                    else if (value && value->is_string() && !m_graph.TypeOfText(Text(*value)).isEmpty()) pin.type = m_graph.TypeOfText(Text(*value));
                }
        }
        for (Pin& pin : box.pins) if (pin.pose && pin.out && !m_graph.AdditiveOf(box.engineId).isEmpty()) pin.type = "additive";

        // A node with a name of its own still says what it is.
        const QString plain = type == "Parent" ? box.title : known ? Text(*known, "title") : type;
        if (box.look == Box::Look::Node && box.title != plain) box.sub = box.sub.isEmpty() ? plain : plain + QString("  %1  ").arg(QChar(0x00b7)) + box.sub;
        Place(box, AtOf(node));
        m_boxes.push_back(box);
    }

    Box output;
    output.look = Box::Look::Output;
    output.title = "Output";
    output.head = QColor(0x54, 0x54, 0x5a);
    output.pins.push_back({ QString(), "Pose", "pose", true, false });
    Place(output, AtOf(*graph, "outputAt"));
    m_boxes.push_back(output);

    // The wires, from what the inputs hold.
    QHash<QString, int> byId;
    for (int i = 0; i < m_boxes.size(); ++i) byId.insert(m_boxes[i].id, i);
    for (int to = 0; to < m_boxes.size(); ++to)
    {
        const bool end = m_boxes[to].look == Box::Look::Output;
        const Json* node = end ? graph : m_graph.NodeAt(m_view, m_boxes[to].id);
        for (int toPin = 0; toPin < m_boxes[to].pins.size(); ++toPin)
        {
            Pin& pin = m_boxes[to].pins[toPin];
            if (pin.out) continue;
            const Json* held = end ? (graph->contains("output") ? &(*graph)["output"] : nullptr) : GraphEdit::At(*node, pin.path);
            if (!held || (pin.pose ? !held->is_string() : !held->is_object())) continue;
            const int from = byId.value(pin.pose ? Text(*held) : Text(*held, "node"), -1);
            if (from < 0 || m_boxes[from].look == Box::Look::Output) continue;
            for (int fromPin = 0; fromPin < m_boxes[from].pins.size(); ++fromPin)
            {
                Pin& source = m_boxes[from].pins[fromPin];
                if (!source.out || source.pose != pin.pose || (!pin.pose && source.path != Text(*held, "out"))) continue;
                source.wired = pin.wired = true;
                m_wires.push_back({ from, fromPin, to, toPin });
                break;
            }
        }
    }
}

void GraphCanvas::LayMachine()
{
    const Json* machine = m_graph.MachineAt(m_view);
    if (!machine) return;
    static const Json none = Json::array();
    const Json& states = machine->contains("states") ? (*machine)["states"] : none;

    QHash<QString, int> byName;
    for (const Json& state : states)
    {
        StateBox box;
        box.name = Text(state, "name");
        box.rect = QRectF(AtOf(state) - QPointF(StateSize.width(), StateSize.height()) / 2, StateSize);
        if (state.contains("pose") && state["pose"].is_object())
            for (const Json& node : state["pose"].value("nodes", none))
                if (box.sub.isEmpty()) box.sub = Text(node, "type") == "PlayClip" ? GraphPaint::Written(node.value("clip", Json())) : Text(node, "type") == "BlendSpace" ? GraphPaint::Written(node.value("space", Json())) : QString();
        byName.insert(box.name, int(m_states.size()));
        m_states.push_back(box);
    }

    const Json& arrows = machine->contains("arrows") ? (*machine)["arrows"] : none;
    QHash<QString, QList<int>> between;                     // arrows of the same two states, both ways
    for (int i = 0; i < int(arrows.size()); ++i)
    {
        const Json& arrow = arrows[size_t(i)];
        Arrow drawn;
        drawn.index = i;
        drawn.to = Text(arrow, "to");
        drawn.off = arrow.value("off", false);
        drawn.label = !Text(arrow, "name").isEmpty() ? Text(arrow, "name") : arrow.contains("when") ? GraphPaint::Written(arrow["when"]) : QString();
        if (drawn.label.isEmpty()) drawn.label = "never";
        for (const Json& from : arrow.value("from", none))
        {
            drawn.from = Text(from);
            if (!byName.contains(drawn.to) || (drawn.from != "*" && !byName.contains(drawn.from))) continue;
            between[drawn.from < drawn.to ? drawn.from + '\n' + drawn.to : drawn.to + '\n' + drawn.from].push_back(int(m_arrows.size()));
            m_arrows.push_back(drawn);
        }
    }

    for (const QList<int>& group : between)
        for (int k = 0; k < group.size(); ++k)
        {
            Arrow& arrow = m_arrows[group[k]];
            const QRectF to = m_states[byName[arrow.to]].rect;
            if (arrow.from == "*")
            {
                // From every state: a short arrow from a mark that says so.
                arrow.a = QPointF(to.center().x() + 40 * k, to.top() - 90);
                arrow.b = QPointF(arrow.a.x(), to.top() - 2);
            }
            else
            {
                const QRectF from = m_states[byName[arrow.from]].rect;
                // The same direction for both ways, so that they stand beside each other.
                const bool turned = arrow.from > arrow.to;
                QPointF way = turned ? from.center() - to.center() : to.center() - from.center();
                const double length = std::max(1.0, std::hypot(way.x(), way.y()));
                way /= length;
                const double apart = 40 + 72 * std::abs(way.y());
                const QPointF aside = QPointF(-way.y(), way.x()) * ((k - (group.size() - 1) / 2.0) * apart);
                const auto inside = [](const QRectF& box, QPointF shift) {
                    return box.center() + QPointF(qBound(-box.width() / 2 + 10, shift.x(), box.width() / 2 - 10), qBound(-box.height() / 2 + 8, shift.y(), box.height() / 2 - 8));
                };
                const QPointF a = inside(from, aside), b = inside(to, aside);
                arrow.a = Leaves(from, a, b);
                arrow.b = Leaves(to, b, a);
            }
            arrow.middle = (arrow.a + arrow.b) / 2;
            const double wide = std::min(280.0, Wide(arrow.label, 13) + 24);
            arrow.labelRect = QRectF(arrow.middle.x() - wide / 2, arrow.middle.y() - 13, wide, 26);
        }
}

std::optional<GraphCanvas::Axis> GraphCanvas::AxisOf(const char* which) const
{
    const Json* space = m_graph.SpaceAt(m_view.space);
    if (!space || (!space->contains(which) && which[0] != 'x')) return std::nullopt;
    const Json& held = Named(*space, which);
    Axis axis{ Number(held, "min", 0), Number(held, "max", 1), Text(held, "name") };
    if (axis.max - axis.min < 1e-4) axis.max = axis.min + 1;
    if (axis.title.isEmpty()) axis.title = QString(which).toUpper();
    if (const QString unit = Text(held, "unit"); !unit.isEmpty()) axis.title += ", " + unit;
    return axis;
}

// One axis is a strip, two are a square, whatever they stand for.
QRectF GraphCanvas::FieldRect() const { return AxisOf("y") ? QRectF(-Field, -Field, 2 * Field, 2 * Field) : QRectF(-Field, -Strip, 2 * Field, 2 * Strip); }

QPointF GraphCanvas::FieldToPaper(const QPointF& at) const
{
    const Axis x = AxisOf("x").value_or(Axis());
    const std::optional<Axis> y = AxisOf("y");
    return QPointF(((at.x() - x.min) / (x.max - x.min) * 2 - 1) * Field, y ? (1 - (at.y() - y->min) / (y->max - y->min) * 2) * Field : 0.0);
}

QPointF GraphCanvas::PaperToField(const QPointF& at) const
{
    const Axis x = AxisOf("x").value_or(Axis());
    const std::optional<Axis> y = AxisOf("y");
    return QPointF(x.min + (at.x() / Field + 1) / 2 * (x.max - x.min), y ? y->min + (1 - at.y() / Field) / 2 * (y->max - y->min) : 0.0);
}

QPointF GraphCanvas::OnField(const QPointF& paper) const
{
    const auto held = [](double value, const Axis& axis) {
        const double step = std::pow(10.0, std::floor(std::log10((axis.max - axis.min) / 500)));
        return qBound(axis.min, std::round(std::round(value / step) * step * 1e6) / 1e6, axis.max);
    };
    const QPointF at = PaperToField(paper);
    const std::optional<Axis> y = AxisOf("y");
    return QPointF(held(at.x(), AxisOf("x").value_or(Axis())), y ? held(at.y(), *y) : 0.0);
}

// The variables that the blend space node in front of this field reads, where it reads plain variables.
QPair<QString, QString> GraphCanvas::PlaceVariables() const
{
    GraphEdit::View around = m_view;
    around.space.clear();
    const Json* graph = m_graph.GraphAt(around);
    if (graph)
        for (const Json& node : graph->value("nodes", Json::array()))
            if (Text(node, "type") == "BlendSpace" && node.contains("space") && GraphPaint::Written(node["space"]).contains(m_view.space))
            {
                const QString x = Text(node, "x"), y = Text(node, "y");
                if (m_graph.Variable(x) || m_graph.Variable(y)) return { m_graph.Variable(x) ? x : QString(), m_graph.Variable(y) ? y : QString() };
            }
    return {};
}

// A clip that walks has a speed of its own. On axes that are speeds this puts it where that is.
void GraphCanvas::PlaceBySteps(const QList<int>& points)
{
    const Json* known = m_graph.SpaceNow(m_view.space);
    const bool two = AxisOf("y").has_value();
    m_graph.Together([&] {
        for (const int i : points)
        {
            if (!known || i >= int((*known)["points"].size())) continue;
            const Json space = *m_graph.SpaceAt(m_view.space);
            const QPointF walks = AtOf((*known)["points"][size_t(i)], "walks") * Number(space["points"][size_t(i)], "rate", 1.0);
            const double fast = std::hypot(walks.x(), walks.y());
            const QPointF at = fast < 0.15 ? QPointF() : two ? walks : QPointF(fast, 0);
            m_graph.Set(m_view, { { Kind::Point, QString(), i } }, "at", { std::round(at.x() * 100) / 100, std::round(at.y() * 100) / 100 });
        }
    });
}

void GraphCanvas::ShowAll()
{
    QRectF all, chosen;
    if (m_view.IsSpace()) all = FieldRect().adjusted(-60, -20, 20, 60);
    for (const Box& box : m_boxes)
    {
        all |= box.rect;
        if (m_graph.IsSelected({ box.look == Box::Look::Output ? Kind::Output : Kind::Node, box.id })) chosen |= box.rect;
    }
    for (const StateBox& state : m_states)
    {
        all |= state.rect;
        if (m_graph.IsSelected({ Kind::State, state.name })) chosen |= state.rect;
    }
    for (const Arrow& arrow : m_arrows) all |= arrow.labelRect;
    for (const Comment& comment : m_comments)
    {
        all |= comment.rect;
        if (m_graph.IsSelected({ Kind::Comment, comment.id })) chosen |= comment.rect;
    }
    const QRectF shown = chosen.isValid() ? chosen : all;
    if (!shown.isValid()) { m_zoom = 1.0; m_origin = QPointF(width(), height()) / 2.0; update(); return; }
    m_zoom = qBound(Smallest, std::min((width() - 60) / shown.width(), (height() - 130) / shown.height()), 1.0);
    m_origin = QPointF(width() / 2.0, height() / 2.0 + 20) - shown.center() * m_zoom;
    // On whole pixels, so that text stays sharp.
    m_origin = QPointF(std::round(m_origin.x()), std::round(m_origin.y()));
    update();
}

void GraphCanvas::Zoom(double by, const QPointF& around)
{
    const QPointF at = ToGraph(around);
    m_zoom = qBound(Smallest, m_zoom * by, Largest);
    if (std::abs(m_zoom - 1.0) < 0.04) m_zoom = 1.0;
    m_origin = around - at * m_zoom;
    m_origin = QPointF(std::round(m_origin.x()), std::round(m_origin.y()));
    update();
}

// ---------------------------------------------------------------------------------------------------------------------
// Painting

void GraphCanvas::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.fillRect(rect(), GraphPaint::Ground);

    // The paper.
    p.setRenderHint(QPainter::Antialiasing, false);
    for (const auto& [step, color] : { std::pair(Grid, QColor(0x2b, 0x2c, 0x30)), std::pair(Grid * 10, QColor(0x1d, 0x1e, 0x21)) })
    {
        const double each = step * m_zoom;
        if (each < 8) continue;
        p.setPen(color);
        for (double x = std::fmod(m_origin.x(), each); x < width(); x += each) p.drawLine(QPointF(x, 0), QPointF(x, height()));
        for (double y = std::fmod(m_origin.y(), each); y < height(); y += each) p.drawLine(QPointF(0, y), QPointF(width(), y));
    }
    p.setRenderHint(QPainter::Antialiasing);

    p.save();
    p.translate(m_origin);
    p.scale(m_zoom, m_zoom);
    PaintComments(p);
    if (m_view.IsPose()) PaintPose(p);
    else if (m_view.IsMachine()) PaintMachine(p);
    else PaintSpace(p);
    p.restore();

    if (m_doing == Doing::Marquee && m_moved)
    {
        p.setPen(Theme::Accent);
        p.setBrush(QColor(0x4a, 0x8c, 0xff, 40));
        p.drawRect(QRectF(m_press, m_last).normalized());
    }
    PaintTrail(p);
}

QList<QPair<QString, GraphEdit::View>> GraphCanvas::Trail() const
{
    QList<QPair<QString, GraphEdit::View>> trail = m_graph.Trail();
    if (!trail.isEmpty()) trail.prepend({ m_graph.Name(), {} });
    return trail;
}

QList<QRectF> GraphCanvas::TrailRects() const
{
    QList<QRectF> rects;
    double x = 20;
    for (const auto& [name, view] : Trail())
    {
        const double wide = Wide(name, 14);
        rects.push_back(QRectF(x, 14, wide + 2, 26));
        x += wide + 24;
    }
    return rects;
}

int GraphCanvas::TrailAt(const QPointF& at) const
{
    const QList<QRectF> rects = TrailRects();
    for (int i = 0; i < rects.size(); ++i) if (rects[i].contains(at)) return i;
    return -1;
}

QRectF GraphCanvas::ParentRect() const
{
    if (!m_graph.IsFixed(m_view)) return QRectF();
    const QList<QRectF> rects = TrailRects();
    return QRectF(rects.isEmpty() ? 20 : rects.last().right() + 16, 14, Wide("child of " + m_graph.ParentName(), 13) + 2, 26);
}

void GraphCanvas::PaintOwn(QPainter& p, const QPointF& at) const
{
    p.setPen(QPen(QColor(0x14, 0x14, 0x16), 1.5));
    p.setBrush(QColor(0xf4, 0xc9, 0x4e));
    p.drawEllipse(at, 5, 5);
}

void GraphCanvas::PaintTrail(QPainter& p)
{
    if (const QRectF rect = ParentRect(); !rect.isNull())
    {
        p.setFont(Sized(13));
        p.setPen(m_doing == Doing::Nothing && rect.contains(mapFromGlobal(QCursor::pos())) ? Theme::Text : Theme::Faint);
        p.drawText(rect, Qt::AlignVCenter, "child of " + m_graph.ParentName());
    }
    const auto trail = Trail();
    const QList<QRectF> rects = TrailRects();
    const int under = m_doing == Doing::Nothing ? TrailAt(mapFromGlobal(QCursor::pos())) : -1;
    p.setFont(Sized(14));
    for (int i = 0; i < trail.size(); ++i)
    {
        p.setPen(i + 1 == trail.size() ? QColor(Qt::white) : i == under ? Theme::Text : Theme::Muted);
        p.drawText(rects[i], Qt::AlignVCenter, trail[i].first);
        if (i + 1 < trail.size()) Theme::DrawIcon(p, "fold", QRectF(rects[i].right() + 4, 21, 13, 13), Theme::Faint);
    }
}

void GraphCanvas::Curve(QPainter& p, const QPointF& from, const QPointF& to, const QColor& color, bool pose, double opacity) const
{
    const double a = from.x() + 17, b = to.x() - 17;
    const double bend = qBound(14.0, std::abs(b - a) * 0.5 + std::abs(to.y() - from.y()) * 0.05, 150.0);
    QPainterPath path(from);
    path.lineTo(a, from.y());
    path.cubicTo(a + bend, from.y(), b - bend, to.y(), b, to.y());
    path.lineTo(to);
    QColor ink = color;
    ink.setAlphaF(float(opacity));
    p.setPen(QPen(ink, pose ? 4 : 2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);
    p.drawPath(path);
}

void GraphCanvas::PaintPose(QPainter& p)
{
    const bool live = m_graph.IsRunning();
    for (const Wire& wire : m_wires)
    {
        const Box& from = m_boxes[wire.from];
        const Pin& source = from.pins[wire.fromPin];
        const bool runs = !live || !source.pose || m_graph.Now(from.engineId);
        const bool lit = m_hovered == wire.from || m_hovered == wire.to;
        Curve(p, source.at, m_boxes[wire.to].pins[wire.toPin].at, GraphPaint::Of(source.type), source.pose, runs || lit ? (source.pose ? 1.0 : 0.92) : 0.28);
    }
    for (const Box& box : m_boxes) PaintBox(p, box);

    if (m_doing == Doing::Wire && m_box >= 0 && m_box < m_boxes.size())
    {
        const Pin& pin = m_boxes[m_box].pins[m_pin];
        const QPointF at = ToGraph(m_last);
        pin.out ? Curve(p, pin.at, at, GraphPaint::Of(pin.type), pin.pose, 1.0) : Curve(p, at, pin.at, GraphPaint::Of(pin.type), pin.pose, 1.0);
    }
}

double GraphCanvas::CommentHead() const { return qBound(28.0, 25.0 / m_zoom, 72.0); }

void GraphCanvas::PaintComments(QPainter& p)
{
    for (const Comment& comment : m_comments)
    {
        const bool selected = m_graph.IsSelected({ Kind::Comment, comment.id });
        const double head = std::min(CommentHead(), comment.rect.height());
        QColor body = comment.color, heading = comment.color.darker(125);
        body.setAlpha(38);
        heading.setAlpha(205);
        p.setPen(Qt::NoPen);
        p.setBrush(body);
        p.drawRoundedRect(comment.rect, 3, 3);
        p.setBrush(heading);
        p.drawRoundedRect(QRectF(comment.rect.topLeft(), QSizeF(comment.rect.width(), head)), 3, 3);
        p.setPen(QPen(selected ? QColor(0x3b, 0x8e, 0xea) : heading, (selected ? 1.5 : 1.0) / std::min(1.0, m_zoom)));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(comment.rect, 3, 3);

        p.setFont(Sized(int(head * 0.54), true));
        p.setPen(QColor(0xf2, 0xf2, 0xf4));
        const QRectF text = QRectF(comment.rect.topLeft(), QSizeF(comment.rect.width(), head)).adjusted(head * 0.36, 0, -6, 0);
        p.drawText(text, Qt::AlignVCenter, p.fontMetrics().elidedText(comment.text, Qt::ElideRight, int(text.width())));
    }
}

void GraphCanvas::PaintBox(QPainter& p, const Box& box)
{
    const Json* now = m_graph.Now(box.engineId);
    const bool value = !box.pins.isEmpty() && !box.pins.last().pose;
    const bool output = box.look == Box::Look::Output;
    const bool dim = m_graph.IsRunning() && !value && !output && !now;
    const bool muted = m_graph.IsMuted(m_view, box.id);
    const bool selected = m_graph.IsSelected({ output ? Kind::Output : Kind::Node, box.id });
    const QRectF& r = box.rect;

    p.save();
    if (dim && !selected) p.setOpacity(0.45);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(0, 0, 0, 70));
    p.drawRoundedRect(r.adjusted(-1, 1, 1, 6), 4, 4);
    p.setBrush(GraphPaint::Body);
    p.drawRoundedRect(r, 2, 2);

    if (box.look == Box::Look::Get)
    {
        p.setBrush(box.head);
        p.drawRoundedRect(QRectF(r.left(), r.top(), r.width(), 4), 1.5, 1.5);
        p.setFont(Sized(12));
        GraphPaint::DrawExpression(p, QRectF(r.left() + 12, box.pins.last().at.y() - 13, r.width() - 12 - Inset - Gap + 2, 26), box.title, m_graph);
    }
    else if (box.look == Box::Look::Sign)
    {
        p.setFont(Sized(box.sign.size() < 3 ? 22 : 14, true));
        p.setPen(QColor(0xa8, 0xaa, 0xb0));
        double left = r.left();
        for (const Pin& pin : box.pins) if (!pin.out) left = std::max(left, pin.box.isNull() ? pin.at.x() + 8 : pin.box.right());
        p.drawText(QRectF(left, r.top(), r.right() - Inset - 8 - left, r.height()), Qt::AlignCenter, box.sign);
    }
    else
    {
        p.setBrush(box.head);
        p.drawRoundedRect(QRectF(r.left(), r.top(), r.width(), box.headHeight), 2, 2);
        double x = r.left() + 10;
        if (box.function)
        {
            QFont sign("Times New Roman");
            sign.setPixelSize(17);
            sign.setBold(true);
            sign.setItalic(true);
            p.setFont(sign);
            p.setPen(QColor(0xcf, 0xdc, 0xcb));
            p.drawText(QPointF(r.left() + 10, r.top() + 17), "f");
            x += 18;
        }
        p.setFont(Sized(12, true));
        p.setPen(QColor(0xec, 0xec, 0xee));
        p.drawText(QPointF(x, r.top() + 16.5), box.title);
        if (!box.sub.isEmpty())
        {
            p.setFont(Sized(11, false, true));
            p.setPen(QColor(255, 255, 255, 158));
            p.drawText(QPointF(x, r.top() + 31), box.sub);
        }
    }

    const Pin* dragged = m_doing == Doing::Wire && m_box >= 0 && m_box < m_boxes.size() ? &m_boxes[m_box].pins[m_pin] : nullptr;
    for (int i = 0; i < box.pins.size(); ++i)
    {
        const Pin& pin = box.pins[i];
        const QColor color = GraphPaint::Of(pin.type);
        const bool hovered = m_hoveredPin == i && m_hovered >= 0 && m_hovered < m_boxes.size() && m_boxes[m_hovered].id == box.id;
        p.save();
        if (dragged && &pin != dragged)
        {
            const bool fits = Fits(*dragged, pin) && box.id != m_boxes[m_box].id;
            if (!fits) p.setOpacity(p.opacity() * 0.28);
            else
            {
                p.setPen(Qt::NoPen);
                p.setBrush(QColor(255, 255, 255, hovered ? 90 : 40));
                p.drawEllipse(pin.at, 9, 9);
            }
        }
        else if (hovered)
        {
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(255, 255, 255, 36));
            p.drawEllipse(pin.at, 10, 10);
        }
        pin.pose ? GraphPaint::Figure(p, pin.at, color, pin.wired) : GraphPaint::Dot(p, pin.at, color, pin.wired);

        if (box.look != Box::Look::Sign && box.look != Box::Look::Get && !pin.label.isEmpty())
        {
            p.setFont(Sized(12));
            p.setPen(QColor(0xda, 0xdb, 0xde));
            if (pin.out) p.drawText(QRectF(r.left(), pin.at.y() - 13, pin.at.x() - Gap - r.left(), 26), Qt::AlignVCenter | Qt::AlignRight, pin.label);
            else p.drawText(QRectF(pin.at.x() + Gap, pin.at.y() - 13, r.width(), 26), Qt::AlignVCenter, pin.label);
        }
        if (!pin.box.isNull())
        {
            const GraphEdit::Mistake* wrong = m_graph.MistakeOf(box.engineId, pin.path);
            p.setPen(QPen(wrong ? Theme::Bad : QColor(0x96, 0x97, 0x9b, hovered ? 255 : 200), 1));
            p.setBrush(QColor(0x16, 0x17, 0x19));
            p.drawRect(pin.box.adjusted(0.5, 0.5, -0.5, -0.5));
            if (pin.value.is_boolean())
            {
                if (pin.value.get<bool>())
                {
                    p.setPen(QPen(QColor(0xeb, 0xeb, 0xeb), 1.6));
                    const QPointF tick[] = { pin.box.topLeft() + QPointF(3, 6.2), pin.box.topLeft() + QPointF(5.2, 9), pin.box.topLeft() + QPointF(9.5, 3) };
                    p.drawPolyline(tick, 3);
                }
            }
            else
            {
                p.setFont(Sized(11));
                const QRectF inside = pin.box.adjusted(5, 0, -4, 0);
                if (pin.value.is_string() && (pin.type != "clip" || !m_graph.NamesOf("clip").contains(pin.written))) GraphPaint::DrawExpression(p, inside, pin.written, m_graph);
                else { p.setPen(pin.value.is_null() ? Theme::Faint : QColor(0xcd, 0xce, 0xd2)); p.drawText(inside, Qt::AlignVCenter, p.fontMetrics().elidedText(pin.written, Qt::ElideRight, int(inside.width()) + 1)); }
            }
        }
        p.restore();
    }

    // How far its clip is.
    if (now && now->contains("now") && (*now)["now"].contains("Length") && Number((*now)["now"], "Length") > 0)
    {
        const double part = qBound(0.0, Number((*now)["now"], "Time") / Number((*now)["now"], "Length"), 1.0);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0x36, 0x38, 0x3c));
        p.drawRect(QRectF(r.left(), r.bottom() - 3, r.width(), 3));
        p.setBrush(QColor(0xec, 0xec, 0xef));
        p.drawRect(QRectF(r.left(), r.bottom() - 3, r.width() * part, 3));
    }
    p.setOpacity(1.0);

    bool wrong = false;
    for (const GraphEdit::Mistake& mistake : m_graph.Mistakes()) wrong = wrong || (!box.id.isEmpty() && (mistake.node == box.engineId || mistake.node.startsWith(box.engineId + '/')));
    p.setBrush(Qt::NoBrush);
    if (wrong || muted)
    {
        const QColor ink = wrong ? Theme::Bad : Theme::Limit;
        p.setPen(QPen(ink, 1.5));
        p.drawRoundedRect(r.adjusted(-1, -1, 1, 1), 2.5, 2.5);
        Theme::DrawIcon(p, wrong ? "warn" : "eye", QRectF(r.right() - 18, r.top() + 4, 14, 14), box.look == Box::Look::Get || box.look == Box::Look::Sign ? ink : QColor(Qt::white));
    }
    if (selected)
    {
        p.setPen(QPen(QColor(0x3b, 0x8e, 0xea), 1.5));
        p.drawRoundedRect(r.adjusted(-1.25, -1.25, 1.25, 1.25), 2.5, 2.5);
    }
    if (m_graph.HasOwn(m_view, box.id)) PaintOwn(p, r.topLeft() + QPointF(1, 1));
    p.restore();
}

void GraphCanvas::PaintMachine(QPainter& p)
{
    const Json* machine = m_graph.MachineAt(m_view);
    if (!machine) return;
    GraphEdit::View around = m_view;
    const QString id = around.steps.takeLast(), engineId = m_graph.EngineId(around, id);
    const Json* live = m_graph.Now(engineId);
    const Json shares = live ? live->value("states", Json::object()) : Json::object();
    const int taken = live ? live->value("arrow", -1) : -1;

    p.setFont(Sized(13));
    for (const bool top : { false, true })                  // the selected one over the others
        for (const Arrow& arrow : m_arrows)
        {
            const bool selected = m_graph.IsSelected({ Kind::Arrow, QString(), arrow.index });
            if (selected != top) continue;
            const bool runs = taken == arrow.index;
            const bool wrong = m_graph.MistakeOf(engineId, QString("arrows.%1.when").arg(arrow.index)) || m_graph.MistakeOf(engineId, QString("arrows.%1.time").arg(arrow.index));
            const QColor ink = selected ? Theme::Accent : runs ? QColor(0x7f, 0xd0, 0xb3) : wrong ? Theme::Bad : QColor(0x8b, 0x8d, 0x94);
            if (arrow.off) p.setOpacity(0.4);
            p.setPen(QPen(ink, selected || runs ? 2.5 : 1.7, arrow.off ? Qt::DashLine : Qt::SolidLine));
            const QLineF line(arrow.a, arrow.b);
            const QPointF way = line.length() > 0 ? QPointF(line.dx(), line.dy()) / line.length() : QPointF(1, 0), aside(-way.y(), way.x());
            p.drawLine(arrow.a, arrow.b - way * 9);
            p.setPen(Qt::NoPen);
            p.setBrush(ink);
            const QPointF tip[] = { arrow.b, arrow.b - way * 11 + aside * 5.5, arrow.b - way * 11 - aside * 5.5 };
            p.drawPolygon(tip, 3);
            if (arrow.from == "*")
            {
                const double wide = Wide("Any state", 12, true) + 18;
                const QRectF mark(arrow.a.x() - wide / 2, arrow.a.y() - 22, wide, 22);
                p.setBrush(QColor(0x9a, 0x9a, 0x9f));
                p.drawRoundedRect(mark, 11, 11);
                p.setFont(Sized(12, true));
                p.setPen(Theme::Back);
                p.drawText(mark, Qt::AlignCenter, "Any state");
                p.setFont(Sized(13));
            }
            p.setPen(QPen(selected ? Theme::Accent : wrong ? Theme::Bad : QColor(0x3a, 0x3a, 0x3d), 1.2));
            p.setBrush(selected ? Theme::Chosen : QColor(0x1f, 0x1f, 0x21));
            p.drawRoundedRect(arrow.labelRect, 13, 13);
            p.setPen(selected ? QColor(Qt::white) : QColor(0xc6, 0xc6, 0xcb));
            p.drawText(arrow.labelRect.adjusted(10, 0, -10, 0), Qt::AlignCenter, p.fontMetrics().elidedText(arrow.label, Qt::ElideRight, int(arrow.labelRect.width()) - 18));
            if (m_graph.HasOwn(m_view, '#' + QString::number(arrow.index))) PaintOwn(p, arrow.labelRect.topLeft() + QPointF(5, 3));
            p.setOpacity(1.0);
        }

    if (m_doing == Doing::NewArrow)
    {
        for (const StateBox& state : m_states)
            if (state.name == m_state) { p.setPen(QPen(Theme::Accent, 2.5)); p.drawLine(state.rect.center(), ToGraph(m_last)); }
    }

    for (int i = 0; i < m_states.size(); ++i)
    {
        const StateBox& state = m_states[i];
        const double share = shares.value(state.name.toStdString(), 0.0);
        const bool selected = m_graph.IsSelected({ Kind::State, state.name });
        const auto mix = [share](const QColor& a, const QColor& b) { return QColor::fromRgbF(float(a.redF() + (b.redF() - a.redF()) * share), float(a.greenF() + (b.greenF() - a.greenF()) * share), float(a.blueF() + (b.blueF() - a.blueF()) * share)); };
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0, 0, 0, 70));
        p.drawRoundedRect(state.rect.adjusted(-1, 1, 1, 5), 12, 12);
        p.setPen(QPen(selected ? QColor(0x3b, 0x8e, 0xea) : mix(QColor(0x11, 0x11, 0x12), QColor(0x7f, 0xd0, 0xb3)), selected || share > 0 ? 2 : 1.2));
        p.setBrush(mix(GraphPaint::Body, QColor(0x2f, 0x55, 0x48)));
        p.drawRoundedRect(state.rect, 11, 11);
        const QRectF inside = state.rect.adjusted(16, 11, -12, -11);
        p.setFont(Sized(14, true));
        p.setPen(Qt::white);
        p.drawText(QRectF(inside.left(), inside.top(), inside.width(), 22), Qt::AlignVCenter, p.fontMetrics().elidedText(state.name, Qt::ElideRight, int(inside.width())));
        p.setFont(Sized(13));
        p.setPen(share > 0 ? QColor(0xa9, 0xcf, 0xc1) : Theme::Faint);
        p.drawText(QRectF(inside.left(), inside.top() + 22, inside.width(), 22), Qt::AlignVCenter, p.fontMetrics().elidedText(state.sub, Qt::ElideRight, int(inside.width())));

        // The ring from which arrows are dragged.
        if (m_hovered == i && m_hoveredPin == 1 && m_doing == Doing::Nothing && !m_graph.IsFixed(m_view))
        {
            p.setPen(QPen(Theme::Accent, 2));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(state.rect.adjusted(-3, -3, 3, 3), 13, 13);
        }
        if (m_graph.HasOwn(m_view, state.name)) PaintOwn(p, state.rect.topLeft() + QPointF(3, 3));
        if (Text(*machine, "start") == state.name)
        {
            const double wide = Wide("Start", 12, true) + 16;
            const QRectF mark(state.rect.left() + 14, state.rect.top() - 13, wide, 22);
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(0xdc, 0xdc, 0xde));
            p.drawRoundedRect(mark, 11, 11);
            p.setFont(Sized(12, true));
            p.setPen(Theme::Back);
            p.drawText(mark, Qt::AlignCenter, "Start");
        }
    }
}

void GraphCanvas::PaintSpace(QPainter& p)
{
    const Json* space = m_graph.SpaceAt(m_view.space);
    if (!space) return;
    const QRectF field = FieldRect();
    p.setPen(QColor(0x3d, 0x3f, 0x45));
    p.setBrush(QColor(0x1c, 0x1d, 0x20));
    p.drawRect(field);

    // About ten lines for each axis, at round numbers.
    const auto lines = [&](const Axis& axis, bool up) {
        const double rough = (axis.max - axis.min) / 11, ten = std::pow(10.0, std::floor(std::log10(rough)));
        const double step = rough <= ten ? ten : rough <= 2 * ten ? 2 * ten : rough <= 5 * ten ? 5 * ten : 10 * ten;
        p.setFont(Sized(12));
        for (double number = std::ceil(axis.min / step - 1e-6); number * step <= axis.max + step * 1e-6; ++number)
        {
            const double at = number * step, on = ((at - axis.min) / (axis.max - axis.min) * 2 - 1) * Field;
            p.setPen(QPen(number == 0 ? QColor(0x4a, 0x4c, 0x53) : QColor(0x2b, 0x2d, 0x31), 1));
            up ? p.drawLine(QPointF(field.left(), -on), QPointF(field.right(), -on)) : p.drawLine(QPointF(on, field.top()), QPointF(on, field.bottom()));
            p.setPen(QColor(0x85, 0x87, 0x8e));
            const QString text = QString::number(number == 0 ? 0.0 : at, 'g', 5);
            up ? p.drawText(QRectF(field.left() - 50, -on - 9, 40, 18), Qt::AlignVCenter | Qt::AlignRight, text) : p.drawText(QRectF(on - 30, field.bottom() + 6, 60, 18), Qt::AlignCenter, text);
        }
        p.setFont(Sized(13));
        p.setPen(QColor(0xb9, 0xb9, 0xbe));
        p.save();
        if (up) { p.translate(field.left() - 44, 0); p.rotate(-90); }
        p.drawText(up ? QRectF(-200, -10, 400, 20) : QRectF(-200, field.bottom() + 28, 400, 20), Qt::AlignCenter, axis.title);
        p.restore();
    };
    lines(AxisOf("x").value_or(Axis()), false);
    if (const std::optional<Axis> y = AxisOf("y")) lines(*y, true);

    // The node that plays it now, wherever it is.
    const Json* playing = nullptr;
    double most = 0;
    const Json nothing = Json::object();
    const Json& nodes = m_graph.IsRunning() && m_graph.NowAll().contains("nodes") ? m_graph.NowAll()["nodes"] : nothing;
    for (const auto& [id, node] : nodes.items())
        if (node.contains("now") && Text(node["now"], "File") == m_view.space && Number(node, "weight") >= most) { most = Number(node, "weight"); playing = &node["now"]; }

    const Json* known = m_graph.SpaceNow(m_view.space);
    const Json points = space->value("points", Json::array());

    // What is mixed with what: the three clips round the place.
    p.setPen(QPen(QColor(0x45, 0x48, 0x50), 1.2));
    for (const Json& line : known ? known->value("lines", Json::array()) : Json::array())
        if (const size_t a = line[0].get<size_t>(), b = line[1].get<size_t>(); a < points.size() && b < points.size()) p.drawLine(FieldToPaper(AtOf(points[a])), FieldToPaper(AtOf(points[b])));

    QList<QPointF> places;
    for (const Json& point : points) places.push_back(FieldToPaper(AtOf(point)));
    for (int i = 0; i < int(points.size()); ++i)
    {
        const Json& point = points[size_t(i)];
        const QString clip = Text(point, "clip");
        const bool found = known && i < int((*known)["points"].size()) && (*known)["points"][size_t(i)].value("found", true);
        const QPointF on = places[i];
        const double share = playing && playing->contains("Clips") ? Number((*playing)["Clips"], clip.toStdString().c_str()) : 0.0;
        const bool selected = m_graph.IsSelected({ Kind::Point, QString(), i });

        const QPointF shape[] = { on + QPointF(0, -7), on + QPointF(7, 0), on + QPointF(0, 7), on + QPointF(-7, 0) };
        p.setPen(QPen(selected ? QColor(Qt::white) : QColor(0x16, 0x17, 0x19), 1.4));
        p.setBrush(!found && known ? Theme::Bad : selected ? Theme::Accent : share > 0 ? QColor(0xdf, 0xe0, 0xe3) : QColor(0x8b, 0x8d, 0x94));
        p.drawPolygon(shape, 4);
        p.setPen(share > 0 || selected ? QColor(Qt::white) : QColor(0xa9, 0xab, 0xb1));
        // Beside it, or below when there is another one; on a strip the line goes through what is beside it.
        const bool crowded = !AxisOf("y") || std::any_of(places.begin(), places.end(), [&](const QPointF& other) { return other.x() > on.x() + 1 && other.x() < on.x() + Wide(clip, 13) + 60 && std::abs(other.y() - on.y()) < 16; });
        const QPointF text = on + (AxisOf("y") ? QPointF(13, crowded ? 20 : 4.5) : QPointF(-Wide(clip, 13) / 2, 26));
        const QString part = share > 0 ? QString::number(qRound(share * 100)) + '%' : QString();
        // No line goes through a name.
        if (FieldRect().contains(text)) p.fillRect(QRectF(text + QPointF(-3, -12), QSizeF(Wide(clip, 13) + (part.isEmpty() ? 6 : 13 + Wide(part, 13)), 16)), QColor(0x1c, 0x1d, 0x20));
        p.drawText(text, clip);
        if (!part.isEmpty()) { p.setPen(QColor(0x8d, 0x90, 0x98)); p.drawText(text + QPointF(Wide(clip, 13) + 7, 0), part); }
    }
    if (playing && playing->contains("Place"))
    {
        const QPointF at = FieldToPaper(AtOf(*playing, "Place"));
        p.setPen(QPen(Qt::white, 2.2));
        p.drawLine(at - QPointF(9, 0), at + QPointF(9, 0));
        p.drawLine(at - QPointF(0, 9), at + QPointF(0, 9));
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// What is under the mouse

int GraphCanvas::BoxAt(const QPointF& at) const
{
    for (int i = int(m_boxes.size()) - 1; i >= 0; --i)
        if (m_boxes[i].rect.contains(at)) return i;
    return -1;
}

bool GraphCanvas::PinAt(const QPointF& at, int* box, int* pin) const
{
    double nearest = 11.0;
    for (int i = 0; i < m_boxes.size(); ++i)
        for (int k = 0; k < m_boxes[i].pins.size(); ++k)
            if (const double away = QLineF(at, m_boxes[i].pins[k].at).length(); away < nearest) { nearest = away; *box = i; *pin = k; }
    return nearest < 11.0;
}

int GraphCanvas::StateAt(const QPointF& at, bool* edge) const
{
    for (int i = int(m_states.size()) - 1; i >= 0; --i)
        if (m_states[i].rect.adjusted(-6, -6, 6, 6).contains(at))
        {
            if (edge) *edge = !m_states[i].rect.adjusted(9, 9, -9, -9).contains(at);
            return i;
        }
    return -1;
}

int GraphCanvas::CommentAt(const QPointF& at, Qt::Edges* edges) const
{
    const double near = 6 / m_zoom;
    for (int i = int(m_comments.size()) - 1; i >= 0; --i)
    {
        const QRectF& r = m_comments[i].rect;
        if (!r.adjusted(-near, -near, near, near).contains(at)) continue;
        Qt::Edges on;
        if (std::abs(at.x() - r.left()) < near) on |= Qt::LeftEdge;
        if (std::abs(at.x() - r.right()) < near) on |= Qt::RightEdge;
        if (std::abs(at.y() - r.top()) < near) on |= Qt::TopEdge;
        if (std::abs(at.y() - r.bottom()) < near) on |= Qt::BottomEdge;
        if (!on && at.y() > r.top() + CommentHead()) continue;
        if (edges) *edges = on;
        return i;
    }
    return -1;
}

QList<GraphEdit::Item> GraphCanvas::Carried() const
{
    QList<GraphEdit::Item> all = m_graph.Selected();
    const auto carry = [&all](const GraphEdit::Item& item) { if (!all.contains(item)) all.push_back(item); };
    for (const Comment& comment : m_comments)
    {
        if (!m_graph.IsSelected({ Kind::Comment, comment.id })) continue;
        for (const Box& box : m_boxes) if (comment.rect.contains(box.rect)) carry({ box.look == Box::Look::Output ? Kind::Output : Kind::Node, box.id });
        for (const StateBox& state : m_states) if (comment.rect.contains(state.rect)) carry({ Kind::State, state.name });
        for (const Comment& other : m_comments) if (other.id != comment.id && comment.rect.contains(other.rect)) carry({ Kind::Comment, other.id });
    }
    return all;
}

QRect GraphCanvas::CommentRect(const QString& id) const
{
    for (const Comment& comment : m_comments) if (comment.id == id) return QRectF(ToWidget(comment.rect.topLeft()), comment.rect.size() * m_zoom).toRect();
    return QRect();
}

int GraphCanvas::ArrowAt(const QPointF& at) const
{
    for (int i = int(m_arrows.size()) - 1; i >= 0; --i) if (m_arrows[i].labelRect.contains(at)) return i;
    for (int i = int(m_arrows.size()) - 1; i >= 0; --i) if (ToLine(at, m_arrows[i].a, m_arrows[i].b) < 6) return i;
    return -1;
}

int GraphCanvas::PointAt(const QPointF& at) const
{
    const Json* space = m_graph.SpaceAt(m_view.space);
    const Json points = space ? space->value("points", Json::array()) : Json::array();
    int nearest = -1;
    double least = 14;
    for (int i = 0; i < int(points.size()); ++i)
    {
        const QPointF on = AtOf(points[size_t(i)]);
        if (const double away = QLineF(at, FieldToPaper(on)).length(); away < least) { least = away; nearest = i; }
    }
    return nearest;
}

bool GraphCanvas::Fits(const Pin& a, const Pin& b) const
{
    if (a.out == b.out || a.pose != b.pose) return false;
    if (a.pose) return true;
    const QString& from = a.out ? a.type : b.type;
    const QString& to = a.out ? b.type : a.type;
    if (from == to || from == "any" || to == "any") return true;
    if (to == "float") return from == "int" || from == "bool";
    const auto isChoice = [](const QString& type) { return type == "float" || type == "int" || type == "bool" || type == "vec2" || type == "vec3" || type == "clip" || type == "mask" || type == "blend space"; };
    return to == "enum" && !isChoice(from);
}

QPoint GraphCanvas::PointOf(const QString& node) const
{
    for (const Box& box : m_boxes) if (box.id == node) return ToWidget(QPointF(box.rect.center().x(), box.rect.top() + 12)).toPoint();
    for (const StateBox& state : m_states) if (state.name == node) return ToWidget(state.rect.center()).toPoint();
    return QPoint(-1, -1);
}

QPoint GraphCanvas::PinOf(const QString& node, const QString& path) const
{
    for (const Box& box : m_boxes)
        if (box.id == node)
            for (const Pin& pin : box.pins) if (pin.path == path && (pin.out == path.isEmpty() || box.look == Box::Look::Output)) return ToWidget(pin.at).toPoint();
    return QPoint(-1, -1);
}

QPoint GraphCanvas::ArrowPoint(int index) const
{
    for (const Arrow& arrow : m_arrows) if (arrow.index == index) return ToWidget(arrow.middle).toPoint();
    return QPoint(-1, -1);
}

// ---------------------------------------------------------------------------------------------------------------------
// The mouse

void GraphCanvas::mousePressEvent(QMouseEvent* e)
{
    if (m_line) m_line->clearFocus();
    if (m_heading) m_heading->clearFocus();
    setFocus();
    if (m_doing != Doing::Nothing || !m_graph.IsOpen()) return;
    m_press = m_last = e->position();
    m_moved = false;
    m_pressedOnly = false;
    m_owed = QPointF();
    static int serial = 0;
    m_gesture = QString("canvas %1").arg(++serial);

    if (e->button() == Qt::RightButton || e->button() == Qt::MiddleButton) { m_doing = Doing::Pan; return; }
    if (e->button() != Qt::LeftButton) return;
    if (const int step = TrailAt(e->position()); step >= 0)
    {
        m_graph.Show(Trail()[step].second);
        return;
    }
    if (ParentRect().contains(e->position())) { emit GraphAsked(m_graph.ParentPath()); return; }

    const QPointF at = ToGraph(m_press);
    const bool more = e->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier);
    const auto pick = [&](const GraphEdit::Item& item) {
        QList<GraphEdit::Item> now = m_graph.Selected();
        if (more) now.contains(item) ? void(now.removeAll(item)) : now.push_back(item);
        else if (now.contains(item)) { m_pressedOnly = now.size() > 1; return; }
        else now = { item };
        m_graph.Select(now);
    };
    const auto comment = [&] {
        Qt::Edges edges;
        const int found = CommentAt(at, &edges);
        if (found < 0) return false;
        const QString id = m_comments[found].id;
        if (edges) { m_graph.Select({ { Kind::Comment, id } }); m_edges = edges; m_doing = Doing::Resize; return true; }
        pick({ Kind::Comment, id });
        m_carried = Carried();
        m_doing = Doing::Move;
        return true;
    };

    if (m_view.IsSpace())
    {
        if (const int point = PointAt(at); point >= 0) { m_graph.Select({ { Kind::Point, QString(), point } }); m_doing = Doing::Point; m_box = point; return; }
        m_graph.Select({});
        m_doing = Doing::Place;
        mouseMoveEvent(e);
        return;
    }
    if (m_view.IsMachine())
    {
        bool edge = false;
        const int state = StateAt(at, &edge), arrow = state < 0 ? ArrowAt(at) : -1;
        if (state >= 0 && edge && !more) { m_doing = Doing::NewArrow; m_state = m_states[state].name; return; }
        if (state >= 0) { pick({ Kind::State, m_states[state].name }); m_carried = Carried(); m_doing = Doing::Move; return; }
        if (arrow >= 0) { pick({ Kind::Arrow, QString(), m_arrows[arrow].index }); return; }
        if (comment()) return;
        m_doing = Doing::Marquee;
        return;
    }

    int box = -1, pin = -1;
    if (PinAt(at, &box, &pin))
    {
        const Pin& found = m_boxes[box].pins[pin];
        if (e->modifiers() & Qt::AltModifier)
        {
            if (found.out) m_graph.DisconnectOutput(m_boxes[box].id);
            else m_graph.Disconnect({ m_boxes[box].id, found.path });
            return;
        }
        if (e->modifiers() & Qt::ControlModifier && !found.out && found.wired)
        {
            // Takes the end of the wire off, to put it somewhere else.
            for (const Wire& wire : m_wires)
                if (wire.to == box && wire.toPin == pin)
                {
                    const QString from = m_boxes[wire.from].id, out = m_boxes[wire.from].pins[wire.fromPin].path;
                    m_graph.Disconnect({ m_boxes[box].id, found.path });
                    for (m_box = 0; m_box < m_boxes.size() && m_boxes[m_box].id != from; ++m_box) {}
                    for (m_pin = 0; m_box < m_boxes.size() && m_pin < m_boxes[m_box].pins.size() && !(m_boxes[m_box].pins[m_pin].out && m_boxes[m_box].pins[m_pin].path == out); ++m_pin) {}
                    if (m_box < m_boxes.size() && m_pin < m_boxes[m_box].pins.size()) m_doing = Doing::Wire;
                    return;
                }
        }
        m_box = box;
        m_pin = pin;
        m_doing = Doing::Wire;
        if (m_graph.IsFixed(m_view)) pick({ m_boxes[box].look == Box::Look::Output ? Kind::Output : Kind::Node, m_boxes[box].id });
        return;
    }
    box = BoxAt(at);
    if (box >= 0)
    {
        for (int k = 0; k < m_boxes[box].pins.size(); ++k)
            if (m_boxes[box].pins[k].box.adjusted(-2, -3, 2, 3).contains(at) && !m_boxes[box].pins[k].box.isNull())
            {
                pick({ Kind::Node, m_boxes[box].id });
                EditValue(box, k);
                return;
            }
        const bool output = m_boxes[box].look == Box::Look::Output;
        pick({ output ? Kind::Output : Kind::Node, m_boxes[box].id });
        m_carried = Carried();
        m_doing = Doing::Move;
        return;
    }
    if (comment()) return;
    m_doing = Doing::Marquee;
}

void GraphCanvas::mouseMoveEvent(QMouseEvent* e)
{
    const QPointF now = e->position();
    if (m_doing == Doing::Nothing)
    {
        const QPointF at = ToGraph(now);
        int hovered = -1, pin = -1;
        if (m_view.IsPose()) { if (!PinAt(at, &hovered, &pin)) hovered = BoxAt(at); }
        else if (m_view.IsMachine()) { bool edge = false; hovered = StateAt(at, &edge); pin = edge ? 1 : 0; }
        const bool onTrail = TrailAt(now) >= 0 || ParentRect().contains(now), fixed = m_graph.IsFixed(m_view);
        Qt::Edges edges;
        if (hovered < 0 && !onTrail && !fixed) CommentAt(at, &edges);
        const bool across = edges & (Qt::LeftEdge | Qt::RightEdge), down = edges & (Qt::TopEdge | Qt::BottomEdge);
        const bool falling = edges == (Qt::LeftEdge | Qt::TopEdge) || edges == (Qt::RightEdge | Qt::BottomEdge);
        setCursor(onTrail ? Qt::PointingHandCursor : across && down ? (falling ? Qt::SizeFDiagCursor : Qt::SizeBDiagCursor) : across ? Qt::SizeHorCursor : down ? Qt::SizeVerCursor
            : m_view.IsMachine() && hovered >= 0 && pin == 1 && !fixed ? Qt::CrossCursor : Qt::ArrowCursor);
        if (hovered != m_hovered || pin != m_hoveredPin || onTrail) { m_hovered = hovered; m_hoveredPin = pin; update(); }
        return;
    }
    if (!m_moved && m_doing != Doing::Place && (now - m_press).manhattanLength() < DragStart) return;
    if (!m_moved && (m_doing == Doing::Wire || m_doing == Doing::Move || m_doing == Doing::Resize || m_doing == Doing::NewArrow) && m_graph.Refuses(m_view)) { m_doing = Doing::Nothing; return; }
    m_moved = true;
    const QPointF by = now - m_last;
    m_last = now;

    switch (m_doing)
    {
    case Doing::Pan: setCursor(Qt::ClosedHandCursor); m_origin += by; update(); break;
    case Doing::Move:
    {
        // In steps of the paper; what is left over is kept for the next one.
        m_owed += by / m_zoom;
        const QPointF whole(std::trunc(m_owed.x() / Grid) * Grid, std::trunc(m_owed.y() / Grid) * Grid);
        if (whole.isNull()) break;
        m_owed -= whole;
        m_graph.Move(m_carried, whole, m_gesture);
        break;
    }
    case Doing::Resize:
    {
        m_owed += by / m_zoom;
        const QPointF whole(std::trunc(m_owed.x() / Grid) * Grid, std::trunc(m_owed.y() / Grid) * Grid);
        if (whole.isNull() || m_graph.Selected().size() != 1) break;
        m_owed -= whole;
        QRectF rect;
        for (const Comment& comment : m_comments) if (m_graph.IsSelected({ Kind::Comment, comment.id })) rect = comment.rect;
        if (m_edges & Qt::LeftEdge) rect.setLeft(qMin(rect.left() + whole.x(), rect.right() - 130));
        if (m_edges & Qt::RightEdge) rect.setRight(qMax(rect.right() + whole.x(), rect.left() + 130));
        if (m_edges & Qt::TopEdge) rect.setTop(qMin(rect.top() + whole.y(), rect.bottom() - 65));
        if (m_edges & Qt::BottomEdge) rect.setBottom(qMax(rect.bottom() + whole.y(), rect.top() + 65));
        m_graph.Change([&rect](Json& comment) {
            comment["at"] = { qRound(rect.left()), qRound(rect.top()) };
            comment["size"] = { qRound(rect.width()), qRound(rect.height()) };
        }, m_view, m_graph.Selected().first(), m_gesture);
        break;
    }
    case Doing::Wire:
    {
        int box = -1, pin = -1;
        if (!PinAt(ToGraph(now), &box, &pin)) box = pin = -1;
        m_hovered = box;
        m_hoveredPin = pin;
        update();
        break;
    }
    case Doing::Point:
    {
        const QPointF at = OnField(ToGraph(now));
        const Json* point = m_graph.ObjectOf(m_view, m_graph.Selected().isEmpty() ? GraphEdit::Item() : m_graph.Selected().first());
        m_graph.Set(m_view, m_graph.Selected(), "at", { at.x(), AxisOf("y") || !point ? at.y() : AtOf(*point).y() }, m_gesture);
        break;
    }
    case Doing::Place:
    {
        // The place it plays at: what the node reads is set, as the game would.
        const auto [x, y] = PlaceVariables();
        const QPointF at = OnField(ToGraph(now));
        if (!x.isEmpty()) m_graph.SetVariable(x, at.x());
        if (!y.isEmpty() && AxisOf("y")) m_graph.SetVariable(y, at.y());
        break;
    }
    default: update(); break;
    }
}

void GraphCanvas::mouseReleaseEvent(QMouseEvent* e)
{
    const Doing was = m_doing;
    if (was == Doing::Pan ? e->button() == Qt::LeftButton : e->button() != Qt::LeftButton) return;
    m_doing = Doing::Nothing;
    setCursor(Qt::ArrowCursor);
    const QPointF at = ToGraph(e->position());

    if (was == Doing::Pan && !m_moved && e->button() == Qt::RightButton) { Menu(e->globalPosition().toPoint(), at); return; }
    if (was == Doing::Move && !m_moved && m_pressedOnly)
    {
        // A click on one of several that are selected leaves only that one.
        const int state = m_view.IsMachine() ? StateAt(at) : -1, box = m_view.IsPose() ? BoxAt(at) : -1, comment = CommentAt(at);
        if (state >= 0) m_graph.Select({ { Kind::State, m_states[state].name } });
        else if (box >= 0) m_graph.Select({ { m_boxes[box].look == Box::Look::Output ? Kind::Output : Kind::Node, m_boxes[box].id } });
        else if (comment >= 0) m_graph.Select({ { Kind::Comment, m_comments[comment].id } });
    }
    if (was == Doing::Wire && m_moved) EndWire(e->globalPosition().toPoint());
    if (was == Doing::NewArrow)
    {
        const int to = StateAt(at);
        if (!m_moved) m_graph.Select({ { Kind::State, m_state } });
        else if (to >= 0 && m_states[to].name != m_state) m_graph.AddArrow(m_state, m_states[to].name);
    }
    if (was == Doing::Marquee)
    {
        QList<GraphEdit::Item> found = e->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier) ? m_graph.Selected() : QList<GraphEdit::Item>();
        if (m_moved)
        {
            const QRectF area = QRectF(ToGraph(m_press), at).normalized();
            for (const Box& box : m_boxes)
                if (const GraphEdit::Item item{ box.look == Box::Look::Output ? Kind::Output : Kind::Node, box.id }; box.rect.intersects(area) && !found.contains(item)) found.push_back(item);
            for (const StateBox& state : m_states)
                if (const GraphEdit::Item item{ Kind::State, state.name }; state.rect.intersects(area) && !found.contains(item)) found.push_back(item);
            for (const Comment& comment : m_comments)
                if (const GraphEdit::Item item{ Kind::Comment, comment.id }; area.contains(comment.rect) && !found.contains(item)) found.push_back(item);
        }
        m_graph.Select(found);
    }
    update();
}

void GraphCanvas::mouseDoubleClickEvent(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton) return;
    const QPointF at = ToGraph(e->position());
    if (m_view.IsPose())
    {
        int box = -1, pin = -1;
        if (PinAt(at, &box, &pin)) return;
        box = BoxAt(at);
        if (box >= 0) { m_graph.Select({ { m_boxes[box].look == Box::Look::Output ? Kind::Output : Kind::Node, m_boxes[box].id } }); OpenSelected(); return; }
    }
    else if (m_view.IsMachine())
        if (const int state = StateAt(at); state >= 0) { m_graph.Select({ { Kind::State, m_states[state].name } }); OpenSelected(); return; }
    Qt::Edges edges;
    if (const int comment = CommentAt(at, &edges); comment >= 0) { if (!edges) Write(m_comments[comment].id); return; }
    if (m_view.IsMachine() && ArrowAt(at) >= 0) return;
    if (m_view.IsSpace())
    {
        if (const int point = PointAt(at); point >= 0) { m_graph.Select({ { Kind::Point, QString(), point } }); OpenSelected(); }
        return;
    }
    AddMenu(mapToGlobal(e->position().toPoint()));
}

void GraphCanvas::wheelEvent(QWheelEvent* e) { Zoom(std::pow(1.15, e->angleDelta().y() / 120.0), e->position()); }
void GraphCanvas::leaveEvent(QEvent*) { if (m_doing == Doing::Nothing) { m_hovered = m_hoveredPin = -1; update(); } }

// What a pin is for, or what is wrong with a node.
bool GraphCanvas::event(QEvent* e)
{
    if (e->type() != QEvent::ToolTip) return QWidget::event(e);
    const auto* help = static_cast<QHelpEvent*>(e);
    const QPointF at = ToGraph(help->pos());
    QString text;
    if (m_view.IsPose())
    {
        int box = -1, pin = -1;
        const bool onPin = PinAt(at, &box, &pin);
        if (!onPin) box = BoxAt(at);
        for (int k = 0; box >= 0 && !onPin && k < m_boxes[box].pins.size(); ++k) if (m_boxes[box].pins[k].box.contains(at)) pin = k;
        if (box >= 0)
        {
            for (const GraphEdit::Mistake& mistake : m_graph.Mistakes())
                if (!m_boxes[box].id.isEmpty() && text.isEmpty() && (mistake.node == m_boxes[box].engineId || mistake.node.startsWith(m_boxes[box].engineId + '/'))) text = mistake.message;
            const Json* node = m_graph.NodeAt(m_view, m_boxes[box].id);
            const Json* type = node ? m_graph.TypeOf(Text(*node, "type")) : nullptr;
            if (text.isEmpty() && pin >= 0 && type)
            {
                const Pin& found = m_boxes[box].pins[pin];
                if (found.written.size() > 30) text = found.written;
                else for (const Json& field : m_graph.PinsOf(*node))
                {
                    if (Text(field, "name") == found.path) text = Text(field, "doc");
                    if (Text(field, "name") == "inputs") for (const Json& each : field["fields"]) if ("inputs." + Text(each, "name") == found.path) text = Text(each, "doc");
                }
            }
            if (text.isEmpty() && node && !Text(*node, "doc").isEmpty()) text = Text(*node, "doc");
            if (text.isEmpty() && pin < 0 && type) text = Text(*type, "doc");
        }
    }
    else if (m_view.IsMachine())
    {
        GraphEdit::View around = m_view;
        const QString id = around.steps.takeLast();
        if (const int arrow = ArrowAt(at); arrow >= 0)
        {
            const GraphEdit::Mistake* wrong = m_graph.MistakeOf(m_graph.EngineId(around, id), QString("arrows.%1.when").arg(m_arrows[arrow].index));
            text = wrong ? wrong->message : m_arrows[arrow].label;
        }
    }
    if (text.isEmpty()) QToolTip::hideText();
    else QToolTip::showText(help->globalPos(), text.left(1).toUpper() + text.mid(1), this);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Doing things

void GraphCanvas::EndWire(const QPoint& globalPoint)
{
    if (m_box < 0 || m_box >= m_boxes.size()) return;
    const Box from = m_boxes[m_box];
    const Pin pin = from.pins[m_pin];
    const QPointF at = ToGraph(m_last);
    int box = -1, other = -1;
    if (!PinAt(at, &box, &other))
    {
        // On a node, not on a pin: the first one that fits.
        box = BoxAt(at);
        for (int k = 0; box >= 0 && other < 0 && k < m_boxes[box].pins.size(); ++k) if (Fits(pin, m_boxes[box].pins[k]) && !m_boxes[box].pins[k].wired) other = k;
    }
    const auto connect = [this, pin, from](const QString& id, const Pin& end) {
        const bool done = pin.out ? m_graph.Connect(from.id, pin.path, { id, end.path }) : m_graph.Connect(id, end.path, { from.id, pin.path });
        if (!done) QToolTip::showText(QCursor::pos(), "That would go in a circle", this);
    };
    if (box >= 0)
    {
        if (other >= 0 && box != m_box && Fits(pin, m_boxes[box].pins[other])) connect(m_boxes[box].id, m_boxes[box].pins[other]);
        return;
    }

    // On nothing: a list of what fits, and it is wired at once.
    QList<ListEntry> entries;
    const auto add = [&](const QString& title, const QString& group, const QString& type, const Json& fields) {
        entries.push_back({ title, group, [=, this] {
            m_graph.Together([&] {
                const QString id = m_graph.AddNode(type, at - QPointF(pin.out ? 0 : 120, 0), fields);
                Lay();
                for (const Box& made : QList<Box>(m_boxes))
                    if (made.id == id)
                        for (const Pin& end : made.pins) if (Fits(pin, end)) { connect(id, end); return; }
            });
        } });
    };
    if (!pin.pose && !pin.out)
    {
        for (const Offer& offer : InputOffers(pin.type, pin.label))
            if (Pin give{ QString(), QString(), Text(offer.fields, "valueType"), false, true }; Fits(pin, give)) add(offer.title, offer.group, "Input", offer.fields);
        for (const Json& variable : m_graph.Variables())
            if (Pin give{ QString(), QString(), Text(variable, "type"), false, true }; Fits(pin, give)) add(Text(variable, "name"), "Variables", "Variable", { { "name", variable["name"] } });
    }
    for (const Json& type : m_graph.NodeTypes())
    {
        const bool value = type.value("value", false);
        if (value == pin.pose || Text(type, "type") == "Variable") continue;
        const auto any = [&](const char* kind) { return std::any_of(type["fields"].begin(), type["fields"].end(), [&](const Json& field) { return Text(field, "kind") == kind; }); };
        if (pin.out && !any(pin.pose ? "pose" : "pin")) continue;
        add(Text(type, "title"), Text(type, "category"), Text(type, "type"), Json::object());
    }
    if (pin.pose || pin.out)
    {
        // A call of a function has a place for the wire, or gives the pose that is asked for.
        const auto takes = [&](const QString& type, const QString& function) {
            if (!pin.out) return true;
            for (const Json& field : m_graph.PinsOf({ { "type", type.toStdString() }, { "function", function.toStdString() } }))
                for (const Json& each : field["fields"])
                    if (Pin end{ QString(), QString(), Text(each, "type"), Text(each, "kind") == "pose", false }; Fits(pin, end)) return true;
            return false;
        };
        if (m_graph.Overrides(m_view.function) && takes("Parent", m_view.function)) add("Parent: " + m_view.function, "Functions", "Parent", Json::object());
        for (const auto& [name, graph] : Named(m_graph.Root(), "functions").items())
            if (const QString function = QString::fromStdString(name); function != m_view.function && takes("Function", function)) add(function, "Functions", "Function", { { "function", name } });
        if (!pin.out) for (const QString& name : m_graph.NamesOf("cached pose")) add("Use " + name, "Cached Poses", "UseCachedPose", { { "name", name.toStdString() } });
        if (!pin.out) for (const Offer& offer : InputOffers("pose")) add(offer.title, offer.group, "Input", offer.fields);
    }
    InSections(entries);
    ListPopup::Open(this, entries, true, 300)->MoveTo(globalPoint);
}

// Poses go in at the function itself, so a new one is only made there; what is there can be put down in its states too.
// A value can be put down as often as one likes. No type: all of them, and one that is still to be given a type.
QList<GraphCanvas::Offer> GraphCanvas::InputOffers(const QString& type, const QString& name) const
{
    QList<Offer> offers;
    if (m_view.function.isEmpty()) return offers;
    const bool inside = !m_view.steps.isEmpty(), pose = type == "pose";
    if (!pose) for (const Json& input : m_graph.ValueInputs()) offers.push_back({ Text(input, "name"), "Inputs", { { "name", input["name"] }, { "valueType", input["type"] } } });
    if (inside && (pose || type.isEmpty()))
        for (const QString& each : m_graph.InputsOf(m_view.function))
            if (std::none_of(offers.begin(), offers.end(), [&](const Offer& offer) { return offer.title == each; })) offers.push_back({ "Input: " + each, "Functions", { { "name", each.toStdString() } } });
    if (inside || m_graph.Overrides(m_view.function)) return offers;
    if (pose || type.isEmpty()) offers.push_back({ "Input", "Functions", Json::object() });
    else if (type != "mask" && type != "enum")
    {
        const QString of = type == "any" ? "float" : type;
        offers.push_back({ "New input", "Inputs", { { "valueType", of.toStdString() }, { "name", m_graph.FreshInput(m_view.function, of, name).toStdString() } } });
    }
    return offers;
}

QList<ListEntry> GraphCanvas::Offers(const QPointF& at)
{
    QList<ListEntry> entries;
    if (!m_graph.IsOpen() || m_graph.IsFixed(m_view)) return entries;
    if (m_view.IsMachine())
    {
        entries.push_back({ "State", QString(), [this, at] { m_graph.AddState(at); } });
        entries.push_back({ "Comment", "C", [this] { AddComment(); } });
        return entries;
    }
    if (m_view.IsSpace())
    {
        for (const Json& clip : m_graph.Clips()) entries.push_back({ Text(clip, "name"), GraphEdit::ClipDetail(clip), [this, at, name = Text(clip, "name")] { m_graph.AddPoint(name, OnField(at)); } });
        return entries;
    }
    for (const bool value : { false, true })
    {
        for (const Json& type : m_graph.NodeTypes())
            if (type.value("value", false) == value && Text(type, "type") != "Variable")
            {
                ListEntry entry{ Text(type, "title"), Text(type, "category"), [this, at, name = Text(type, "type")] { m_graph.AddNode(name, at); } };
                entry.words = Text(type, "doc");
                entries.push_back(entry);
            }
        if (!value)
            for (const QString& name : m_graph.NamesOf("cached pose")) entries.push_back({ "Use " + name, "Cached Poses", [this, at, name] { m_graph.AddNode("UseCachedPose", at, { { "name", name.toStdString() } }); } });
        if (!value && m_graph.Overrides(m_view.function))
            entries.push_back({ "Parent: " + m_view.function, "Functions", [this, at] { m_graph.AddNode("Parent", at); } });
        if (!value)
            for (const Offer& offer : InputOffers())
            {
                ListEntry entry{ offer.title, offer.group, [this, at, fields = offer.fields] { m_graph.AddNode("Input", at, fields); } };
                if (offer.fields.empty()) entry.words = "What goes into the function: a pose, number, bool, vector, enum, clip";
                entries.push_back(entry);
            }
        if (!value)
            for (const auto& [name, graph] : Named(m_graph.Root(), "functions").items())
                if (name != m_view.function.toStdString()) entries.push_back({ QString::fromStdString(name), "Functions", [this, at, name = name] { m_graph.AddNode("Function", at, { { "function", name } }); } });
    }
    for (const Json& variable : m_graph.Variables())
        entries.push_back({ Text(variable, "name"), "Variables", [this, at, name = variable["name"]] { m_graph.AddNode("Variable", at, { { "name", name } }); } });
    InSections(entries);
    entries.prepend({ "Comment", "C", [this] { AddComment(); } });
    for (const Json& clip : m_graph.Clips())
    {
        ListEntry entry{ Text(clip, "name"), "Clip", [this, at, name = clip["name"]] { m_graph.AddNode("PlayClip", at, { { "clip", name } }); } };
        entry.onlyFound = true;
        entries.push_back(entry);
    }
    return entries;
}

void GraphCanvas::AddMenu(const QPoint& globalPoint)
{
    if (m_graph.Refuses(m_view)) return;
    const QPointF at = ToGraph(mapFromGlobal(globalPoint));
    const QList<ListEntry> entries = Offers(at);
    if (!entries.isEmpty()) ListPopup::Open(this, entries, !m_view.IsMachine(), m_view.IsMachine() ? 180 : 320)->MoveTo(globalPoint);
}

void GraphCanvas::Menu(const QPoint& globalPoint, const QPointF& at)
{
    QMenu menu;
    const bool fixed = m_graph.IsFixed(m_view);
    if (fixed && (m_view.IsPose() ? BoxAt(at) < 0 : StateAt(at) < 0))
    {
        if (!m_view.function.isEmpty()) menu.addAction("Override " + m_view.function, this, [this] { m_graph.Override(m_view.function); });
        menu.addAction("Open " + m_graph.ParentName(), this, [this] { emit GraphAsked(m_graph.ParentPath()); });
        menu.exec(globalPoint);
        return;
    }
    const auto ofComment = [&](int comment) {
        const QString id = m_comments[comment].id;
        if (!m_graph.IsSelected({ Kind::Comment, id })) m_graph.Select({ { Kind::Comment, id } });
        menu.addAction("Rename", this, [this, id] { Write(id); });
        if (m_view.IsPose()) menu.addAction("Duplicate", QKeySequence(Qt::CTRL | Qt::Key_D), this, [this] { m_graph.Duplicate(); });
        menu.addAction("Delete", QKeySequence(Qt::Key_Delete), this, [this] { Remove(); });
    };
    if (m_view.IsPose())
    {
        const int box = BoxAt(at);
        if (box < 0 && CommentAt(at) >= 0) { ofComment(CommentAt(at)); menu.exec(globalPoint); return; }
        if (box < 0) { AddMenu(globalPoint); return; }
        if (m_boxes[box].look == Box::Look::Output) return;
        const GraphEdit::Item item{ Kind::Node, m_boxes[box].id };
        if (!m_graph.IsSelected(item)) m_graph.Select({ item });
        const Json* node = m_graph.NodeAt(m_view, item.id);
        const QString type = node ? Text(*node, "type") : QString();
        if (type == "UseCachedPose" && !m_graph.CacheOf(m_view, Text(*node, "name")).item.id.isEmpty())
        {
            menu.addAction("Go to where it is cached", this, &GraphCanvas::OpenSelected);
            menu.addSeparator();
        }
        if (type == "StateMachine" || type == "Function" || type == "Parent" || type == "BlendSpace" || type == "PlayClip")
        {
            menu.addAction(type == "Parent" ? "Open in " + m_graph.ParentName() : QString("Open"), this, &GraphCanvas::OpenSelected);
            if (const QString function = type == "Function" ? Text(*node, "function") : QString(); m_graph.IsChild() && !function.isEmpty() && !m_graph.Overrides(function))
                menu.addAction("Override", this, [this, function] { m_graph.Override(function); m_graph.Show({ function, {}, {} }); });
            menu.addSeparator();
        }
        menu.addAction("Copy", QKeySequence::Copy, this, [this] { m_graph.Copy(); });
        if (!fixed) menu.addAction("Duplicate", QKeySequence(Qt::CTRL | Qt::Key_D), this, [this] { m_graph.Duplicate(); });
        if (!fixed) menu.addAction("Delete", QKeySequence(Qt::Key_Delete), this, [this] { Remove(); });
        menu.addSeparator();
        menu.addAction(m_graph.IsMuted(m_view, item.id) ? "Use it again" : "Try without it", QKeySequence(Qt::Key_M), this, [this] { Mute(); });
    }
    else if (m_view.IsMachine())
    {
        const int state = StateAt(at), arrow = state < 0 ? ArrowAt(at) : -1;
        if (state < 0 && arrow < 0 && CommentAt(at) >= 0) ofComment(CommentAt(at));
        else if (state < 0 && arrow < 0) { AddMenu(globalPoint); return; }
        else if (state >= 0)
        {
            const QString name = m_states[state].name;
            if (!m_graph.IsSelected({ Kind::State, name })) m_graph.Select({ { Kind::State, name } });
            menu.addAction("Open", this, &GraphCanvas::OpenSelected);
            menu.addAction("Start here", this, [this, name] {
                GraphEdit::View around = m_view;
                const QString id = around.steps.takeLast();
                m_graph.Set(around, { { Kind::Node, id } }, "start", name.toStdString());
            });
            if (!fixed) menu.addAction("Delete", QKeySequence(Qt::Key_Delete), this, [this] { Remove(); });
        }
        else
        {
            m_graph.Select({ { Kind::Arrow, QString(), m_arrows[arrow].index } });
            menu.addAction("Delete", QKeySequence(Qt::Key_Delete), this, [this] { Remove(); });
        }
    }
    else
    {
        const int point = PointAt(at);
        if (point < 0) { AddMenu(globalPoint); return; }
        m_graph.Select({ { Kind::Point, QString(), point } });
        menu.addAction("Open in Clips", this, &GraphCanvas::OpenSelected);
        const Json* known = m_graph.SpaceNow(m_view.space);
        QList<int> all;
        for (int i = 0; known && i < int((*known)["points"].size()); ++i) all.push_back(i);
        const auto walks = [&](int i) { const QPointF by = AtOf((*known)["points"][size_t(i)], "walks"); return std::hypot(by.x(), by.y()) >= 0.15; };
        if (std::any_of(all.begin(), all.end(), walks))
        {
            menu.addSeparator();
            if (point < all.size() && walks(point)) menu.addAction("Place at its walking speed", this, [this, point] { PlaceBySteps({ point }); });
            menu.addAction("Place all by walking speed", this, [this, all] { PlaceBySteps(all); });
            menu.addSeparator();
        }
        menu.addAction("Delete", QKeySequence(Qt::Key_Delete), this, [this] { Remove(); });
    }
    menu.exec(globalPoint);
}

void GraphCanvas::OpenSelected()
{
    if (m_graph.Selected().size() != 1) return;
    const GraphEdit::Item item = m_graph.Selected().first();
    GraphEdit::View inside = m_view;
    if (item.kind == Kind::State) { inside.steps.push_back(item.id); m_graph.Show(inside); return; }
    if (item.kind == Kind::Point)
    {
        const Json* point = m_graph.ObjectOf(m_view, item);
        if (point && !Text(*point, "clip").isEmpty()) emit ClipAsked(Text(*point, "clip"));
        return;
    }
    const Json* node = item.kind == Kind::Node ? m_graph.NodeAt(m_view, item.id) : nullptr;
    if (!node) return;
    const QString type = Text(*node, "type");
    if (type == "PlayClip")
    {
        // The one that is written there, or the one an expression chooses now.
        const Json* now = m_graph.Now(m_graph.EngineId(m_view, item.id));
        QString clip = node->contains("clip") ? GraphPaint::Written((*node)["clip"]) : QString();
        if (!m_graph.NamesOf("clip").contains(clip)) clip = now && now->contains("now") ? Text((*now)["now"], "Clip") : QString();
        if (!clip.isEmpty()) emit ClipAsked(clip);
    }
    else if (type == "StateMachine") { inside.steps.push_back(item.id); m_graph.Show(inside); }
    else if (type == "Function") m_graph.Show({ Text(*node, "function"), {}, {} });
    else if (type == "UseCachedPose")
    {
        if (const GraphEdit::Place cache = m_graph.CacheOf(m_view, Text(*node, "name")); !cache.item.id.isEmpty()) m_graph.Go(cache);
    }
    else if (type == "Parent") emit GraphAsked(m_graph.ParentPath(), QString(m_view.function));      // a copy: the view changes on the way
    else if (type == "BlendSpace")
    {
        // The one that plays, or the first that is named.
        const Json* now = m_graph.Now(m_graph.EngineId(m_view, item.id));
        QString space = now && now->contains("now") ? Text((*now)["now"], "File") : QString();
        const QString written = node->contains("space") ? GraphPaint::Written((*node)["space"]) : QString();
        for (const QString& name : m_graph.NamesOf("blend space")) if (space.isEmpty() && written.contains(QRegularExpression("\\b" + QRegularExpression::escape(name) + "\\b"))) space = name;
        if (space.isEmpty()) return;
        inside.space = space;
        m_graph.Show(inside);
    }
}

void GraphCanvas::GoUp()
{
    const auto trail = m_graph.Trail();
    if (trail.size() > 1) m_graph.Show(trail[trail.size() - 2].second);
    else if (!m_view.function.isEmpty()) m_graph.Show({});
}

void GraphCanvas::Reveal()
{
    if (!m_placed) return;
    QRectF chosen;
    for (const Box& box : m_boxes) if (m_graph.IsSelected({ box.look == Box::Look::Output ? Kind::Output : Kind::Node, box.id })) chosen |= box.rect;
    for (const StateBox& state : m_states) if (m_graph.IsSelected({ Kind::State, state.name })) chosen |= state.rect;
    for (const Comment& comment : m_comments) if (m_graph.IsSelected({ Kind::Comment, comment.id })) chosen |= comment.rect;
    for (int i = 0; i < m_arrows.size(); ++i) if (m_graph.IsSelected({ Kind::Arrow, QString(), i })) chosen |= m_arrows[i].labelRect;
    if (!chosen.isValid() || QRectF(ToGraph(QPointF(20, 60)), ToGraph(QPointF(width() - 20, height() - 20))).contains(chosen)) return;
    m_origin = QPointF(width() / 2.0, height() / 2.0 + 20) - chosen.center() * m_zoom;
    m_origin = QPointF(std::round(m_origin.x()), std::round(m_origin.y()));
    update();
}

void GraphCanvas::SelectAll()
{
    QList<GraphEdit::Item> all;
    for (const Box& box : m_boxes) if (box.look != Box::Look::Output) all.push_back({ Kind::Node, box.id });
    for (const StateBox& state : m_states) all.push_back({ Kind::State, state.name });
    for (const Comment& comment : m_comments) all.push_back({ Kind::Comment, comment.id });
    m_graph.Select(all);
}

void GraphCanvas::Remove() { m_graph.Remove(m_graph.Selected()); }

void GraphCanvas::Mute()
{
    if (!m_view.IsPose()) return;
    for (const GraphEdit::Item& item : QList<GraphEdit::Item>(m_graph.Selected())) if (item.kind == Kind::Node) m_graph.SetMuted(m_view, item.id, !m_graph.IsMuted(m_view, item.id));
}

// Round everything that is selected, with its heading ready to be typed.
void GraphCanvas::AddComment()
{
    if (!m_graph.IsOpen() || m_view.IsFile() || m_graph.Refuses(m_view)) return;
    QRectF around;
    for (const Box& box : m_boxes) if (m_graph.IsSelected({ box.look == Box::Look::Output ? Kind::Output : Kind::Node, box.id })) around |= box.rect;
    for (const StateBox& state : m_states) if (m_graph.IsSelected({ Kind::State, state.name })) around |= state.rect;
    for (const Comment& comment : m_comments) if (m_graph.IsSelected({ Kind::Comment, comment.id })) around |= comment.rect;
    if (around.isValid()) around.adjust(-Grid * 2, -Grid * 2 - CommentHead(), Grid * 2, Grid * 2);
    else around = QRectF(UnderMouse(), QSizeF(390, 208));
    Write(m_graph.AddComment(around));
}

void GraphCanvas::Write(const QString& id)
{
    if (m_graph.Refuses(m_view)) return;
    const QRect rect = CommentRect(id);
    if (rect.isNull()) return;
    if (m_heading) m_heading->deleteLater();
    TextField* line = m_heading = new TextField(this);
    for (const Comment& comment : m_comments) if (comment.id == id) line->SetValue(comment.text);
    line->setGeometry(rect.left() + 2, rect.top(), qBound(160, rect.width() - 4, 420), qMax(28, int(CommentHead() * m_zoom)));
    line->show();
    line->raise();
    line->setFocus();
    line->selectAll();
    connect(line, &TextField::Edited, this, [this, id](const QString& text) { m_graph.Set(m_view, { { Kind::Comment, id } }, "text", text.toStdString()); });
    connect(line, &TextField::Left, this, [this, line] { line->hide(); line->deleteLater(); if (m_heading == line) m_heading = nullptr; });
}

// A click into the box behind a pin: a choice from a list, a tick, or a line to type in.
void GraphCanvas::EditValue(int index, int number)
{
    const Box box = m_boxes[index];
    const Pin pin = box.pins[number];
    const QList<GraphEdit::Item> item = { { Kind::Node, box.id } };
    const auto put = [this, item, pin](const Json& value) { m_graph.Set(m_view, item, pin.path, value); };
    if (pin.value.is_boolean()) { put(!pin.value.get<bool>()); return; }

    if (!pin.entries.isEmpty() && (pin.value.is_null() || pin.entries.contains(pin.written)))
    {
        auto* anchor = new QWidget(this);
        anchor->setGeometry(QRectF(ToWidget(pin.box.topLeft()), pin.box.size() * m_zoom).toRect());
        GraphFields::PickName(anchor, pin.entries, pin.written, [put](const QString& name) { put(name.toStdString()); }, [this, index, number] { Write(index, number); });
        anchor->deleteLater();
        return;
    }

    const bool named = pin.type == "clip" || pin.type == "mask" || pin.type == "blend space";
    if (named && (pin.value.is_null() || m_graph.NamesOf(pin.type).contains(pin.written)))
    {
        auto* anchor = new QWidget(this);
        anchor->setGeometry(QRectF(ToWidget(pin.box.topLeft()), pin.box.size() * m_zoom).toRect());
        const auto take = [put](const QString& name) { put(name.isEmpty() ? Json() : Json(name.toStdString())); };
        const auto other = [this, index, number] { Write(index, number); };
        if (pin.type == "clip") GraphFields::PickClip(anchor, m_graph, pin.written, take, other);
        else GraphFields::PickName(anchor, (pin.type == "mask" ? QStringList{ QString() } : QStringList()) + m_graph.NamesOf(pin.type), pin.written, take, other);
        anchor->deleteLater();
        return;
    }
    Write(index, number);
}

void GraphCanvas::Write(int index, int number)
{
    if (index >= m_boxes.size() || number >= m_boxes[index].pins.size()) return;
    const Box box = m_boxes[index];
    const Pin pin = box.pins[number];
    if (m_line) m_line->deleteLater();
    m_line = new ExpressionLine(m_graph, pin.type, this);
    const QRectF at(ToWidget(pin.box.topLeft()), pin.box.size() * m_zoom);
    m_line->SetValue(pin.value.is_null() ? QString() : pin.written);
    m_line->setGeometry(int(at.left()) - 6, int(at.center().y()) - 14, qMax(200, int(at.width()) + 40), 28);
    m_line->show();
    m_line->raise();
    m_line->setFocus();
    m_line->selectAll();
    ExpressionLine* line = m_line;
    connect(line, &ExpressionLine::Edited, this, [this, id = box.id, path = pin.path](const QString& text) { m_graph.Set(m_view, { { Kind::Node, id } }, path, GraphFields::ReadTyped(text)); });
    connect(line, &ExpressionLine::Left, this, [this, line] { line->hide(); line->deleteLater(); if (m_line == line) m_line = nullptr; });
}

// ---------------------------------------------------------------------------------------------------------------------
// Clips from the list

QPointF GraphCanvas::UnderMouse() const
{
    const QPoint at = mapFromGlobal(QCursor::pos());
    return rect().contains(at) ? ToGraph(at) : Middle();
}

void GraphCanvas::AddClip(const QString& clip, const QPointF& at)
{
    if (m_view.IsSpace()) m_graph.AddPoint(clip, OnField(at));
    else if (m_view.IsPose()) m_graph.AddNode("PlayClip", at, { { "clip", clip.toStdString() } });
}

void GraphCanvas::dragEnterEvent(QDragEnterEvent* e)
{
    const bool clip = e->mimeData()->hasFormat("application/x-animstudio-clip") && !m_view.IsMachine(), variable = e->mimeData()->hasFormat("application/x-animstudio-variable") && m_view.IsPose();
    if (m_graph.IsOpen() && (clip || variable)) e->acceptProposedAction();
}
void GraphCanvas::dragMoveEvent(QDragMoveEvent* e) { e->acceptProposedAction(); }

void GraphCanvas::dropEvent(QDropEvent* e)
{
    const QPointF at = ToGraph(e->position());
    e->acceptProposedAction();
    if (e->mimeData()->hasFormat("application/x-animstudio-clip"))
    {
        // On a node that plays a clip it goes in there.
        const Json* node = m_view.IsPose() && BoxAt(at) >= 0 ? m_graph.NodeAt(m_view, m_boxes[BoxAt(at)].id) : nullptr;
        const Json* type = node ? m_graph.TypeOf(Text(*node, "type")) : nullptr;
        if (type && std::any_of((*type)["fields"].begin(), (*type)["fields"].end(), [](const Json& field) { return Text(field, "name") == "clip" && Text(field, "type") == "clip"; }))
        {
            const GraphEdit::Item item{ Kind::Node, Text(*node, "id") };
            m_graph.Select({ item });
            m_graph.Set(m_view, { item }, "clip", e->mimeData()->data("application/x-animstudio-clip").toStdString());
            return;
        }
        AddClip(QString::fromUtf8(e->mimeData()->data("application/x-animstudio-clip")), at);
        return;
    }

    // A variable on an input goes in there, elsewhere it is a node.
    const std::string name = e->mimeData()->data("application/x-animstudio-variable").toStdString();
    int box = -1, pin = -1;
    if (!PinAt(at, &box, &pin))
    {
        box = BoxAt(at);
        for (int k = 0; box >= 0 && k < m_boxes[box].pins.size(); ++k) if (!m_boxes[box].pins[k].box.isNull() && std::abs(m_boxes[box].pins[k].at.y() - at.y()) < RowHeight / 2) pin = k;
    }
    if (box >= 0 && pin >= 0 && !m_boxes[box].pins[pin].out && !m_boxes[box].pins[pin].pose) m_graph.Set(m_view, { { Kind::Node, m_boxes[box].id } }, m_boxes[box].pins[pin].path, name);
    else m_graph.AddNode("Variable", at, { { "name", name } });
}
