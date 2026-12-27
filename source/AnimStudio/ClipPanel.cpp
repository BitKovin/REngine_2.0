#include "ClipPanel.h"

#include "ListPopup.h"
#include "Theme.h"
#include "Timeline.h"
#include "Widgets.h"
#include "Workspace.h"

#include <QLabel>
#include <QVBoxLayout>

namespace
{
    const QStringList Shapes = { "linear", "smooth", "step" };
    const QStringList Spaces = { "", "Local", "Mesh" };

    // What an additive clip can be compared with, as the file calls it and as it reads.
    const std::pair<const char*, const char*> Bases[] = {
        { "OwnFrame", "Frame of this clip" }, { "OtherFrame", "Frame of another clip" }, { "OtherClip", "Another clip, in step" }, { "RestPose", "Rest pose" } };
}

ClipPanel::ClipPanel(Workspace& workspace, ClipEdit& clip, Timeline& timeline, QWidget* parent)
    : QWidget(parent), m_workspace(workspace), m_clip(clip), m_timeline(timeline)
{
    setFixedWidth(299);
    auto* column = new QVBoxLayout(this);
    column->setContentsMargins(18, 14, 18, 18);
    column->setSpacing(0);

    m_title = new PickButton(false);
    m_title->SetPlain(true);
    m_title->SetStrong(true);
    m_title->SetWidest(260);
    column->addWidget(m_title);
    column->addSpacing(15);

    const auto seconds = [this](const char* key) {
        auto* field = new NumberField("s", 0, 3600, 0.005, 3);
        field->SetFewestDecimals(2);
        connect(field, &NumberField::Edited, this, [this, key](double value, const QString& gesture) { Change(key, value, gesture); });
        return field;
    };
    m_time = seconds("time");
    m_start = seconds("start");
    m_end = seconds("end");
    m_value = new NumberField(QString(), -1.0e6, 1.0e6, 0.01, 3);
    m_value->SetFewestDecimals(2);
    connect(m_value, &NumberField::Edited, this, [this](double value, const QString& gesture) { Change("value", value, gesture); });
    m_shape = new Segment({ "Linear", "Smooth", "Step" }, true);
    connect(m_shape, &Segment::Picked, this, [this](int index) { m_clip.SetSelected({ { "mode", Shapes[index].toStdString() } }); });
    const char* const keys[] = { "userData1", "userData2", "userData3" };
    for (int i = 0; i < 3; ++i)
    {
        m_data[i] = new TextField;
        connect(m_data[i], &TextField::Edited, this, [this, key = keys[i]](const QString& text) { Change(key, text.toStdString()); });
    }

    m_timeRow = PanelRow(column, "Time", { m_time });
    m_startRow = PanelRow(column, "Start", { m_start });
    m_endRow = PanelRow(column, "End", { m_end });
    m_valueRow = PanelRow(column, "Value", { m_value });
    m_shapeRow = PanelRow(column, QString(), { m_shape });
    m_dataRow = PanelRow(column, "Data", { m_data[0] });

    m_fold = new FoldButton;
    column->addSpacing(2);
    column->addWidget(m_fold);
    m_advanced = new QWidget;
    auto* advanced = new QVBoxLayout(m_advanced);
    advanced->setContentsMargins(0, 8, 0, 0);
    advanced->setSpacing(0);
    PanelRow(advanced, "Data 2", { m_data[1] });
    PanelRow(advanced, "Data 3", { m_data[2] });
    column->addWidget(m_advanced);
    connect(m_fold, &QAbstractButton::toggled, this, &ClipPanel::Refresh);

    m_length = new QLabel;
    m_speed = new QLabel;
    m_lengthRow = PanelRow(column, "Length", { m_length }, nullptr, 4);
    m_speedRow = PanelRow(column, "Foot speed", { m_speed }, nullptr, 4);
    m_speedRow->setToolTip("How fast the feet go over the ground: the speed at which they do not slide");

    // Whether graphs get the whole pose of the clip, or how far it is from another one.
    m_additive = new QWidget;
    auto* additive = new QVBoxLayout(m_additive);
    additive->setContentsMargins(0, 10, 0, 0);
    additive->setSpacing(0);
    additive->addWidget(EdgeLine(false));
    additive->addSpacing(12);
    m_space = new Segment({ "Off", "Local", "Mesh" }, true);
    m_space->SetAvailable(0, true, "A graph gets the whole pose");
    m_space->SetAvailable(1, true, "A graph gets what the clip changes, with turns counted from the parent bone: breathing, a recoil");
    m_space->SetAvailable(2, true, "A graph gets what the clip changes, with turns counted from the character: an aim that points there whatever the body does");
    m_base = new PickButton(true);
    m_baseClip = new PickButton(true);
    m_frame = new NumberField("s", 0, 3600, 0.005, 3);
    m_frame->SetFewestDecimals(2);
    m_take = new IconButton("hit", "Take the moment that is shown", 28, 15);
    PanelRow(additive, "Additive", { m_space })->layout()->setAlignment(m_space, Qt::AlignLeft);
    m_baseRow = PanelRow(additive, "Base", { m_base });
    m_baseRow->setToolTip("What the clip is compared with: only the difference is added");
    m_baseClipRow = PanelRow(additive, "Clip", { m_baseClip });
    m_frameRow = PanelRow(additive, "Frame", { m_frame, m_take });
    column->addWidget(m_additive);
    connect(m_space, &Segment::Picked, this, [this](int index) {
        if (index == 0) { m_clip.SetAdditive(Json::object()); return; }
        ChangeAdditive("space", Spaces[index].toStdString());
    });
    connect(m_base, &QAbstractButton::clicked, this, [this] {
        QList<ListEntry> entries;
        for (const auto& [name, label] : Bases) entries.push_back({ label, QString(), [this, name = name] { ChangeAdditive("base", name); } });
        ListPopup::Open(m_base, entries, false, m_base->width(), ListPopup::Side::Below, false, m_base->text());
    });
    connect(m_baseClip, &QAbstractButton::clicked, this, [this] {
        QList<ListEntry> entries;
        for (const Workspace::Clip& clip : m_workspace.Clips())
            if (clip.name != m_clip.Name()) entries.push_back({ clip.name, QString::number(clip.length, 'f', 2), [this, name = clip.name] { ChangeAdditive("clip", name.toStdString()); } });
        ListPopup::Open(m_baseClip, entries, true, 280, ListPopup::Side::Below, true, m_baseClip->text());
    });
    connect(m_frame, &NumberField::Edited, this, [this](double value, const QString& gesture) { ChangeAdditive("time", value, gesture); });
    connect(m_take, &QAbstractButton::clicked, this, [this] { ChangeAdditive("time", qRound(m_workspace.Time() * 1000.0) / 1000.0); });
    column->addStretch();

    connect(m_title, &QAbstractButton::clicked, this, [this] { Rename(m_title->mapToGlobal(QPoint(-8, m_title->height()))); });
    connect(&m_clip, &ClipEdit::Changed, this, &ClipPanel::Refresh);
    Refresh();
}

void ClipPanel::Change(const char* key, const Json& value, const QString& gesture)
{
    if (const auto item = m_clip.One()) m_clip.Set(*item, { { key, value } }, gesture);
}

void ClipPanel::ChangeAdditive(const char* key, const Json& value, const QString& gesture)
{
    Json additive = m_clip.Additive();
    if (!additive.contains("space")) additive = { { "space", "Local" }, { "base", "OwnFrame" }, { "time", 0.0 } };
    additive[key] = value;

    // Only what counts for this base is written.
    const QString base = Text(additive, "base");
    if (!base.startsWith("Other")) additive.erase("clip");
    if (!base.endsWith("Frame")) additive.erase("time");
    else if (!additive.contains("time")) additive["time"] = 0.0;
    if (const double length = LengthOf(base == "OtherFrame" ? Text(additive, "clip") : m_clip.Name()); additive.contains("time") && length > 0.0) additive["time"] = qMin(Number(additive, "time"), length);
    m_clip.SetAdditive(additive, gesture);
}

double ClipPanel::LengthOf(const QString& name) const
{
    for (const Workspace::Clip& clip : m_workspace.Clips()) if (clip.name == name) return clip.length;
    return 0.0;
}

void ClipPanel::Rename(const QPoint& at)
{
    const auto item = m_clip.One();
    if (!item || item->kind == ClipEdit::Kind::Contact) return;
    m_timeline.AskName("Name", item->kind, m_title->text(), at, [this, item](const QString& name) {
        if (item->kind == ClipEdit::Kind::Key) m_clip.RenameCurve(item->curve, name);
        else m_clip.Set(*item, { { item->kind == ClipEdit::Kind::Event ? "eventName" : "name", name.toStdString() } });
    });
}

void ClipPanel::Refresh()
{
    using Kind = ClipEdit::Kind;
    const Json data = m_clip.Data();
    const auto one = m_clip.One();
    const Json* item = one ? ClipEdit::Find(data, *one) : nullptr;
    const bool none = m_clip.Selected().isEmpty() && !m_clip.Name().isEmpty() && m_workspace.IsShown();
    const bool event = item && one->kind == Kind::Event, range = item && one->kind == Kind::Range;
    const bool contact = item && one->kind == Kind::Contact, key = item && one->kind == Kind::Key;

    QString title = none ? m_clip.Name() : QString();
    if (event) title = Text(*item, "eventName");
    if (range) title = Text(*item, "name");
    if (contact) title = ClipEdit::FootName(Text(*item, "foot"), m_clip.Feet());
    if (key) title = Text(ClipEdit::Curves(data)[size_t(one->curve)], "name");
    if (m_clip.Selected().size() > 1) title = QString("%1 selected").arg(m_clip.Selected().size());
    m_title->SetText(title);
    m_title->setAttribute(Qt::WA_TransparentForMouseEvents, !(event || range || key));
    m_title->setToolTip(event || range || key ? "Rename (F2)" : QString());

    m_timeRow->setVisible(event || key);
    m_startRow->setVisible(range || contact);
    m_endRow->setVisible(range || contact);
    m_valueRow->setVisible(key);
    m_shapeRow->setVisible(key);
    m_dataRow->setVisible(event || range);
    m_fold->setVisible(event || range);
    m_advanced->setVisible((event || range) && m_fold->isChecked());
    m_lengthRow->setVisible(none);
    m_speedRow->setVisible(none && m_clip.FootSpeed() > 0.05);
    m_length->setText(QString("%1 s").arg(m_clip.Length(), 0, 'f', 2));
    m_speed->setText(QString("%1 m/s").arg(m_clip.FootSpeed(), 0, 'f', 1));

    m_additive->setVisible(none);
    if (none)
    {
        const Json additive = m_clip.Additive();
        const QString base = Text(additive, "base"), other = Text(additive, "clip");
        const bool on = !Text(additive, "space").isEmpty(), frame = base.endsWith("Frame");
        m_space->SetCurrent(on ? qMax(0, int(Spaces.indexOf(Text(additive, "space")))) : 0);
        m_baseRow->setVisible(on);
        m_baseClipRow->setVisible(on && base.startsWith("Other"));
        m_frameRow->setVisible(on && frame);
        m_take->setVisible(base == "OwnFrame");
        for (const auto& [name, label] : Bases) if (base == name) m_base->SetText(label);
        const bool there = LengthOf(other) > 0.0;
        m_baseClip->SetText(other.isEmpty() ? "None" : other);
        m_baseClip->SetInk(there ? QColor() : other.isEmpty() ? Theme::Faint : Theme::Bad);
        m_frame->SetBounds(0.0, base == "OtherFrame" ? (there ? LengthOf(other) : 3600.0) : m_clip.Length());
        m_frame->SetValue(Number(additive, "time"));
    }

    if (event || key)
    {
        m_time->SetBounds(0.0, m_clip.Length());
        m_time->SetValue(Number(*item, "time"));
        m_time->SetMistake(Number(*item, "time") > m_clip.Length() + 0.001 ? "After the end of the clip" : QString());
    }
    if (range || contact)
    {
        // A contact may go over the end of the clip: then its end is before its start.
        const double start = Number(*item, "start"), end = Number(*item, "end");
        const bool over = end < start;
        m_start->SetBounds(over ? end + 0.01 : 0.0, over ? m_clip.Length() : end - 0.01);
        m_end->SetBounds(over ? 0.0 : start + 0.01, over ? start - 0.01 : m_clip.Length());
        m_start->SetValue(start);
        m_end->SetValue(end);
    }
    if (key)
    {
        m_value->SetValue(Number(*item, "value"));
        m_shape->SetCurrent(qMax(0, int(Shapes.indexOf(Text(*item, "mode")))));
    }
    if (event || range)
    {
        m_data[0]->SetValue(Text(*item, "userData1"));
        m_data[1]->SetValue(Text(*item, "userData2"));
        m_data[2]->SetValue(Text(*item, "userData3"));
    }
}
