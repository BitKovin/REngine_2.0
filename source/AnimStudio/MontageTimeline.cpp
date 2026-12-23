#include "MontageTimeline.h"

#include "ListPopup.h"
#include "Theme.h"
#include "TimelineLook.h"
#include "Widgets.h"
#include "Workspace.h"

#include <QDragEnterEvent>
#include <QHelpEvent>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QScrollBar>
#include <QToolTip>

using namespace TimelineLook;

namespace
{
    constexpr int Lead = 24;                                // from the left edge to the start
    constexpr double DragStart = 3.0, SnapPixels = 6.0, EdgePixels = 7.0;
    constexpr int EventLane = 26, RangeLane = 28;
    constexpr double Flash = 450.0;                         // milliseconds that something told stays lit

    const QColor SectionInk(0x56, 0x60, 0x70), ClipInk(0x3b, 0x6b, 0x82), ToldInk(0x6d, 0x6d, 0x72);
    const char* const ClipMime = "application/x-animstudio-clip";

    QString Seconds(double time) { return QString::number(time, 'f', 2); }
    QString KeyOf(const QString& name, double time) { return QString("%1 %2").arg(name).arg(qRound(time * 200.0)); }
    QColor Mixed(const QColor& a, const QColor& b, double part)
    {
        return QColor::fromRgbF(float(a.redF() + (b.redF() - a.redF()) * part), float(a.greenF() + (b.greenF() - a.greenF()) * part), float(a.blueF() + (b.blueF() - a.blueF()) * part));
    }
}

MontageTimeline::MontageTimeline(Workspace& workspace, GraphEdit& graph, QWidget* parent) : QWidget(parent), m_workspace(workspace), m_graph(graph)
{
    setMinimumHeight(RulerHeight + 100);
    setMouseTracking(true);
    setAcceptDrops(true);
    setFocusPolicy(Qt::ClickFocus);
    setAttribute(Qt::WA_OpaquePaintEvent);

    m_play = new IconButton("play", "Play (Space)", 32, 20, this);
    m_play->SetInk(Qt::white);
    m_play->move(8, 6);
    m_loop = new IconButton("loop", "Begin again when it is over (L)", 32, 20, this);
    m_loop->SetInk(QColor(0x77, 0x77, 0x7c));
    m_loop->SetCheckedInk(Theme::Accent);
    m_loop->setCheckable(true);
    m_loop->move(40, 6);
    m_speed = new PickButton(false, this);
    m_speed->SetPlain(true);
    m_speed->SetInk(Theme::Muted);
    m_speed->setToolTip("Speed");
    m_across = new QScrollBar(Qt::Horizontal, this);
    m_down = new QScrollBar(Qt::Vertical, this);
    m_across->hide();
    m_down->hide();
    m_clock.start();

    connect(m_play, &QAbstractButton::clicked, this, [this] { m_workspace.SetPlaying(!m_workspace.IsPlaying()); });
    connect(m_loop, &QAbstractButton::clicked, this, [this](bool on) { m_graph.SetMontageLoops(on); });
    connect(m_speed, &QAbstractButton::clicked, this, [this] {
        QList<ListEntry> speeds;
        for (const double speed : { 0.1, 0.25, 0.5, 1.0, 2.0 })
            speeds.push_back({ QString("%1x").arg(speed), QString(), [this, speed] { m_workspace.SetSpeed(speed); } });
        ListPopup::Open(m_speed, speeds, false, 110, ListPopup::Side::Above, true, QString("%1x").arg(m_workspace.Speed()));
    });
    connect(m_across, &QScrollBar::valueChanged, this, [this](int value) { m_from = value / 1000.0; Place(); });
    connect(m_down, &QScrollBar::valueChanged, this, [this] { Place(); });
    connect(&m_graph, &GraphEdit::Changed, this, &MontageTimeline::Take);
    connect(&m_workspace, &Workspace::Changed, this, &MontageTimeline::Take);
    connect(&m_graph, &GraphEdit::Ticked, this, &MontageTimeline::Tick);
}

// ---------------------------------------------------------------------------------------------------------------------
// Where everything is

double MontageTimeline::XOf(double time) const { return HeadWidth + Lead + (time - m_from) * m_scale; }
double MontageTimeline::TimeAt(double x) const { return m_from + (x - HeadWidth - Lead) / m_scale; }

const Json& MontageTimeline::Montage() const
{
    static const Json none = Json::object();
    const Json* montage = m_graph.MontageAt(m_graph.Shown().montage);
    return montage ? *montage : none;
}

void MontageTimeline::showEvent(QShowEvent*) { Take(); }

void MontageTimeline::Take()
{
    if (!isVisible()) return;
    m_pieces = MontageData::Pieces(Montage(), m_graph.ClipLengths());
    m_length = m_pieces.isEmpty() ? 0.0 : m_pieces.last().end;
    m_sections = MontageData::Sections(Montage(), m_length);
    // What lies after the end can be seen as well, else nobody could take it back.
    m_reach = m_length;
    if (m_length > 0.0)
    {
        for (const Json& event : MontageData::List(Montage(), "animationEvents")) m_reach = qMax(m_reach, Number(event, "time"));
        for (const Json& range : MontageData::List(Montage(), "ranges")) m_reach = qMax(m_reach, Number(range, "end"));
    }
    if (m_graph.Shown().montage != m_name)
    {
        m_name = m_graph.Shown().montage;
        m_all = true;
        m_hovered = {};
        m_heard = -1;
        m_lit.clear();
    }

    m_play->SetIcon(m_workspace.IsPlaying() ? "pause" : "play");
    m_play->setToolTip(m_workspace.IsPlaying() ? "Pause (Space)" : "Play (Space)");
    m_play->setEnabled(m_graph.IsRunning());
    m_loop->setChecked(m_graph.MontageLoops());
    const double speed = m_workspace.Speed();
    m_speed->SetText(QString::number(speed, 'f', speed == 0.25 ? 2 : 1) + 'x');
    m_speed->resize(m_speed->sizeHint());
    m_speed->move(HeadWidth - 6 - m_speed->width(), 7);

    // Not while something is dragged: it would slip away below the mouse.
    if (m_all && m_button == Qt::NoButton) ShowAll();
    else Place();
}

void MontageTimeline::ShowAll()
{
    m_all = true;
    m_from = 0.0;
    m_scale = m_reach > 0.0 ? qMax(1.0, Room() / m_reach) : 100.0;
    Place();
}

void MontageTimeline::Place()
{
    ShowBars();
    m_rows.clear();
    m_shapes.clear();
    m_told.clear();
    int y = RulerHeight - (m_down->isVisible() ? m_down->value() : 0);
    const int begin = y;
    const auto row = [&](RowKind kind, int height, const QString& name) {
        m_rows.push_back({ kind, y, height, name });
        y += height;
        return y - height;
    };
    const auto most = [](const QHash<int, int>& lanes) { int found = 0; for (const int lane : lanes) found = qMax(found, lane); return found; };

    int top = row(RowKind::Sections, 40, "Sections");
    for (const MontageData::Section& section : m_sections)
    {
        const double start = XOf(section.start), end = XOf(section.end);
        m_shapes.push_back({ { Kind::Section, QString(), section.index }, QRectF(start + 0.5, top + 8, qMax(3.0, end - start - 1.0), 24), section.name });
    }

    top = row(RowKind::Clips, 64, "Clips");
    for (int i = 0; i < m_pieces.size(); ++i)
    {
        // One that is not there takes no time, but it can be seen and taken hold of.
        const double least = m_pieces[i].whole > 0.0 ? 3.0 : 36.0;
        m_shapes.push_back({ { Kind::Clip, QString(), i }, QRectF(XOf(m_pieces[i].start) + 0.5, top + 8, qMax(least, (m_pieces[i].end - m_pieces[i].start) * m_scale - 1.0), 48), m_pieces[i].clip });
    }
    m_add = QRectF((m_pieces.isEmpty() ? XOf(0.0) : qMax(XOf(m_length), m_shapes.last().rect.right())) + 8, top + 18, 28, 28);

    const double mark = 15.0 / m_scale;
    const bool still = m_doing != Doing::Items || m_button == Qt::NoButton;      // the rows would jump about while something is dragged
    QHash<int, int>&events = m_eventLanes, &ranges = m_rangeLanes;
    const Json& eventList = MontageData::List(Montage(), "animationEvents");
    const Json& rangeList = MontageData::List(Montage(), "ranges");
    if (still || events.size() != int(eventList.size())) events = Lanes(eventList, [](const Json& e) { return Number(e, "time"); }, [mark](const Json& e) { return Number(e, "time") + mark; });
    if (still || ranges.size() != int(rangeList.size())) ranges = Lanes(rangeList, [](const Json& r) { return Number(r, "start"); }, [](const Json& r) { return Number(r, "end"); });

    top = row(RowKind::Events, 40 + most(events) * EventLane, "Events");
    for (int i = 0; i < int(eventList.size()); ++i)
        m_shapes.push_back({ { Kind::Event, QString(), i }, QRectF(XOf(Number(eventList[size_t(i)], "time")) - 9, top + 11 + events.value(i) * EventLane, 18, 18), Text(eventList[size_t(i)], "eventName") });
    top = row(RowKind::Ranges, 36 + most(ranges) * RangeLane, "Ranges");
    for (int i = 0; i < int(rangeList.size()); ++i)
    {
        const double start = XOf(Number(rangeList[size_t(i)], "start")), end = XOf(Number(rangeList[size_t(i)], "end"));
        m_shapes.push_back({ { Kind::Range, QString(), i }, QRectF(start, top + 6 + ranges.value(i) * RangeLane, qMax(3.0, end - start), 24), Text(rangeList[size_t(i)], "name") });
    }

    // What the clips tell comes as well. The game says where, so that it is what the game does.
    if (const Json* now = m_graph.MontageNow(m_name); now && !MontageData::List(*now, "events").empty())
    {
        const Json& told = MontageData::List(*now, "events");
        const auto start = [](const Json& e) { return Number(e, "start"); };
        const QHash<int, int> lanes = Lanes(told, start, [&](const Json& e) { return e.value("lasts", false) ? qMax(Number(e, "end"), Number(e, "start") + mark) : Number(e, "start") + mark; });
        top = row(RowKind::Told, 32 + most(lanes) * 22, "From the clips");
        for (int i = 0; i < int(told.size()); ++i)
        {
            const Json& e = told[size_t(i)];
            const double from = Number(e, "start"), to = Number(e, "end");
            const bool lasts = e.value("lasts", false);
            const int at = top + 7 + lanes.value(i) * 22;
            m_told.push_back({ lasts ? QRectF(XOf(from), at, qMax(3.0, (to - from) * m_scale), 18) : QRectF(XOf(from) - 8, at, 16, 18), Text(e, "name"), Text(e, "from"), from, to, lasts });
        }
    }

    if (y - begin != m_below)
    {
        m_below = y - begin;
        ShowBars();
    }
    update();
}

void MontageTimeline::ShowBars()
{
    const int room = height() - RulerHeight;
    const bool down = m_below > room;
    m_down->setGeometry(width() - 10, RulerHeight, 10, room);
    m_down->setPageStep(room);
    m_down->setSingleStep(20);
    { const QSignalBlocker block(m_down); m_down->setRange(0, qMax(0, m_below - room)); }
    m_down->setVisible(down);

    const double seen = Room() / m_scale;
    const bool across = m_reach > 0.0 && seen < m_reach - 0.0005;
    m_across->setGeometry(HeadWidth, height() - 10, width() - HeadWidth - (down ? 10 : 0), 10);
    const QSignalBlocker block(m_across);
    m_across->setPageStep(int(seen * 1000));
    m_across->setSingleStep(int(seen * 50));
    m_across->setRange(0, across ? int((m_reach - seen) * 1000) : 0);
    m_from = across ? qBound(0.0, m_from, m_reach - seen) : 0.0;
    m_across->setValue(int(m_from * 1000));
    m_across->setVisible(across);
}

void MontageTimeline::Zoom(double by, double x)
{
    if (m_length <= 0.0) return;
    const double held = TimeAt(x), least = Room() / m_reach;
    m_scale = qBound(least, m_scale * by, qMax(least, 20000.0));
    m_all = m_scale <= least * 1.0001;
    Scroll(held - (x - HeadWidth - Lead) / m_scale);
}

void MontageTimeline::Scroll(double from)
{
    m_from = qBound(0.0, from, qMax(0.0, m_reach - Room() / m_scale));
    Place();
}

void MontageTimeline::Tick()
{
    if (!isVisible()) return;
    const Json& came = MontageData::List(m_graph.NowAll(), "came");
    for (const Json& each : came)
    {
        const int number = int(Number(each, "number"));
        if (m_heard < 0 || number <= m_heard) continue;
        m_lit[KeyOf(Text(each, "name"), Number(each, "time"))] = m_clock.elapsed();
    }
    m_heard = came.empty() ? qMax(0, m_heard) : int(Number(came.back(), "number"));

    if (m_workspace.IsPlaying() && !m_all && m_button == Qt::NoButton)
    {
        const double time = m_graph.MontageTime(), seen = Room() / m_scale;
        if (time < m_from || time > m_from + seen) Scroll(time);
    }
    update();
}

double MontageTimeline::Lit(const QString& name, double time) const
{
    const auto at = m_lit.constFind(KeyOf(name, time));
    return at == m_lit.constEnd() ? 0.0 : qMax(0.0, 1.0 - double(m_clock.elapsed() - *at) / Flash);
}

const MontageTimeline::Row* MontageTimeline::RowAt(double y) const
{
    if (y < RulerHeight) return nullptr;
    for (const Row& row : m_rows) if (y >= row.top && y < row.top + row.height) return &row;
    return nullptr;
}

const MontageTimeline::Row* MontageTimeline::RowOf(RowKind kind) const
{
    for (const Row& row : m_rows) if (row.kind == kind) return &row;
    return nullptr;
}

QRectF MontageTimeline::RectOf(const Item& item) const
{
    for (const Shape& shape : m_shapes) if (shape.item == item) return shape.rect;
    return QRectF();
}

// Where a section ends that nothing comes after.
QList<double> MontageTimeline::Ends() const
{
    QList<double> ends;
    const Json hold = Montage().value("hold", Json(false));
    if (m_length <= 0.0 || hold == true) return ends;
    for (int i = 0; i < m_sections.size(); ++i)
        if (m_sections[i].ends || (i + 1 == m_sections.size() && m_sections[i].next.isEmpty())) ends.push_back(m_sections[i].end);
    return ends;
}

QPointF MontageTimeline::BlendHandle(bool out) const
{
    const Row* row = RowOf(RowKind::Clips);
    const QList<double> ends = Ends();
    if (!row || m_length <= 0.0 || (out && ends.isEmpty())) return QPointF();
    const double time = m_graph.BlendTime(out);
    return QPointF(out ? XOf(ends.last() - qMin(time, m_length * 0.5)) : XOf(qMin(time, m_length)), row->top + 9);
}

QString MontageTimeline::NextOf(int section) const
{
    for (int i = 0; i < m_sections.size(); ++i)
        if (m_sections[i].index == section)
            return m_sections[i].ends ? (i + 1 < m_sections.size() ? "ends" : "") : m_sections[i].next == m_sections[i].name && !m_sections[i].next.isEmpty() ? "loops" : m_sections[i].next;
    return QString();
}

MontageTimeline::Under MontageTimeline::At(const QPointF& point) const
{
    if (point.y() < RulerHeight || point.x() < HeadWidth) return {};
    for (const bool out : { false, true })
        if (const QPointF handle = BlendHandle(out); !handle.isNull() && QLineF(handle, point).length() < 7.0) return { out ? What::BlendOut : What::BlendIn };
    if (m_add.adjusted(-2, -2, 2, 2).contains(point)) return { What::Add };

    Under found;
    for (const Shape& shape : m_shapes)
    {
        const bool bar = shape.item.kind != Kind::Event;
        QRectF rect = bar ? shape.rect.adjusted(-1, -2, 1, 2) : shape.rect;
        if (!bar) rect.setRight(rect.right() + 4 + QFontMetrics(Sized(font(), 13)).horizontalAdvance(shape.name));
        if (!rect.contains(point)) continue;
        const bool exact = shape.rect.contains(point);
        if (found.what == What::Item && !exact && !m_graph.IsSelected(shape.item)) continue;

        Edge edge = Edge::None;
        const double reach = qMin(EdgePixels, shape.rect.width() / 3.0);
        if (shape.item.kind == Kind::Clip || shape.item.kind == Kind::Range)
            edge = point.x() - shape.rect.left() < reach ? Edge::Start : shape.rect.right() - point.x() < reach ? Edge::End : Edge::None;
        if (shape.item.kind == Kind::Section && point.x() - shape.rect.left() < reach && shape.rect.left() > XOf(0.0) + 2) edge = Edge::Start;
        found = { What::Item, shape.item, edge };
        if (exact && m_graph.IsSelected(shape.item)) break;
    }
    if (found.what != What::Nothing) return found;
    for (int i = 0; i < m_told.size(); ++i)
        if (m_told[i].rect.adjusted(-1, -1, 1, 1).contains(point)) return { What::Told, {}, Edge::None, i };
    return {};
}

int MontageTimeline::DropAt(double x) const
{
    for (int i = 0; i < m_pieces.size(); ++i)
        if (x < XOf((m_pieces[i].start + m_pieces[i].end) * 0.5)) return i;
    return int(m_pieces.size());
}

// ---------------------------------------------------------------------------------------------------------------------
// Snapping

double MontageTimeline::RoundTime(double time) const { return RoundTo(time, m_scale > 2500.0 ? 0.001 : 0.01); }

// The ends of the clips, the sections, the playhead, and (`items`) all that is not being moved hold what comes near.
double MontageTimeline::Snap(double time, bool items, double* distance) const
{
    double best = SnapPixels / m_scale, snapped = time;
    const auto look = [&](double at) { if (qAbs(at - time) < best) { best = qAbs(at - time); snapped = at; } };
    look(0.0);
    for (const MontageData::Piece& piece : m_pieces) look(piece.end);
    const bool sections = m_held.what == What::Item && m_held.item.kind == Kind::Section && items;
    if (!sections) for (const MontageData::Section& section : m_sections) look(section.start);
    if (items)
    {
        look(m_graph.MontageTime());
        for (const Told& told : m_told) { look(told.start); if (told.lasts) look(told.end); }
        for (const Shape& shape : m_shapes)
        {
            if (shape.item.kind != Kind::Event && shape.item.kind != Kind::Range) continue;
            const Json* item = m_graph.IsSelected(shape.item) ? nullptr : m_graph.ObjectOf(m_graph.Shown(), shape.item);
            for (const char* key : { "time", "start", "end" }) if (item && item->contains(key)) look(Number(*item, key));
        }
    }
    if (distance) *distance = snapped == time ? 1.0e9 : best;
    return snapped;
}

// ---------------------------------------------------------------------------------------------------------------------
// The mouse

void MontageTimeline::mousePressEvent(QMouseEvent* e)
{
    if (m_button != Qt::NoButton || m_name.isEmpty()) return;
    const QPointF at = e->position();
    m_button = e->button();
    m_press = m_last = at;
    m_doing = Doing::Nothing;
    m_held = {};
    m_guide = -1.0;
    m_panFrom = m_from;

    if (e->button() == Qt::MiddleButton) { m_doing = Doing::Pan; return; }
    if (e->button() == Qt::RightButton)
    {
        m_held = At(at);
        if (m_held.what == What::Item && m_held.item.index >= 0 && !m_graph.IsSelected(m_held.item)) m_graph.Select({ m_held.item });
        m_doing = Doing::Pressed;
        return;
    }
    if (e->button() != Qt::LeftButton) return;

    if (at.x() < HeadWidth)
    {
        // The plus of a row.
        m_button = Qt::NoButton;
        const Row* row = RowAt(at.y());
        if (!row || row->kind == RowKind::Told || at.x() < HeadWidth - 34) return;
        if (row->kind == RowKind::Clips) PickClip();
        else AddAt(row->kind == RowKind::Sections ? Kind::Section : row->kind == RowKind::Events ? Kind::Event : Kind::Range, RoundTime(m_graph.MontageTime()));
        return;
    }
    if (at.y() < RulerHeight)
    {
        m_doing = Doing::Scrub;
        m_playedBefore = m_workspace.IsPlaying();
        mouseMoveEvent(e);
        return;
    }

    const bool more = e->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier);
    m_held = At(at);
    m_base = Montage();
    if (m_held.what == What::Add) { m_button = Qt::NoButton; PickClip(); return; }
    if (m_held.what == What::BlendIn || m_held.what == What::BlendOut)
    {
        m_heldTime = m_held.what == What::BlendIn ? m_graph.BlendTime(false) : qMin(m_graph.BlendTime(true), m_length * 0.5);
        m_doing = Doing::Pressed;
        return;
    }
    if (m_held.what != What::Item || m_held.item.index < 0)
    {
        m_held = {};
        m_doing = Doing::Marquee;
        m_before = more ? m_graph.Selected() : QList<Item>();
        if (!more) m_graph.Select({});
        return;
    }

    if (more && m_graph.IsSelected(m_held.item) && e->modifiers() & Qt::ControlModifier)
    {
        QList<Item> left = m_graph.Selected();
        left.removeAll(m_held.item);
        m_graph.Select(left);
        return;
    }
    if (more && !m_graph.IsSelected(m_held.item)) m_graph.Select(m_graph.Selected() + QList<Item>{ m_held.item });
    else if (!m_graph.IsSelected(m_held.item) || m_held.edge != Edge::None) m_graph.Select({ m_held.item });

    if (m_held.item.kind == Kind::Clip)
    {
        m_heldTime = m_pieces[m_held.item.index].start;
        m_heldEnd = m_pieces[m_held.item.index].end;
    }
    else if (const Json* item = m_graph.ObjectOf(m_graph.Shown(), m_held.item))
    {
        m_heldTime = Number(*item, item->contains("time") ? "time" : item->contains("start") ? "start" : "at");
        m_heldEnd = item->contains("end") ? Number(*item, "end") : m_heldTime;
    }
    m_doing = Doing::Pressed;
}

void MontageTimeline::mouseMoveEvent(QMouseEvent* e)
{
    const QPointF at = e->position();
    if (m_button == Qt::NoButton)
    {
        const Under under = At(at);
        const Row* row = RowAt(at.y());
        const bool blend = under.what == What::BlendIn || under.what == What::BlendOut;
        const bool plus = at.x() < HeadWidth && at.x() >= HeadWidth - 34 && row && row->kind != RowKind::Told;
        setCursor(blend || under.edge != Edge::None ? Qt::SizeHorCursor : under.what == What::Add || plus ? Qt::PointingHandCursor : Qt::ArrowCursor);
        if (!(under == m_hovered)) { m_hovered = under; update(); }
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
            m_doing = m_held.what != What::Item ? Doing::Blend : m_held.item.kind == Kind::Clip && m_held.edge == Edge::None ? Doing::Reorder : Doing::Items;
            ++m_gesture;
        }
        mouseMoveEvent(e);
        break;
    case Doing::Items:
    case Doing::Blend: Drag(at, e->modifiers()); break;
    case Doing::Reorder: m_last = at; m_drop = DropAt(at.x()); update(); break;
    case Doing::Pan: Scroll(m_panFrom - (at.x() - m_press.x()) / m_scale); break;
    case Doing::Scrub:
    {
        const double time = qBound(0.0, TimeAt(at.x()), m_length), snapped = e->modifiers() & Qt::AltModifier ? time : Snap(time, false);
        m_graph.HoldMontage(snapped == time ? RoundTime(time) : snapped);
        break;
    }
    case Doing::Marquee:
    {
        m_last = at;
        if (!far) break;
        const QRectF frame = QRectF(m_press, m_last).normalized();
        QList<Item> items = m_before;
        for (const Shape& shape : m_shapes)
            if ((shape.item.kind == Kind::Event || shape.item.kind == Kind::Range) && shape.rect.intersects(frame) && !items.contains(shape.item)) items.push_back(shape.item);
        m_graph.Select(items);
        update();
        break;
    }
    default: break;
    }
}

void MontageTimeline::Drag(const QPointF& to, Qt::KeyboardModifiers keys)
{
    const bool free = keys & Qt::AltModifier;
    double by = (to.x() - m_press.x()) / m_scale;
    const QString gesture = QString("montage %1").arg(m_gesture);
    Json next = m_base;
    m_guide = -1.0;

    if (m_doing == Doing::Blend)
    {
        const bool out = m_held.what == What::BlendOut;
        next[out ? "blendOut" : "blendIn"] = RoundTo(qBound(0.0, m_heldTime + (out ? -by : by), out ? m_length * 0.5 : m_length), 0.01);
        m_graph.SetMontage(next, gesture);
        return;
    }

    // The end that is held snaps; of a whole range the end that is nearer to something.
    const double held = m_held.edge == Edge::End ? m_heldEnd : m_heldTime;
    double wanted = RoundTime(held + by) - held;
    if (!free && m_held.item.kind == Kind::Clip)
    {
        // What lies on it moves along: only the playhead stands still.
        if (const double head = m_graph.MontageTime(); m_held.edge == Edge::End && qAbs(held + by - head) * m_scale < SnapPixels) { wanted = head - held; m_guide = head; }
    }
    else if (!free)
    {
        double near = 1.0e9, nearEnd = 1.0e9;
        const double start = Snap(held + by, true, &near), end = Snap(m_heldEnd + by, true, &nearEnd);
        if (m_held.edge == Edge::None && nearEnd < near) { wanted = end - m_heldEnd; m_guide = end; }
        else if (near < 1.0e8) { wanted = start - held; m_guide = start; }
    }
    by = wanted;

    if (m_held.item.kind == Kind::Clip) MontageData::Trim(next, m_held.item.index, m_held.edge == Edge::Start, by, m_graph.ClipLengths());
    else if (m_held.item.kind == Kind::Section) { if (m_heldTime > 0.0005) MontageData::Shift(next, "sections", m_held.item.index, by, m_length - 0.01); }
    else if (m_held.edge != Edge::None)
    {
        Json& range = next["ranges"][size_t(m_held.item.index)];
        if (m_held.edge == Edge::Start) range["start"] = qBound(0.0, RoundTo(m_heldTime + by, 0.001), m_heldEnd - 0.01);
        else range["end"] = qBound(m_heldTime + 0.01, RoundTo(m_heldEnd + by, 0.001), m_length);
    }
    else
    {
        // All of them stay as far apart as they are.
        for (const Item& item : m_graph.Selected())
        {
            const char* list = item.kind == Kind::Event ? "animationEvents" : item.kind == Kind::Range ? "ranges" : nullptr;
            if (!list || item.index >= int(MontageData::List(next, list).size())) continue;
            const Json& one = next[list][size_t(item.index)];
            const double start = Number(one, one.contains("time") ? "time" : "start"), end = one.contains("end") ? Number(one, "end") : start;
            by = qBound(-start, by, qMax(-start, m_length - end));
        }
        for (const Item& item : m_graph.Selected())
            if (item.kind == Kind::Event || item.kind == Kind::Range) MontageData::Shift(next, item.kind == Kind::Event ? "animationEvents" : "ranges", item.index, by, m_length);
    }
    m_graph.SetMontage(next, gesture);
}

void MontageTimeline::mouseReleaseEvent(QMouseEvent* e)
{
    if (e->button() != m_button) return;
    const Doing was = m_doing;
    m_button = Qt::NoButton;
    m_doing = Doing::Nothing;
    m_guide = -1.0;

    if (was == Doing::Scrub && m_playedBefore) m_workspace.SetPlaying(true);
    if (was == Doing::Pressed && e->button() == Qt::RightButton) OpenMenu(e->position());
    if (was == Doing::Pressed && e->button() == Qt::LeftButton && m_held.what == What::Item && !(e->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier))) m_graph.Select({ m_held.item });
    if (was == Doing::Reorder)
    {
        const int from = m_held.item.index, to = std::exchange(m_drop, -1);
        if (to >= 0 && to != from && to != from + 1)
        {
            Json next = Montage();
            MontageData::MoveClip(next, from, to, m_graph.ClipLengths());
            m_graph.Select({ { Kind::Clip, QString(), to > from ? to - 1 : to } });
            m_graph.SetMontage(next);
        }
    }
    Take();
}

void MontageTimeline::mouseDoubleClickEvent(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton || m_name.isEmpty() || e->position().x() < HeadWidth) { mousePressEvent(e); return; }
    const QPointF at = e->position();
    if (at.y() < RulerHeight) { ShowAll(); return; }

    const Under under = At(at);
    const Row* row = RowAt(at.y());
    const double time = qBound(0.0, RoundTime(TimeAt(at.x())), m_length);
    if (under.what == What::Told) { emit ClipAsked(m_told[under.told].from); return; }
    if (under.what == What::Item && under.item.kind == Kind::Clip) { emit ClipAsked(m_pieces[under.item.index].clip); return; }
    if (under.what == What::Item && under.item.kind != Kind::Section)
    {
        if (const Json* item = m_graph.ObjectOf(m_graph.Shown(), under.item)) m_graph.HoldMontage(Number(*item, item->contains("time") ? "time" : "start"));
        return;
    }
    if (!row || m_length <= 0.0) return;
    if (row->kind == RowKind::Sections) AddAt(Kind::Section, time);
    if (row->kind == RowKind::Events) AddAt(Kind::Event, time);
    if (row->kind == RowKind::Ranges) AddAt(Kind::Range, time);
}

void MontageTimeline::wheelEvent(QWheelEvent* e)
{
    e->accept();
    if (m_name.isEmpty()) return;
    const double steps = (e->angleDelta().y() + e->angleDelta().x()) / 120.0;
    if (e->modifiers() & Qt::ShiftModifier || e->angleDelta().y() == 0) Scroll(m_from - steps * 60.0 / m_scale);
    else if (m_down->isVisible() && !(e->modifiers() & Qt::ControlModifier) && e->position().y() > RulerHeight) m_down->setValue(m_down->value() - int(steps * 40));
    else Zoom(std::pow(1.2, steps), qMax(double(HeadWidth + Lead), e->position().x()));
}

void MontageTimeline::leaveEvent(QEvent*)
{
    if (m_hovered.what == What::Nothing) return;
    m_hovered = {};
    update();
}

void MontageTimeline::resizeEvent(QResizeEvent*)
{
    if (m_all) ShowAll();
    else Place();
}

void MontageTimeline::dragEnterEvent(QDragEnterEvent* e) { if (e->mimeData()->hasFormat(ClipMime)) e->acceptProposedAction(); }
void MontageTimeline::dragMoveEvent(QDragMoveEvent* e) { m_drop = DropAt(e->position().x()); update(); e->acceptProposedAction(); }
void MontageTimeline::dragLeaveEvent(QDragLeaveEvent*) { m_drop = -1; update(); }
void MontageTimeline::dropEvent(QDropEvent* e)
{
    const int before = std::exchange(m_drop, -1);
    AddClip(QString::fromUtf8(e->mimeData()->data(ClipMime)), before);
    e->acceptProposedAction();
}

bool MontageTimeline::event(QEvent* e)
{
    if (e->type() != QEvent::ToolTip) return QWidget::event(e);
    const auto* help = static_cast<QHelpEvent*>(e);
    const Under under = At(help->pos());
    QStringList lines;
    if (under.what == What::BlendIn) lines << "Blend in  " + Seconds(m_graph.BlendTime(false)) + " s";
    if (under.what == What::BlendOut) lines << "Blend out  " + Seconds(m_graph.BlendTime(true)) + " s";
    if (under.what == What::Add) lines << "Add a clip";
    if (under.what == What::Told) lines << m_told[under.told].name << "from " + m_told[under.told].from;
    if (under.what == What::Item && under.item.kind == Kind::Clip)
    {
        const MontageData::Piece& piece = m_pieces[under.item.index];
        lines << piece.clip << QString("%1 to %2 of %3 s").arg(Seconds(piece.from), Seconds(piece.to), Seconds(piece.whole));
        if (piece.whole <= 0.0) lines = QStringList{ QString("There is no clip \"%1\"").arg(piece.clip) };
    }
    else if (under.what == What::Item)
        if (const Json* item = m_graph.ObjectOf(m_graph.Shown(), under.item))
        {
            lines << Text(*item, under.item.kind == Kind::Event ? "eventName" : "name");
            for (const char* key : { "userData1", "userData2", "userData3" }) if (!Text(*item, key).isEmpty()) lines << Text(*item, key);
        }
    if (lines.isEmpty()) QToolTip::hideText();
    else QToolTip::showText(help->globalPos(), lines.join('\n'), this);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Adding, and the menu

void MontageTimeline::AddClip(const QString& clip, int before)
{
    if (clip.isEmpty() || m_graph.Clips().empty()) return;
    const int at = before < 0 ? int(MontageData::List(Montage(), "clips").size()) : before;
    Json next = Montage();
    MontageData::InsertClip(next, at, { { "clip", clip.toStdString() } }, m_graph.ClipLengths());
    m_graph.SetMontage(next);
    m_graph.Select({ { Kind::Clip, QString(), at } });
}

void MontageTimeline::PickClip(int before)
{
    QList<ListEntry> entries;
    for (const Json& clip : m_graph.Clips())
        entries.push_back({ Text(clip, "name"), GraphEdit::ClipDetail(clip), [this, before, name = Text(clip, "name")] { AddClip(name, before); } });
    const Row* row = RowOf(RowKind::Clips);
    const double x = before >= 0 && before < m_pieces.size() ? XOf(m_pieces[before].start) : m_add.left();
    ListPopup::Open(this, entries, true, 320, ListPopup::Side::Above)->MoveTo(mapToGlobal(QPoint(int(qBound(double(HeadWidth), x, qMax(double(HeadWidth), width() - 330.0))), row ? row->top + 6 : RulerHeight)));
}

void MontageTimeline::AskName(const QString& what, const QStringList& names, const QString& current, const QPoint& at, std::function<void(const QString&)> take)
{
    QList<ListEntry> entries;
    for (const QString& name : names) entries.push_back({ name, QString(), [take, name] { take(name); } });
    ListPopup* popup = ListPopup::Open(this, entries, true, 260, ListPopup::Side::Above, false, current);
    popup->OfferNew(what, take);
    popup->MoveTo(at);
}

void MontageTimeline::AddAt(Kind kind, double time)
{
    if (m_length <= 0.0) return;
    const Row* row = RowOf(kind == Kind::Section ? RowKind::Sections : kind == Kind::Event ? RowKind::Events : RowKind::Ranges);
    const QPoint at = mapToGlobal(QPoint(int(qBound(double(HeadWidth), XOf(time), qMax(double(HeadWidth), width() - 280.0))), (row ? row->top : RulerHeight) + 4));
    const QString what = kind == Kind::Section ? "Name of the section" : kind == Kind::Event ? "Name of the event" : "Name of the range";
    AskName(what, kind == Kind::Section ? QStringList() : m_graph.NotifyNames(kind), QString(), at, [this, kind, time](const QString& name) {
        Json next = Montage();
        const char* list = kind == Kind::Section ? "sections" : kind == Kind::Event ? "animationEvents" : "ranges";
        if (!next.contains(list) || !next[list].is_array()) next[list] = Json::array();
        const double start = RoundTo(qBound(0.0, time, kind == Kind::Event ? m_length : m_length - 0.02), 0.001);
        if (kind == Kind::Section)
        {
            // Two sections cannot begin at the same place: the one there is gets the name.
            for (const MontageData::Section& section : m_sections)
                if (section.index >= 0 && qAbs(section.start - start) < 0.005) { m_graph.Set(m_graph.Shown(), { { kind, QString(), section.index } }, "name", MontageData::FreshName(next, name).toStdString()); return; }
            next[list].push_back({ { "name", MontageData::FreshName(next, name).toStdString() }, { "at", start } });
        }
        else if (kind == Kind::Event) next[list].push_back({ { "eventName", name.toStdString() }, { "time", start } });
        else next[list].push_back({ { "name", name.toStdString() }, { "start", start }, { "end", RoundTo(qMin(m_length, start + qMax(0.05, 60.0 / m_scale)), 0.01) } });
        const int index = int(next[list].size()) - 1;
        m_graph.SetMontage(next);
        m_graph.Select({ { kind, QString(), index } });
    });
}

void MontageTimeline::Rename(const QPoint& globalPoint)
{
    if (m_graph.Selected().size() != 1) return;
    const Item item = m_graph.Selected().first();
    const Json* object = item.kind == Kind::Event || item.kind == Kind::Range || item.kind == Kind::Section ? m_graph.ObjectOf(m_graph.Shown(), item) : nullptr;
    if (!object) return;
    const char* key = item.kind == Kind::Event ? "eventName" : "name";
    AskName("Name", item.kind == Kind::Section ? QStringList() : m_graph.NotifyNames(item.kind), Text(*object, key), globalPoint, [this, item, key](const QString& name) {
        m_graph.Set(m_graph.Shown(), { item }, key, (item.kind == Kind::Section ? MontageData::FreshName(Montage(), name) : name).toStdString());
    });
}

void MontageTimeline::Split(double time)
{
    Json next = Montage();
    if (MontageData::Split(next, RoundTime(time), m_graph.ClipLengths())) m_graph.SetMontage(next);
}

void MontageTimeline::OpenMenu(const QPointF& at)
{
    auto* menu = new QMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    const Row* row = RowAt(at.y());
    const double time = qBound(0.0, RoundTime(TimeAt(at.x())), m_length);
    const QPoint global = mapToGlobal(at.toPoint());
    const Under under = m_held;

    if (under.what == What::Told) menu->addAction("Open in Clips", this, [this, clip = m_told[under.told].from] { emit ClipAsked(clip); });
    else if (under.what == What::Item && under.item.kind == Kind::Section)
    {
        const QString name = [&] { for (const Shape& shape : m_shapes) if (shape.item == under.item) return shape.name; return QString(); }();
        if (!name.isEmpty())
        {
            menu->addAction("Play from here", this, [this, name] { m_graph.JumpTo(name); });
            if (!m_graph.MontageSection().isNull() && m_graph.MontageSection() != name) menu->addAction(QString("Play after \"%1\"").arg(m_graph.MontageSection()), this, [this, name] { m_graph.GoOnWith(name); });
            menu->addSeparator();
        }
        menu->addAction("New section here", this, [this, time] { AddAt(Kind::Section, time); });
        if (under.item.index >= 0)
        {
            menu->addAction("Rename\tF2", this, [this, global] { Rename(global); });
            menu->addAction("Remove\tDel", this, [this] { m_graph.Remove(m_graph.Selected()); });
        }
    }
    else if (under.what == What::Item)
    {
        if (under.item.kind == Kind::Clip)
        {
            menu->addAction("Open in Clips", this, [this, clip = m_pieces[under.item.index].clip] { emit ClipAsked(clip); });
            menu->addAction("Split here", this, [this, time] { Split(time); });
            menu->addAction("Insert a clip before it", this, [this, index = under.item.index] { PickClip(index); });
            menu->addAction("Duplicate\tCtrl+D", this, [this] { m_graph.Duplicate(); });
        }
        else menu->addAction("Rename\tF2", this, [this, global] { Rename(global); });
        menu->addAction("Copy\tCtrl+C", this, [this] { m_graph.Copy(); });
        menu->addAction("Remove\tDel", this, [this] { m_graph.Remove(m_graph.Selected()); });
    }
    else if (row && at.x() >= HeadWidth && m_length > 0.0)
    {
        if (row->kind == RowKind::Events) menu->addAction("Add event", this, [this, time] { AddAt(Kind::Event, time); });
        if (row->kind == RowKind::Ranges) menu->addAction("Add range", this, [this, time] { AddAt(Kind::Range, time); });
        menu->addAction("Paste\tCtrl+V", this, [this, time] { m_graph.Paste({ time, 0.0 }); });
    }
    if (menu->isEmpty()) delete menu;
    else menu->popup(global);
}

// ---------------------------------------------------------------------------------------------------------------------
// The picture

void MontageTimeline::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.fillRect(rect(), Theme::Back);
    if (m_name.isEmpty()) return;

    const QRect tracks(HeadWidth, RulerHeight, width() - HeadWidth, height() - RulerHeight);
    p.fillRect(QRectF(tracks).intersected(QRectF(HeadWidth, RulerHeight, qMax(0.0, XOf(m_length) - HeadWidth), tracks.height())), Track);
    const double time = m_graph.MontageTime();
    if (m_length > 0.0) PaintRuler(p, font(), QRect(HeadWidth, 0, width() - HeadWidth, height()), RulerHeight, XOf(0.0), m_scale, m_length, time);

    p.setClipRect(0, RulerHeight, width(), height() - RulerHeight);
    for (int i = 0; i < m_rows.size(); ++i)
    {
        const Row& row = m_rows[i];
        if (i > 0) p.fillRect(QRectF(0, row.top, width(), 1), RowLine);
        const int middle = row.kind == RowKind::Clips ? row.top + row.height / 2 : row.kind == RowKind::Told ? row.top + 16 : row.top + 20;
        p.setFont(Sized(font(), row.kind == RowKind::Told ? 13 : 14));
        p.setPen(row.kind == RowKind::Told ? Small : Name);
        p.drawText(QRect(14, middle - 12, HeadWidth - 18, 24), Qt::AlignVCenter, row.name);
        if (row.kind != RowKind::Told) Theme::DrawIcon(p, "plus", QRectF(HeadWidth - 28, middle - 8, 16, 16), Small);
    }

    p.setClipRect(tracks);
    for (const Row& row : m_rows)
    {
        if (row.kind == RowKind::Sections) PaintSections(p, row);
        else if (row.kind == RowKind::Clips) PaintClips(p, row);
        else if (row.kind == RowKind::Told) PaintTold(p, row);
        else PaintEvents(p, row);
    }
    if (m_guide >= 0.0 && m_doing == Doing::Items) p.fillRect(QRectF(XOf(m_guide) - 0.5, RulerHeight, 1, height()), Theme::Accent);
    if (m_doing == Doing::Marquee && (m_last - m_press).manhattanLength() >= DragStart)
    {
        p.setPen(QPen(Theme::Accent, 1));
        p.setBrush(Faded(Theme::Accent, 0.12));
        p.drawRect(QRectF(m_press, m_last).normalized());
    }
    if (m_length <= 0.0) return;
    p.setClipRect(HeadWidth, 0, width() - HeadWidth, height());
    PaintPlayhead(p, font(), XOf(time), time, height());
}

void MontageTimeline::PaintSections(QPainter& p, const Row&) const
{
    const QString playing = m_graph.MontageSection();
    p.setFont(Sized(font(), 13));
    if (m_length <= 0.0) return;
    for (int i = 0; i < m_sections.size(); ++i)
    {
        const MontageData::Section& section = m_sections[i];
        const Item item{ Kind::Section, QString(), section.index };
        const QRectF rect = RectOf(item);
        const bool chosen = section.index >= 0 && m_graph.IsSelected(item), lit = m_hovered.what == What::Item && m_hovered.item == item;
        const bool plays = !m_graph.MontageSection().isNull() && section.name == playing && m_sections.size() > 1;
        const bool wrong = section.index >= 0 && [&] {
            for (const GraphEdit::Mistake& mistake : m_graph.Mistakes()) if (mistake.node == '@' + m_name && mistake.field.startsWith(QString("sections.%1.").arg(section.index))) return true;
            return false;
        }();
        p.setPen(chosen ? QPen(Qt::white, 1.5) : QPen(Qt::NoPen));
        p.setBrush(Faded(wrong ? Theme::Bad : plays ? Theme::Accent : SectionInk, section.index < 0 ? 0.35 : (plays ? 0.62 : 0.7) + (lit ? 0.15 : 0.0)));
        p.drawRoundedRect(rect, 5, 5);

        // What comes after it, when that is not simply the next one.
        const QString next = NextOf(section.index);
        const double left = qMax(rect.left(), double(HeadWidth)) + 11;
        double right = rect.right() - 9;
        if (!next.isEmpty() && rect.width() > 40)
        {
            const QColor ink(0xe6, 0xe9, 0xee);
            if (next == "loops" || next == "ends") { Theme::DrawIcon(p, next == "loops" ? "loop" : "stop", QRectF(right - 13, rect.center().y() - 7, 14, 14), ink); right -= 20; }
            else
            {
                const QString text = QString(QChar(0x2192)) + ' ' + next;
                const double wide = qMin(double(p.fontMetrics().horizontalAdvance(text)), rect.width() * 0.5);
                p.setPen(ink);
                p.drawText(QRectF(right - wide, rect.top(), wide, rect.height()), Qt::AlignVCenter | Qt::AlignRight, p.fontMetrics().elidedText(text, Qt::ElideRight, int(wide) + 1));
                right -= wide + 10;
            }
        }
        if (right - left < 8) continue;
        p.setPen(section.index < 0 ? Theme::Faint : chosen || plays ? QColor(Qt::white) : QColor(0xe4, 0xe7, 0xec));
        p.drawText(QRectF(left, rect.top(), right - left, rect.height()), Qt::AlignVCenter, p.fontMetrics().elidedText(section.name, Qt::ElideRight, int(right - left)));
    }
}

void MontageTimeline::PaintClip(QPainter& p, const QRectF& rect, int index, bool chosen, bool lit) const
{
    const MontageData::Piece& piece = m_pieces[index];
    const bool wrong = piece.whole <= 0.0 && !m_graph.Clips().empty();
    p.setPen(chosen ? QPen(Qt::white, 1.5) : QPen(Qt::NoPen));
    p.setBrush(Faded(wrong ? Theme::Bad : ClipInk, lit || chosen ? 1.0 : 0.82));
    p.drawRoundedRect(rect, 5, 5);
}

void MontageTimeline::PaintClipText(QPainter& p, const QRectF& rect, int index) const
{
    const MontageData::Piece& piece = m_pieces[index];
    if (piece.whole <= 0.0 && rect.width() < 40) { Theme::DrawIcon(p, "warn", QRectF(rect.center() - QPointF(8, 8), QSizeF(16, 16)), Qt::white); return; }
    const double left = qMax(rect.left(), double(HeadWidth)) + 11, room = rect.right() - left - 8;
    if (room < 10) return;
    QStringList details;
    if (piece.from > 0.0005 || piece.to < piece.whole - 0.0005) details << Seconds(piece.from) + QChar(0x2013) + Seconds(piece.to);
    if (qAbs(piece.rate - 1.0) > 0.0005) details << QString::number(piece.rate, 'g', 3) + 'x';
    p.setFont(Sized(font(), 13));
    p.setPen(QColor(0xef, 0xf4, 0xf7));
    p.drawText(QRectF(left, rect.top() + (details.isEmpty() ? 0 : 6), room, details.isEmpty() ? rect.height() : 20), Qt::AlignVCenter, p.fontMetrics().elidedText(piece.clip, Qt::ElideRight, int(room)));
    if (details.isEmpty()) return;
    p.setFont(Sized(font(), 12));
    p.setPen(QColor(0xef, 0xf4, 0xf7, 170));
    p.drawText(QRectF(left, rect.top() + 24, room, 18), Qt::AlignVCenter, p.fontMetrics().elidedText(details.join("   "), Qt::ElideRight, int(room)));
}

void MontageTimeline::PaintClips(QPainter& p, const Row& row) const
{
    const auto lit = [&](int i) { return m_hovered.what == What::Item && m_hovered.item == Item{ Kind::Clip, QString(), i }; };
    for (const bool chosen : { false, true })
        for (int i = 0; i < m_pieces.size(); ++i)
            if (const Item item{ Kind::Clip, QString(), i }; m_graph.IsSelected(item) == chosen) PaintClip(p, RectOf(item), i, chosen, lit(i));

    // Darker while the graph shows through: on the way in and on the way out.
    if (m_length > 0.0)
    {
        const double top = row.top + 8, bottom = row.top + 56;
        const QColor shade(0x10, 0x10, 0x11, 150), line(0xff, 0xff, 0xff, 90);
        const auto ramp = [&](double from, double to) {      // from nothing to all of it
            if (qAbs(to - from) < 0.0005) return;
            QPolygonF over({ QPointF(XOf(from), bottom), QPointF(XOf(to), top), QPointF(XOf(from), top) });
            p.setPen(Qt::NoPen);
            p.setBrush(shade);
            p.drawPolygon(over);
            p.setPen(QPen(line, 1.2));
            p.drawLine(over[0], over[1]);
        };
        ramp(0.0, qMin(m_graph.BlendTime(false), m_length));
        for (const double end : Ends()) ramp(end, end - qMin(m_graph.BlendTime(true), m_length * 0.5));
        for (const bool out : { false, true })
        {
            const QPointF handle = BlendHandle(out);
            if (handle.isNull()) continue;
            const bool held = m_hovered.what == (out ? What::BlendOut : What::BlendIn) || (m_doing == Doing::Blend && m_held.what == (out ? What::BlendOut : What::BlendIn));
            p.setPen(QPen(Track, 1.5));
            p.setBrush(held ? Theme::Accent : QColor(0xdf, 0xe6, 0xea));
            p.drawEllipse(handle, held ? 6.0 : 4.5, held ? 6.0 : 4.5);
        }
    }

    for (int i = 0; i < m_pieces.size(); ++i) PaintClipText(p, RectOf({ Kind::Clip, QString(), i }), i);

    const bool over = m_hovered.what == What::Add;
    p.setPen(Qt::NoPen);
    p.setBrush(over ? Theme::FieldHover : Theme::Field);
    p.drawRoundedRect(m_add, 6, 6);
    Theme::DrawIcon(p, "plus", m_add.adjusted(6, 6, -6, -6), over ? QColor(Qt::white) : Small);
    if (m_pieces.isEmpty())
    {
        p.setFont(Sized(font(), 13));
        p.setPen(Theme::Faint);
        p.drawText(QRectF(m_add.right() + 12, m_add.top(), 400, m_add.height()), Qt::AlignVCenter, "Add a clip, or drag one here");
    }

    if (m_doing == Doing::Reorder)
    {
        QRectF ghost = RectOf(m_held.item).translated(m_last.x() - m_press.x(), 4);
        p.setOpacity(0.7);
        PaintClip(p, ghost, m_held.item.index, true, true);
        PaintClipText(p, ghost, m_held.item.index);
        p.setOpacity(1.0);
    }
    if (m_drop >= 0)
    {
        const double x = XOf(m_drop < m_pieces.size() ? m_pieces[m_drop].start : m_length);
        p.fillRect(QRectF(x - 1.5, row.top + 3, 3, row.height - 6), Theme::Accent);
    }
}

void MontageTimeline::PaintEvents(QPainter& p, const Row& row) const
{
    const Kind kind = row.kind == RowKind::Events ? Kind::Event : Kind::Range;
    const double head = m_graph.MontageTime();
    p.setFont(Sized(font(), 13));
    for (const bool chosen : { false, true })                // what is selected lies on top
        for (const Shape& shape : m_shapes)
        {
            if (shape.item.kind != kind || m_graph.IsSelected(shape.item) != chosen) continue;
            const Json* item = m_graph.ObjectOf(m_graph.Shown(), shape.item);
            if (!item) continue;
            const bool over = m_hovered.what == What::Item && m_hovered.item == shape.item;
            const bool wrong = Number(*item, kind == Kind::Event ? "time" : "end") > m_length + 0.001;
            if (kind == Kind::Event)
            {
                const QPointF at = shape.rect.center();
                const double told = Lit(shape.name, Number(*item, "time"));
                if (told > 0.0) { p.setPen(Qt::NoPen); p.setBrush(Faded(Theme::Hit, 0.45 * told)); p.drawEllipse(at, 9 + 6 * told, 9 + 6 * told); }
                p.setPen(QPen(chosen ? QColor(Qt::white) : Track, 1.5));
                p.setBrush(wrong ? Theme::Bad : Mixed(chosen ? Theme::Accent : over ? QColor(Qt::white) : Mark, Theme::Hit, told));
                p.drawPolygon(Diamond(at, chosen ? 9 : 7));
                double room = 1.0e6;
                if (!chosen)
                    for (const Shape& other : m_shapes)
                        if (other.item.kind == kind && other.rect.top() == shape.rect.top() && other.rect.left() > shape.rect.left()) room = qMin(room, other.rect.left() - at.x() - 22);
                if (room < 24) continue;
                p.setPen(wrong ? Theme::Bad : chosen || over ? QColor(Qt::white) : Mixed(QColor(0xa5, 0xa5, 0xaa), Theme::Hit, told));
                p.drawText(QRectF(at.x() + 16, at.y() - 12, 420, 24), Qt::AlignVCenter, p.fontMetrics().elidedText(shape.name, Qt::ElideRight, int(qMin(room, 400.0))));
                continue;
            }
            const bool in = head >= Number(*item, "start") && head < Number(*item, "end");
            p.setPen(chosen ? QPen(Qt::white, 1.5) : QPen(Qt::NoPen));
            p.setBrush(Faded(wrong ? Theme::Bad : RangeInk, chosen || in ? 0.95 : over ? 0.75 : 0.6));
            p.drawRoundedRect(shape.rect, 5, 5);
            const double left = qMax(shape.rect.left(), double(HeadWidth)) + 12, room = shape.rect.right() - left - 4;
            p.setPen(chosen || in ? QColor(Qt::white) : QColor(0xe9, 0xe6, 0xfb));
            if (room > 12) p.drawText(QRectF(left, shape.rect.top(), room, shape.rect.height()), Qt::AlignVCenter, p.fontMetrics().elidedText(shape.name, Qt::ElideRight, int(room)));
        }
}

// Quieter than its own: they are changed at the clip.
void MontageTimeline::PaintTold(QPainter& p, const Row&) const
{
    const double head = m_graph.MontageTime();
    p.setFont(Sized(font(), 12));
    for (int i = 0; i < m_told.size(); ++i)
    {
        const Told& told = m_told[i];
        const bool over = m_hovered.what == What::Told && m_hovered.told == i;
        const double lit = Lit(told.name, told.start);
        if (told.lasts)
        {
            const bool in = head >= told.start && head < told.end;
            p.setPen(Qt::NoPen);
            p.setBrush(Faded(RangeInk, in ? 0.6 : over ? 0.45 : 0.3));
            p.drawRoundedRect(told.rect, 4, 4);
            const double left = qMax(told.rect.left(), double(HeadWidth)) + 9, room = told.rect.right() - left - 4;
            p.setPen(QColor(0xc9, 0xc5, 0xde));
            if (room > 12) p.drawText(QRectF(left, told.rect.top(), room, told.rect.height()), Qt::AlignVCenter, p.fontMetrics().elidedText(told.name, Qt::ElideRight, int(room)));
            continue;
        }
        const QPointF at = told.rect.center();
        p.setPen(QPen(Track, 1.5));
        p.setBrush(Mixed(over ? Mark : ToldInk, Theme::Hit, lit));
        p.drawPolygon(Diamond(at, 6));
        double room = 1.0e6;
        for (const Told& other : m_told) if (other.rect.top() == told.rect.top() && other.rect.left() > told.rect.left()) room = qMin(room, other.rect.left() - at.x() - 18);
        if (room < 20) continue;
        p.setPen(Mixed(over ? Mark : Small, Theme::Hit, lit));
        p.drawText(QRectF(at.x() + 13, at.y() - 10, 400, 20), Qt::AlignVCenter, p.fontMetrics().elidedText(told.name, Qt::ElideRight, int(qMin(room, 390.0))));
    }
}
