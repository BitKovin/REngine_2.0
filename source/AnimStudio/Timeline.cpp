#include "Timeline.h"

#include "ListPopup.h"
#include "Theme.h"
#include "TimelineLook.h"
#include "Widgets.h"
#include "Workspace.h"

#include <QHelpEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QScrollBar>
#include <QToolTip>

#include <algorithm>
#include <cmath>

using namespace TimelineLook;

namespace
{
    constexpr int Lead = 24;                // from the left edge to the start of the clip
    constexpr double DragStart = 3.0, SnapPixels = 6.0, EdgePixels = 6.0;
    constexpr int EventLane = 26, RangeLane = 28;

    const QColor FootInk(0x4f, 0x9c, 0x86), CurveInk(0x6f, 0xb6, 0xc9);

    // The top of a scale that holds `value`: 1 for a weight, less for a curve that stays small.
    double Nice(double value)
    {
        if (value <= 0.0) return 0.0;
        double top = 1.0;
        for (const double next : { 0.5, 0.2, 0.1, 0.05, 0.02, 0.01 })
            if (value <= next) top = next;
        return qMax(top, value);
    }

    QString Written(double value)
    {
        return QString::number(value, 'f', qAbs(value) >= 100.0 ? 0 : qAbs(value) >= 10.0 ? 1 : 2);
    }
}

Timeline::Timeline(Workspace& workspace, ClipEdit& clip, QWidget* parent) : QWidget(parent), m_workspace(workspace), m_clip(clip)
{
    setMinimumHeight(RulerHeight + 60);
    setMouseTracking(true);
    setFocusPolicy(Qt::ClickFocus);
    setAttribute(Qt::WA_OpaquePaintEvent);

    m_play = new IconButton("play", "Play (Space)", 32, 20, this);
    m_play->SetInk(Qt::white);
    m_play->move(10, 6);
    m_loop = new IconButton("loop", "Loop (L)", 32, 20, this);
    m_loop->SetInk(QColor(0x77, 0x77, 0x7c));
    m_loop->SetCheckedInk(Theme::Accent);
    m_loop->setCheckable(true);
    m_loop->move(46, 6);
    m_speed = new PickButton(false, this);
    m_speed->SetPlain(true);
    m_speed->SetInk(Theme::Muted);
    m_speed->setToolTip("Speed");

    m_across = new QScrollBar(Qt::Horizontal, this);
    m_down = new QScrollBar(Qt::Vertical, this);
    m_across->hide();
    m_down->hide();

    connect(m_play, &QAbstractButton::clicked, this, [this] { m_workspace.SetPlaying(!m_workspace.IsPlaying()); });
    connect(m_loop, &QAbstractButton::clicked, this, [this](bool on) { m_workspace.SetLoops(on); });
    connect(m_speed, &QAbstractButton::clicked, this, [this] {
        QList<ListEntry> speeds;
        for (const double speed : { 0.1, 0.25, 0.5, 1.0, 2.0 })
            speeds.push_back({ QString("%1x").arg(speed), QString(), [this, speed] { m_workspace.SetSpeed(speed); } });
        ListPopup::Open(m_speed, speeds, false, 110, ListPopup::Side::Above, true, QString("%1x").arg(m_workspace.Speed()));
    });
    connect(m_across, &QScrollBar::valueChanged, this, [this](int value) { m_from = value / 1000.0; Place(); });
    connect(m_down, &QScrollBar::valueChanged, this, [this] { Place(); });
    connect(&m_clip, &ClipEdit::Changed, this, &Timeline::Take);
    connect(&m_workspace, &Workspace::Ticked, this, &Timeline::Tick);
    Take();
}

// ---------------------------------------------------------------------------------------------------------------------
// Where everything is

double Timeline::XOf(double time) const { return HeadWidth + Lead + (time - m_from) * m_scale; }
double Timeline::TimeAt(double x) const { return m_from + (x - HeadWidth - Lead) / m_scale; }

void Timeline::Take()
{
    m_data = m_clip.Data();
    m_length = m_extent = m_clip.Length();
    for (const Json& event : ClipEdit::List(m_data, Kind::Event)) m_extent = qMax(m_extent, Number(event, "time"));
    for (const Json& range : ClipEdit::List(m_data, Kind::Range)) m_extent = qMax(m_extent, Number(range, "end"));
    m_feet = m_clip.Feet();
    if (m_clip.Name() != m_name)
    {
        m_name = m_clip.Name();
        m_all = true;
        m_hovered = {};
    }

    const bool shown = m_workspace.IsShown();
    m_play->SetIcon(m_workspace.IsPlaying() ? "pause" : "play");
    m_play->setToolTip(m_workspace.IsPlaying() ? "Pause (Space)" : "Play (Space)");
    m_play->setEnabled(shown);
    m_loop->setChecked(m_workspace.Loops());
    const double speed = m_workspace.Speed();
    m_speed->SetText(QString::number(speed, 'f', speed == 0.25 ? 2 : 1) + 'x');
    m_speed->resize(m_speed->sizeHint());
    m_speed->move(222 - m_speed->width(), 7);

    if (m_all) ShowAll();
    else Place();
}

void Timeline::ShowAll()
{
    m_all = true;
    m_from = 0.0;
    m_scale = m_extent > 0.0 ? qMax(1.0, Room() / m_extent) : 100.0;
    Place();
}

// Rows of things that would cover each other. Not while something is dragged: the rows would jump about.
void Timeline::PlaceLanes()
{
    if (m_doing == Doing::Items && m_button != Qt::NoButton) return;

    const double mark = 15.0 / m_scale;
    m_eventLanes = Lanes(ClipEdit::List(m_data, Kind::Event), [](const Json& e) { return Number(e, "time"); }, [mark](const Json& e) { return Number(e, "time") + mark; });
    m_rangeLanes = Lanes(ClipEdit::List(m_data, Kind::Range), [](const Json& r) { return Number(r, "start"); }, [](const Json& r) { return Number(r, "end"); });
}

void Timeline::Place()
{
    PlaceLanes();
    ShowBars();

    const auto lanesOf = [](const QHash<int, int>& lanes) {
        int most = 0;
        for (const int lane : lanes) most = qMax(most, lane);
        return most;
    };

    m_rows.clear();
    m_shapes.clear();
    int y = RulerHeight - (m_down->isVisible() ? m_down->value() : 0);
    const int begin = y;
    const auto row = [&](RowKind kind, int height, int index, const QString& name) {
        m_rows.push_back({ kind, y, height, index, name });
        y += height;
        return y - height;
    };

    if (!m_name.isEmpty())
    {
        // --- events
        int top = row(RowKind::Events, 40 + lanesOf(m_eventLanes) * EventLane, 0, "Events");
        const Json events = ClipEdit::List(m_data, Kind::Event);
        for (int i = 0; i < int(events.size()); ++i)
        {
            const Json& event = events[size_t(i)];
            const double time = Number(event, "time");
            m_shapes.push_back({ { Kind::Event, i }, QRectF(XOf(time) - 9, top + 11 + m_eventLanes.value(i) * EventLane, 18, 18), Text(event, "eventName"), time > m_length + 0.001 });
        }

        // --- ranges
        top = row(RowKind::Ranges, 36 + lanesOf(m_rangeLanes) * RangeLane, 0, "Ranges");
        const Json ranges = ClipEdit::List(m_data, Kind::Range);
        for (int i = 0; i < int(ranges.size()); ++i)
        {
            const Json& range = ranges[size_t(i)];
            const double start = XOf(Number(range, "start")), end = XOf(Number(range, "end"));
            m_shapes.push_back({ { Kind::Range, i }, QRectF(start, top + 6 + m_rangeLanes.value(i) * RangeLane, qMax(3.0, end - start), 24), Text(range, "name"), Number(range, "end") > m_length + 0.001 });
        }

        // --- feet
        const Json contacts = ClipEdit::List(m_data, Kind::Contact);
        for (int f = 0; f < m_feet.size(); ++f)
        {
            top = row(RowKind::Foot, f + 1 == m_feet.size() ? 30 : 26, f, ClipEdit::FootName(m_feet[f], m_feet));
            for (int i = 0; i < int(contacts.size()); ++i)
            {
                const Json& contact = contacts[size_t(i)];
                if (Text(contact, "foot") != m_feet[f]) continue;
                const double start = Number(contact, "start"), end = Number(contact, "end");
                const auto bar = [&](double from, double to) {
                    m_shapes.push_back({ { Kind::Contact, i }, QRectF(XOf(from) + 1, top + 7, qMax(3.0, (to - from) * m_scale - 2), 16), QString() });
                };
                if (end < start) { bar(start, m_length); bar(0.0, end); }
                else bar(start, end);
            }
        }

        // --- curves
        const Json curves = ClipEdit::Curves(m_data);
        for (int c = 0; c < int(curves.size()); ++c)
        {
            const QString name = Text(curves[size_t(c)], "name");
            const bool folded = m_folded.contains(name);
            row(RowKind::Curve, folded ? 36 : 90, c, name);
            if (folded) continue;
            const Json keys = curves[size_t(c)].value("keys", Json::array());
            for (int i = 0; i < int(keys.size()); ++i)
            {
                const QPointF at = CurvePoint(c, Number(keys[size_t(i)], "time"), Number(keys[size_t(i)], "value"));
                m_shapes.push_back({ { Kind::Key, i, c }, QRectF(at - QPointF(7, 7), QSizeF(14, 14)), QString() });
            }
        }
        row(RowKind::Add, 38, 0, QString());
    }

    if (y - begin != m_below)
    {
        m_below = y - begin;
        ShowBars();
    }
    update();
}

void Timeline::ShowBars()
{
    const int room = height() - RulerHeight;
    const bool down = m_below > room;
    m_down->setGeometry(width() - 10, RulerHeight, 10, room);
    m_down->setPageStep(room);
    m_down->setSingleStep(20);
    { const QSignalBlocker block(m_down); m_down->setRange(0, qMax(0, m_below - room)); }
    m_down->setVisible(down);

    const double seen = Room() / m_scale;
    const bool across = m_length > 0.0 && seen < m_extent - 0.0005;
    m_across->setGeometry(HeadWidth, height() - 10, width() - HeadWidth - (down ? 10 : 0), 10);
    {
        const QSignalBlocker block(m_across);
        m_across->setPageStep(int(seen * 1000));
        m_across->setSingleStep(int(seen * 50));
        m_across->setRange(0, across ? int((m_extent - seen) * 1000) : 0);
        if (across) m_from = qBound(0.0, m_from, m_extent - seen);
        else m_from = 0.0;
        m_across->setValue(int(m_from * 1000));
    }
    m_across->setVisible(across);
}

void Timeline::Zoom(double by, double x)
{
    if (m_length <= 0.0) return;
    const double held = TimeAt(x), least = Room() / m_extent;
    m_scale = qBound(least, m_scale * by, qMax(least, 20000.0));
    m_all = m_scale <= least * 1.0001;
    Scroll(held - (x - HeadWidth - Lead) / m_scale);
}

void Timeline::Scroll(double from)
{
    m_from = qBound(0.0, from, qMax(0.0, m_extent - Room() / m_scale));
    Place();
}

// The clip goes on: the playhead moves, and what is seen with it.
void Timeline::Tick()
{
    if (!isVisible()) return;
    if (m_length != m_clip.Length()) { Take(); return; }
    if (m_workspace.IsPlaying() && !m_all && m_button == Qt::NoButton)
    {
        const double time = m_workspace.Time(), seen = Room() / m_scale;
        if (time < m_from || time > m_from + seen) Scroll(time);
    }
    update();
}

const Timeline::Row* Timeline::RowAt(double y) const
{
    if (y < RulerHeight) return nullptr;
    for (const Row& row : m_rows)
        if (y >= row.top && y < row.top + row.height) return &row;
    return nullptr;
}

QRectF Timeline::RectOf(const Item& item) const
{
    for (const Shape& shape : m_shapes)
        if (shape.item == item) return shape.rect;
    return QRectF();
}

Timeline::Under Timeline::At(const QPointF& point) const
{
    if (point.y() < RulerHeight || point.x() < HeadWidth) return {};

    const auto edgeOf = [&](const Shape& shape) {
        if (shape.item.kind != Kind::Range && shape.item.kind != Kind::Contact) return Edge::None;
        // The two pieces of a contact that goes round have one end each, at the ends of the clip there is none.
        const Json* item = ClipEdit::Find(m_data, shape.item);
        const bool over = item && Number(*item, "end") < Number(*item, "start");
        const bool first = over && shape.rect.left() < XOf(0.0) + 2;
        const double reach = qMin(EdgePixels, shape.rect.width() / 3.0);
        if (!first && point.x() - shape.rect.left() < reach) return Edge::Start;
        if ((!over || first) && shape.rect.right() - point.x() < reach) return Edge::End;
        return Edge::None;
    };

    Under found;
    for (const Shape& shape : m_shapes)
    {
        const bool bar = shape.item.kind == Kind::Range || shape.item.kind == Kind::Contact;
        QRectF rect = bar ? shape.rect.adjusted(-2, -2, 2, 2) : shape.rect;
        // The name of an event can be taken as well.
        if (shape.item.kind == Kind::Event) rect.setRight(rect.right() + 4 + QFontMetrics(Sized(font(), 13)).horizontalAdvance(shape.name));
        if (!rect.contains(point)) continue;
        const bool exact = shape.rect.adjusted(-2, -2, 2, 2).contains(point);
        if (found.item && !exact && !m_clip.IsSelected(shape.item)) continue;
        found = { shape.item, edgeOf(shape) };
        if (exact && m_clip.IsSelected(shape.item)) break;
    }
    return found;
}

Timeline::Scale Timeline::ScaleOf(int curve) const
{
    if (m_doing == Doing::Items && m_held.item && m_held.item->kind == Kind::Key && m_held.item->curve == curve) return m_heldScale;

    double low = 0.0, high = 0.0;
    const Json curves = ClipEdit::Curves(m_data);
    if (curve < int(curves.size()))
        for (const Json& key : curves[size_t(curve)].value("keys", Json::array()))
        {
            low = qMin(low, Number(key, "value"));
            high = qMax(high, Number(key, "value"));
        }
    low = -Nice(-low);
    high = Nice(high);
    if (high - low < 1.0e-6) high = 1.0;
    return { low, high };
}

QPointF Timeline::CurvePoint(int curve, double time, double value) const
{
    for (const Row& row : m_rows)
    {
        if (row.kind != RowKind::Curve || row.index != curve) continue;
        const Scale scale = ScaleOf(curve);
        const double top = row.top + (row.height > 40 ? 14 : 10), bottom = row.top + row.height - (row.height > 40 ? 12 : 10);
        return QPointF(XOf(time), bottom - (bottom - top) * (value - scale.low) / (scale.high - scale.low));
    }
    return QPointF();
}

double Timeline::ValueAt(const Row& row, double y) const
{
    const Scale scale = ScaleOf(row.index);
    return scale.low + (row.top + row.height - 12 - y) / (row.height - 26.0) * (scale.high - scale.low);
}

// ---------------------------------------------------------------------------------------------------------------------
// Snapping

double Timeline::RoundTime(double time) const
{
    return RoundTo(time, m_scale > 2500.0 ? 0.001 : 0.01);
}

// The playhead, the ends of the clip, and (`items`) everything that is not being moved hold what comes near.
double Timeline::Snap(double time, bool items, double* distance) const
{
    double best = SnapPixels / m_scale, snapped = time;
    const auto look = [&](double at) {
        if (qAbs(at - time) < best) { best = qAbs(at - time); snapped = at; }
    };
    look(0.0);
    look(m_length);
    if (items)
    {
        look(m_workspace.Time());
        for (const Shape& shape : m_shapes)
        {
            if (m_clip.IsSelected(shape.item)) continue;
            const Json* item = ClipEdit::Find(m_data, shape.item);
            if (!item) continue;
            for (const char* key : { "time", "start", "end" })
                if (item->contains(key)) look(Number(*item, key));
        }
    }
    if (distance) *distance = snapped == time ? 1.0e9 : best;
    return snapped;
}

double Timeline::SnapValue(const Row& row, double value) const
{
    const Scale scale = ScaleOf(row.index);
    const double range = scale.high - scale.low;
    double best = 5.0 / (row.height - 26.0) * range, snapped = RoundTo(value, std::pow(10.0, std::floor(std::log10(range) + 0.0001) - 2.0));
    const auto look = [&](double at) {
        if (qAbs(at - value) < best) { best = qAbs(at - value); snapped = at; }
    };
    look(0.0);
    look(1.0);
    const Json curves = ClipEdit::Curves(m_data);
    const Json keys = curves[size_t(row.index)].value("keys", Json::array());
    for (int i = 0; i < int(keys.size()); ++i)
        if (!m_clip.IsSelected({ Kind::Key, i, row.index })) look(Number(keys[size_t(i)], "value"));
    return snapped;
}

// ---------------------------------------------------------------------------------------------------------------------
// The mouse

void Timeline::mousePressEvent(QMouseEvent* e)
{
    if (m_button != Qt::NoButton || m_name.isEmpty()) return;
    const QPointF at = e->position();
    m_button = e->button();
    m_press = m_last = at;
    m_doing = Doing::Nothing;
    m_held = {};
    m_guide = -1.0;

    if (e->button() == Qt::MiddleButton) { m_doing = Doing::Pan; m_panFrom = m_from; return; }
    if (e->button() == Qt::RightButton)
    {
        m_held = At(at);
        if (m_held.item && !m_clip.IsSelected(*m_held.item)) m_clip.Select({ *m_held.item });
        m_panFrom = m_from;
        m_doing = Doing::Pressed;
        return;
    }
    if (e->button() != Qt::LeftButton) return;

    const Row* row = RowAt(at.y());
    if (at.x() < HeadWidth)
    {
        if (row && row->kind == RowKind::Curve && at.x() < 36)
        {
            if (!m_folded.remove(row->name)) m_folded.insert(row->name);
            Place();
        }
        else if (row && row->kind == RowKind::Add) OpenAdd(mapToGlobal(QPoint(18, row->top + 4)));
        return;
    }
    if (at.y() < RulerHeight)
    {
        m_doing = Doing::Scrub;
        m_playedBefore = m_workspace.IsPlaying();
        if (m_playedBefore) m_workspace.SetPlaying(false);
        mouseMoveEvent(e);
        return;
    }

    const bool more = e->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier);
    m_held = At(at);
    if (!m_held.item)
    {
        m_doing = Doing::Marquee;
        m_before = more ? m_clip.Selected() : QList<Item>();
        if (!more) m_clip.Select({});
        return;
    }

    if (more && m_clip.IsSelected(*m_held.item) && e->modifiers() & Qt::ControlModifier)
    {
        QList<Item> left = m_clip.Selected();
        left.removeAll(*m_held.item);
        m_clip.Select(left);
        return;
    }
    if (more && !m_clip.IsSelected(*m_held.item)) m_clip.Select(m_clip.Selected() + QList<Item>{ *m_held.item });
    else if (!m_clip.IsSelected(*m_held.item) || m_held.edge != Edge::None) m_clip.Select({ *m_held.item });

    const Json* item = ClipEdit::Find(m_data, *m_held.item);
    if (!item) return;
    const bool point = m_held.item->kind == Kind::Event || m_held.item->kind == Kind::Key;
    m_heldTime = Number(*item, point ? "time" : "start");
    m_heldEnd = point ? m_heldTime : Number(*item, "end");
    m_heldValue = Number(*item, "value");
    if (m_held.item->kind == Kind::Key) m_heldScale = ScaleOf(m_held.item->curve);
    m_doing = Doing::Pressed;
}

void Timeline::mouseMoveEvent(QMouseEvent* e)
{
    const QPointF at = e->position();
    if (m_button == Qt::NoButton)
    {
        const Under under = At(at);
        setCursor(under.edge != Edge::None ? Qt::SizeHorCursor : Qt::ArrowCursor);
        if (under.item != m_hovered.item) { m_hovered = under; update(); }
        return;
    }

    const bool far = (at - m_press).manhattanLength() >= DragStart;
    switch (m_doing)
    {
    case Doing::Pressed:
        if (!far) break;
        if (m_button == Qt::RightButton) m_doing = Doing::Pan;
        else
        {
            m_doing = Doing::Items;
            ++m_gesture;
            m_clip.BeginMove();
        }
        mouseMoveEvent(e);
        break;
    case Doing::Items: DragItems(at, e->modifiers()); break;
    case Doing::Pan: Scroll(m_panFrom - (at.x() - m_press.x()) / m_scale); break;
    case Doing::Scrub:
    {
        const double time = qBound(0.0, TimeAt(at.x()), m_length);
        const double snapped = e->modifiers() & Qt::AltModifier ? time : Snap(time, false, nullptr);
        m_workspace.SetTime(snapped == time ? qBound(0.0, RoundTime(time), m_length) : snapped);
        update();
        break;
    }
    case Doing::Marquee:
    {
        m_last = at;
        if (!far) break;
        const QRectF frame = QRectF(m_press, m_last).normalized();
        QList<Item> items = m_before;
        for (const Shape& shape : m_shapes)
            if (shape.rect.intersects(frame) && !items.contains(shape.item)) items.push_back(shape.item);
        m_clip.Select(items);
        update();
        break;
    }
    default: break;
    }
}

void Timeline::DragItems(const QPointF& to, Qt::KeyboardModifiers keys)
{
    QPointF by = to - m_press;
    const bool key = m_held.item->kind == Kind::Key, free = keys & Qt::AltModifier;
    if (key && keys & Qt::ShiftModifier) (qAbs(by.x()) > qAbs(by.y()) ? by.ry() : by.rx()) = 0.0;

    // The end that is held snaps; of a whole range the end that is nearer to something.
    double byTime = by.x() / m_scale;
    m_guide = -1.0;
    if (byTime != 0.0)
    {
        const double held = m_held.edge == Edge::End ? m_heldEnd : m_heldTime;
        double wanted = RoundTime(held + byTime) - held;
        if (!free)
        {
            double near = 1.0e9, nearEnd = 1.0e9;
            const double start = Snap(held + byTime, true, &near), end = Snap(m_heldEnd + byTime, true, &nearEnd);
            if (m_held.edge == Edge::None && nearEnd < near) { wanted = end - m_heldEnd; m_guide = end; }
            else if (near < 1.0e8) { wanted = start - held; m_guide = start; }
        }
        byTime = wanted;
    }

    double byValue = 0.0;
    if (key && by.y() != 0.0)
        for (const Row& row : m_rows)
            if (row.kind == RowKind::Curve && row.index == m_held.item->curve)
            {
                const double value = m_heldValue - by.y() / (row.height - 26.0) * (m_heldScale.high - m_heldScale.low);
                byValue = (free ? value : SnapValue(row, value)) - m_heldValue;
            }
    m_clip.Move(byTime, byValue, m_held.edge, QString("timeline %1").arg(m_gesture));
}

void Timeline::mouseReleaseEvent(QMouseEvent* e)
{
    if (e->button() != m_button) return;
    const Doing was = m_doing;
    m_button = Qt::NoButton;
    m_doing = Doing::Nothing;
    m_guide = -1.0;

    if (was == Doing::Scrub && m_playedBefore) m_workspace.SetPlaying(true);
    if (was == Doing::Pressed && e->button() == Qt::RightButton) OpenMenu(e->position());
    if (was == Doing::Pressed && e->button() == Qt::LeftButton && !(e->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier))) m_clip.Select({ *m_held.item });
    Place();   // lanes and scales as they are now
}

void Timeline::mouseDoubleClickEvent(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton || m_name.isEmpty()) { mousePressEvent(e); return; }
    const QPointF at = e->position();
    const Row* row = RowAt(at.y());

    if (at.x() < HeadWidth)
    {
        if (row && row->kind == RowKind::Curve && at.x() >= 36)
            AskName("Name", Kind::Key, row->name, mapToGlobal(QPoint(30, row->top + 28)), [this, curve = row->index](const QString& name) { m_clip.RenameCurve(curve, name); });
        else mousePressEvent(e);
        return;
    }
    if (at.y() < RulerHeight) { ShowAll(); return; }

    // Something: the playhead goes to it. Nothing: something new.
    if (const Under under = At(at); under.item)
    {
        if (const Json* item = ClipEdit::Find(m_data, *under.item)) m_workspace.SetTime(qMin(m_length, Number(*item, item->contains("time") ? "time" : "start")));
        return;
    }
    if (!row) return;
    const double time = qBound(0.0, RoundTime(TimeAt(at.x())), m_length);
    switch (row->kind)
    {
    case RowKind::Events: AddAt(Kind::Event, time); break;
    case RowKind::Ranges: AddAt(Kind::Range, time); break;
    case RowKind::Foot: m_clip.Add(Kind::Contact, m_feet[row->index], time); break;
    case RowKind::Curve:
        if (row->height > 40) m_clip.AddKey(row->index, time, SnapValue(*row, ValueAt(*row, at.y())));
        else { m_folded.remove(row->name); Place(); }
        break;
    default: break;
    }
}

void Timeline::wheelEvent(QWheelEvent* e)
{
    e->accept();
    if (m_name.isEmpty()) return;
    const double steps = (e->angleDelta().y() + e->angleDelta().x()) / 120.0;
    if (e->modifiers() & Qt::ShiftModifier || e->angleDelta().y() == 0) Scroll(m_from - steps * 60.0 / m_scale);
    else if (m_down->isVisible() && !(e->modifiers() & Qt::ControlModifier) && e->position().y() > RulerHeight) m_down->setValue(m_down->value() - int(steps * 40));
    else Zoom(std::pow(1.2, steps), qMax(double(HeadWidth + Lead), e->position().x()));
}

void Timeline::leaveEvent(QEvent*)
{
    if (!m_hovered.item) return;
    m_hovered = {};
    update();
}

void Timeline::resizeEvent(QResizeEvent*)
{
    if (m_all) ShowAll();
    else Place();
}

bool Timeline::event(QEvent* e)
{
    if (e->type() != QEvent::ToolTip) return QWidget::event(e);

    // The names that found no room, and the texts that go with them.
    const auto* help = static_cast<QHelpEvent*>(e);
    QStringList lines;
    if (const Under under = At(help->pos()); under.item && under.item->kind != Kind::Contact && under.item->kind != Kind::Key)
        if (const Json* item = ClipEdit::Find(m_data, *under.item))
        {
            lines.push_back(Text(*item, under.item->kind == Kind::Event ? "eventName" : "name"));
            for (const char* key : { "userData1", "userData2", "userData3" })
                if (!Text(*item, key).isEmpty()) lines.push_back(Text(*item, key));
            if (Number(*item, item->contains("time") ? "time" : "end") > m_length + 0.001) lines.push_back("After the end of the clip");
        }
    if (lines.isEmpty()) QToolTip::hideText();
    else QToolTip::showText(help->globalPos(), lines.join('\n'), this);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Adding, and the menu

void Timeline::AskName(const QString& what, Kind kind, const QString& current, const QPoint& at, std::function<void(const QString&)> take)
{
    QList<ListEntry> entries;
    for (const QString& name : m_clip.Names(kind)) entries.push_back({ name, QString(), [take, name] { take(name); } });
    ListPopup* popup = ListPopup::Open(this, entries, true, 260, ListPopup::Side::Above, false, current);
    popup->OfferNew(what, take);
    popup->MoveTo(at);
}

void Timeline::AddAt(Kind kind, double time)
{
    const RowKind row = kind == Kind::Event ? RowKind::Events : RowKind::Ranges;
    int top = RulerHeight;
    for (const Row& found : m_rows)
        if (found.kind == row) top = found.top;
    const double x = qBound(double(HeadWidth), XOf(time), width() - 280.0);
    AskName(kind == Kind::Event ? "Name of the event" : "Name of the range", kind, QString(), mapToGlobal(QPoint(int(x), top + 4)),
        [this, kind, time](const QString& name) { m_clip.Add(kind, name, time); });
}

void Timeline::AddCurve()
{
    const int top = m_rows.isEmpty() ? RulerHeight : m_rows.last().top;
    AskName("Name of the curve", Kind::Key, QString(), mapToGlobal(QPoint(18, qMin(top, height() - 40) + 4)), [this](const QString& name) { m_clip.AddCurve(name); });
}

void Timeline::OpenAdd(const QPoint& at)
{
    const double time = m_workspace.Time();
    auto* menu = new QMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    menu->addAction("Event", this, [this, time] { AddAt(Kind::Event, time); });
    menu->addAction("Range", this, [this, time] { AddAt(Kind::Range, time); });
    menu->addAction("Curve", this, [this] { AddCurve(); });
    menu->popup(at);
    m_button = Qt::NoButton;                                // the menu takes the release
}

void Timeline::OpenMenu(const QPointF& at)
{
    auto* menu = new QMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    const Row* row = RowAt(at.y());
    const double time = qBound(0.0, RoundTime(TimeAt(at.x())), m_length);
    const QPoint global = mapToGlobal(at.toPoint());

    if (at.x() < HeadWidth)
    {
        if (row && row->kind == RowKind::Curve)
        {
            menu->addAction("Rename", this, [this, curve = row->index, name = row->name, global] {
                AskName("Name", Kind::Key, name, global, [this, curve](const QString& taken) { m_clip.RenameCurve(curve, taken); });
            });
            menu->addAction("Remove", this, [this, curve = row->index] { m_clip.RemoveCurve(curve); });
        }
    }
    else if (m_held.item)
    {
        const Kind kind = m_held.item->kind;
        if (kind == Kind::Key)
        {
            const Json* key = ClipEdit::Find(m_data, *m_held.item);
            const QString mode = key ? Text(*key, "mode") : QString();
            for (const QString& name : { "Linear", "Smooth", "Step" })
            {
                QAction* action = menu->addAction(name, this, [this, name] { m_clip.SetSelected({ { "mode", name.toLower().toStdString() } }); });
                action->setCheckable(true);
                action->setChecked(mode == name.toLower() || (mode.isEmpty() && name == "Linear"));
            }
            menu->addSeparator();
        }
        else if (kind != Kind::Contact && m_clip.One())
        {
            const char* key = kind == Kind::Event ? "eventName" : "name";
            const Json* item = ClipEdit::Find(m_data, *m_held.item);
            menu->addAction("Rename\tF2", this, [this, kind, key, global, held = *m_held.item, name = item ? Text(*item, key) : QString()] {
                AskName("Name", kind, name, global, [this, held, key](const QString& taken) { m_clip.Set(held, { { key, taken.toStdString() } }); });
            });
        }
        menu->addAction("Copy\tCtrl+C", this, [this] { m_clip.Copy(); });
        menu->addAction("Remove\tDel", this, [this] { m_clip.RemoveSelected(); });
    }
    else if (row)
    {
        if (row->kind == RowKind::Events) menu->addAction("Add event", this, [this, time] { AddAt(Kind::Event, time); });
        if (row->kind == RowKind::Ranges) menu->addAction("Add range", this, [this, time] { AddAt(Kind::Range, time); });
        if (row->kind == RowKind::Foot) menu->addAction("Add contact", this, [this, time, foot = m_feet[row->index]] { m_clip.Add(Kind::Contact, foot, time); });
        if (row->kind == RowKind::Curve && row->height > 40)
            menu->addAction("Add key", this, [this, time, curve = row->index, value = SnapValue(*row, ValueAt(*row, at.y()))] { m_clip.AddKey(curve, time, value); });
        menu->addAction("Paste\tCtrl+V", this, [this, time] { m_clip.Paste(time); })->setEnabled(m_clip.CanPaste());
    }
    if (row && row->kind == RowKind::Foot && m_clip.HasOwnContacts() && !m_held.item)
        menu->addAction("Find contacts again", this, [this] { m_clip.FindContactsAgain(); });

    if (menu->isEmpty()) delete menu;
    else menu->popup(global);
}

// ---------------------------------------------------------------------------------------------------------------------
// The picture

void Timeline::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.fillRect(rect(), Theme::Back);

    const QRect tracks(HeadWidth, RulerHeight, width() - HeadWidth, height() - RulerHeight);
    const double end = XOf(m_length);
    if (!m_name.isEmpty())
    {
        p.fillRect(QRectF(tracks).intersected(QRectF(HeadWidth, RulerHeight, qMax(0.0, end - HeadWidth), tracks.height())), Track);
        TimelineLook::PaintRuler(p, font(), QRect(HeadWidth, 0, width() - HeadWidth, height()), RulerHeight, XOf(0.0), m_scale, m_length, m_workspace.Time());
    }

    p.setClipRect(0, RulerHeight, width(), height() - RulerHeight);
    for (int i = 0; i < m_rows.size(); ++i)
    {
        // The feet belong together: no line between them.
        const Row& row = m_rows[i];
        const bool line = i > 0 && !(row.kind == RowKind::Foot && row.index > 0);
        if (line) p.fillRect(QRectF(0, row.top, width(), 1), RowLine);
        PaintHead(p, row);
    }
    p.setClipRect(tracks);
    for (const Row& row : m_rows) PaintRow(p, row);
    if (m_guide >= 0.0 && m_doing == Doing::Items) p.fillRect(QRectF(XOf(m_guide) - 0.5, RulerHeight, 1, height()), Theme::Accent);
    if (m_doing == Doing::Marquee && (m_last - m_press).manhattanLength() >= DragStart)
    {
        p.setPen(QPen(Theme::Accent, 1));
        p.setBrush(Faded(Theme::Accent, 0.12));
        p.drawRect(QRectF(m_press, m_last).normalized());
    }

    // The playhead over all of it.
    if (m_name.isEmpty() || m_length <= 0.0) return;
    p.setClipRect(HeadWidth, 0, width() - HeadWidth, height());
    PaintPlayhead(p, font(), XOf(m_workspace.Time()), m_workspace.Time(), height());
}

void Timeline::PaintHead(QPainter& p, const Row& row) const
{
    p.setFont(Sized(font(), 14));
    p.setPen(Name);
    const int middle = row.kind == RowKind::Curve ? row.top + 20 : row.kind == RowKind::Events ? row.top + 20 : row.kind == RowKind::Ranges ? row.top + 18 : row.top + 13;
    const QRect line(18, middle - 12, HeadWidth - 36, 24);

    if (row.kind == RowKind::Add) { Theme::DrawIcon(p, "plus", QRectF(15, row.top + 9, 20, 20), Small); return; }
    if (row.kind != RowKind::Curve)
    {
        p.drawText(line, Qt::AlignVCenter, p.fontMetrics().elidedText(row.name, Qt::ElideMiddle, line.width()));
        return;
    }

    Theme::DrawIcon(p, row.height > 40 ? "down" : "fold", QRectF(15, middle - 8, 14, 14), Small);
    const Json curves = ClipEdit::Curves(m_data);
    const QString value = Written(ClipEdit::SampleCurve(curves[size_t(row.index)], m_workspace.Time()));
    p.setFont(Sized(font(), 13));
    const int wide = p.fontMetrics().horizontalAdvance(value);
    p.setPen(Small);
    p.drawText(line, Qt::AlignVCenter | Qt::AlignRight, value);
    p.setFont(Sized(font(), 14));
    p.setPen(Name);
    p.drawText(QRect(36, line.top(), 222 - 36 - wide - 10, 24), Qt::AlignVCenter, p.fontMetrics().elidedText(row.name, Qt::ElideMiddle, 222 - 36 - wide - 10));
}

void Timeline::PaintRow(QPainter& p, const Row& row) const
{
    if (row.kind == RowKind::Curve) { PaintCurve(p, row); return; }

    const auto isOf = [&](const Shape& shape) {
        return row.kind == RowKind::Events ? shape.item.kind == Kind::Event : row.kind == RowKind::Ranges ? shape.item.kind == Kind::Range
            : row.kind == RowKind::Foot && shape.item.kind == Kind::Contact && shape.rect.top() >= row.top && shape.rect.top() < row.top + row.height;
    };
    p.setFont(Sized(font(), 13));
    for (const bool chosen : { false, true })                // what is selected lies on top
        for (const Shape& shape : m_shapes)
        {
            if (!isOf(shape) || m_clip.IsSelected(shape.item) != chosen) continue;
            const bool lit = m_hovered.item == shape.item;

            if (shape.item.kind == Kind::Event)
            {
                const QPointF at = shape.rect.center();
                p.setPen(QPen(chosen ? QColor(Qt::white) : Track, 1.5));
                p.setBrush(shape.wrong ? Theme::Bad : chosen ? Theme::Accent : lit ? QColor(Qt::white) : Mark);
                p.drawPolygon(Diamond(at, chosen ? 9 : 7));

                // A name that would run into the next event is cut there.
                double room = 1.0e6;
                if (!chosen)
                    for (const Shape& other : m_shapes)
                        if (other.item.kind == Kind::Event && other.rect.top() == shape.rect.top() && other.rect.left() > shape.rect.left())
                            room = qMin(room, other.rect.left() - at.x() - 22);
                const QString name = p.fontMetrics().elidedText(shape.name, Qt::ElideRight, int(qMin(room, 400.0)));
                if (room < 24) continue;
                p.setPen(shape.wrong ? Theme::Bad : chosen || lit ? QColor(Qt::white) : QColor(0xa5, 0xa5, 0xaa));
                p.drawText(QRectF(at.x() + 16, at.y() - 12, 420, 24), Qt::AlignVCenter, name);
                continue;
            }

            const bool range = shape.item.kind == Kind::Range;
            const QColor ink = shape.wrong ? Theme::Bad : range ? RangeInk : FootInk;
            p.setPen(chosen ? QPen(Qt::white, 1.5) : QPen(Qt::NoPen));
            p.setBrush(Faded(ink, chosen ? 0.95 : (range ? 0.6 : 0.55) + (lit ? 0.15 : 0.0)));
            p.drawRoundedRect(shape.rect, range ? 5 : 4, range ? 5 : 4);
            if (!range) continue;
            // The name stays in sight when the start of a long range is not.
            const double left = qMax(shape.rect.left(), double(HeadWidth)) + 12, room = shape.rect.right() - left - 4;
            p.setPen(chosen ? QColor(Qt::white) : QColor(0xe9, 0xe6, 0xfb));
            if (room > 12) p.drawText(QRectF(left, shape.rect.top(), room, shape.rect.height()), Qt::AlignVCenter, p.fontMetrics().elidedText(shape.name, Qt::ElideRight, int(room)));
        }
}

void Timeline::PaintCurve(QPainter& p, const Row& row) const
{
    const Json curves = ClipEdit::Curves(m_data);
    const Json keys = curves[size_t(row.index)].value("keys", Json::array());
    if (keys.empty()) return;
    const bool open = row.height > 40;
    p.save();
    p.setClipRect(QRect(HeadWidth, qMax(RulerHeight, row.top + 1), width() - HeadWidth, qMax(0, row.top + row.height - qMax(RulerHeight, row.top + 1))));

    const auto point = [&](size_t i) { return CurvePoint(row.index, Number(keys[i], "time"), Number(keys[i], "value")); };
    QPainterPath path(QPointF(XOf(0.0), point(0).y()));
    path.lineTo(point(0));
    for (size_t i = 1; i < keys.size(); ++i)
    {
        const QPointF from = point(i - 1), to = point(i);
        const QString mode = Text(keys[i - 1], "mode");
        const double third = (to.x() - from.x()) / 3.0;
        // A cubic with its handles a third of the way is exactly the smooth curve of the engine.
        if (mode == "smooth") path.cubicTo(from + QPointF(third, 0), to - QPointF(third, 0), to);
        else
        {
            if (mode == "step") path.lineTo(to.x(), from.y());
            path.lineTo(to);
        }
    }
    path.lineTo(XOf(m_length), path.currentPosition().y());

    if (open)
    {
        const double ground = CurvePoint(row.index, 0.0, 0.0).y();
        QPainterPath area = path;
        area.lineTo(XOf(m_length), ground);
        area.lineTo(XOf(0.0), ground);
        area.closeSubpath();
        p.fillPath(area, Faded(CurveInk, 0.10));
    }
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(Faded(CurveInk, open ? 1.0 : 0.7), open ? 2.0 : 1.6));
    p.drawPath(path);

    if (open)
        for (size_t i = 0; i < keys.size(); ++i)
        {
            const Item item{ Kind::Key, int(i), row.index };
            const bool chosen = m_clip.IsSelected(item), lit = m_hovered.item == item;
            p.setPen(QPen(chosen ? QColor(Qt::white) : CurveInk, 2));
            p.setBrush(chosen ? Theme::Accent : lit ? CurveInk : Track);
            p.drawEllipse(point(i), chosen ? 5.5 : 4.5, chosen ? 5.5 : 4.5);
        }
    p.restore();
}
