#include "BodyScreen.h"

#include "BodyPanel.h"
#include "ModelView.h"
#include "Theme.h"
#include "Widgets.h"
#include "Workspace.h"

#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QShortcut>
#include <QVBoxLayout>

namespace
{
    struct ToolInfo { QString name, tip; };
    const QList<ToolInfo> EditTools = { { "size", "Size (R)" }, { "move", "Move (W)" }, { "turn", "Turn (E)" }, { "limits", "Joint limits (T)" } };
    const QList<ToolInfo> TestTools = { { "grab", "Grab (W)" }, { "push", "Push (E)" }, { "shoot", "Shoot (R)" } };
    const QStringList Modes = { "animation", "limp", "following" };

    QString Capital(const QString& text) { return text.left(1).toUpper() + text.mid(1); }
}

BodyScreen::BodyScreen(Workspace& workspace, ModelView* view, QWidget* parent) : QWidget(parent), m_workspace(workspace), m_view(view)
{
    auto* across = new QHBoxLayout(this);
    across->setContentsMargins(0, 0, 0, 0);
    across->setSpacing(0);
    across->addWidget(MakeTools());
    across->addWidget(EdgeLine(true));

    auto* down = new QVBoxLayout;
    down->setSpacing(0);
    across->addLayout(down, 1);

    m_upper = new QHBoxLayout;
    m_upper->setSpacing(0);
    m_upper->addWidget(EdgeLine(true));
    m_upper->addWidget(new BodyPanel(workspace));
    down->addLayout(m_upper, 1);
    down->addWidget(EdgeLine(false));
    down->addWidget(MakeBar());

    connect(m_view, &ModelView::MenuAsked, this, &BodyScreen::OpenMenu);
    connect(&workspace, &Workspace::Changed, this, &BodyScreen::Refresh);
    connect(&workspace, &Workspace::Ticked, this, &BodyScreen::RefreshTime);

    const auto key = [this](const QKeySequence& keys, auto run) { connect(new QShortcut(keys, this), &QShortcut::activated, this, run); };
    // Move, turn and size are where Unreal has them.
    key(Qt::Key_W, [this] { PickTool(m_workspace.IsTesting() ? 0 : 1); });
    key(Qt::Key_E, [this] { PickTool(m_workspace.IsTesting() ? 1 : 2); });
    key(Qt::Key_R, [this] { PickTool(m_workspace.IsTesting() ? 2 : 0); });
    key(Qt::Key_T, [this] { if (!m_workspace.IsTesting()) PickTool(3); });
    key(Qt::Key_Q, [this] { m_workspace.StartOver(); });
    key(Qt::Key_Space, [this] { m_workspace.SetPlaying(!m_workspace.IsPlaying()); });
    key(Qt::Key_Period, [this] { m_workspace.Step(); });
    key(Qt::Key_F, [this] { m_workspace.FrameSelected(); });
    key(Qt::Key_Escape, [this] { m_workspace.Select(QString()); });
    key(Qt::Key_M, [this] { m_workspace.SetBothSides(!m_workspace.BothSides()); });
    key(Qt::Key_H, [this] { m_workspace.SetBoxesShown(!m_workspace.BoxesShown()); });
    key(Qt::Key_Tab, [this] { TurnMode(1); });
    key(Qt::Key_Delete, [this] {
        if (!m_workspace.Selected().isEmpty() && !m_workspace.IsTesting())
            m_workspace.Change({ { "part", m_workspace.Selected().toStdString() }, { "do", "remove" } });
    });

    Refresh();
}

void BodyScreen::TakeView()
{
    m_upper->insertWidget(0, m_view, 1);
    m_view->show();
}

QWidget* BodyScreen::MakeTools()
{
    auto* strip = new QWidget;
    strip->setFixedWidth(51);
    auto* column = new QVBoxLayout(strip);
    column->setContentsMargins(6, 10, 6, 10);
    column->setSpacing(6);

    const auto add = [&](const QList<ToolInfo>& tools, QList<IconButton*>& buttons) {
        for (int i = 0; i < tools.size(); ++i)
        {
            auto* button = new IconButton(tools[i].name, tools[i].tip, 38, 22);
            button->setCheckable(true);
            const QString name = tools[i].name;
            connect(button, &QAbstractButton::clicked, this, [this, i] { PickTool(i); });
            connect(button, &IconButton::Menu, this, [this, name, button] { SetUpTool(name, button); });
            column->addWidget(button);
            buttons.push_back(button);
        }
    };
    add(EditTools, m_editTools);
    add(TestTools, m_testTools);
    column->addStretch();
    return strip;
}

QWidget* BodyScreen::MakeBar()
{
    auto* bar = new QWidget;
    bar->setFixedHeight(59);
    auto* line = new QGridLayout(bar);
    line->setContentsMargins(12, 0, 18, 0);
    line->setHorizontalSpacing(0);
    line->setColumnStretch(0, 1);
    line->setColumnStretch(2, 1);

    auto* left = new QHBoxLayout;
    left->setSpacing(0);
    m_play = new IconButton("play", "Play (Space)", 32);
    m_play->SetInk(Qt::white);
    m_clip = new PickButton(false);
    m_time = new SlideBar(180);
    m_seconds = new QLabel;
    m_seconds->setMinimumWidth(44);
    m_seconds->setStyleSheet("color:" + Theme::Muted.name());
    left->addWidget(m_play);
    left->addSpacing(10);
    left->addWidget(m_clip);
    left->addSpacing(16);
    left->addWidget(m_time);
    left->addSpacing(16);
    left->addWidget(m_seconds);
    left->addStretch();
    line->addLayout(left, 0, 0);

    m_mode = new Segment({ "Animation", "Limp", "Following", "Reactions" });
    m_mode->SetAvailable(3, false, "Not available yet");
    line->addWidget(m_mode, 0, 1);

    auto* right = new QHBoxLayout;
    right->setSpacing(0);
    m_strength = new SlideBar(110);
    m_strength->setToolTip("How strongly the body follows the clip");
    m_repeat = new IconButton("loop", "Do the last hit again and again", 32, 22);
    m_repeat->setCheckable(true);
    m_repeat->SetCheckedInk(Theme::Hit);
    m_place = new PickButton(false);
    right->addSpacing(20);
    right->addWidget(m_strength);
    right->addStretch();
    right->addWidget(m_repeat);
    right->addSpacing(18);
    right->addWidget(m_place);
    line->addLayout(right, 0, 2);

    connect(m_play, &QAbstractButton::clicked, this, [this] { m_workspace.SetPlaying(!m_workspace.IsPlaying()); });
    connect(m_play, &IconButton::Menu, this, [this] {
        QList<ListEntry> speeds;
        for (const double speed : { 0.1, 0.25, 0.5, 1.0 })
            speeds.push_back({ QString("%1x").arg(speed), QString(), [this, speed] { m_workspace.SetSpeed(speed); } });
        ListPopup::Open(m_play, speeds, false, 110, ListPopup::Side::Above, false, QString("%1x").arg(m_workspace.Speed()));
    });
    connect(m_clip, &QAbstractButton::clicked, this, &BodyScreen::PickClip);
    connect(m_place, &QAbstractButton::clicked, this, &BodyScreen::PickPlace);
    connect(m_time, &SlideBar::Moved, this, [this](double part) { m_workspace.SetTime(part * m_workspace.Length()); });
    connect(m_mode, &Segment::Picked, this, [this](int index) { m_workspace.SetMode(Modes[index]); });
    connect(m_strength, &SlideBar::Moved, this, [this](double part) { m_workspace.SetStrength(part); });
    connect(m_repeat, &QAbstractButton::clicked, this, [this](bool on) { m_workspace.SetRepeats(on); });
    return bar;
}

void BodyScreen::Refresh()
{
    const bool testing = m_workspace.IsTesting();
    const QString tool = m_workspace.Tool();
    for (int i = 0; i < m_editTools.size(); ++i)
    {
        m_editTools[i]->setVisible(!testing);
        m_editTools[i]->setChecked(EditTools[i].name == tool);
    }
    for (int i = 0; i < m_testTools.size(); ++i)
    {
        m_testTools[i]->setVisible(testing);
        m_testTools[i]->setChecked(TestTools[i].name == tool);
    }

    m_play->SetIcon(m_workspace.IsPlaying() ? "pause" : "play");
    m_play->setToolTip(m_workspace.IsPlaying() ? "Pause (Space)" : "Play (Space)");
    m_clip->SetText(m_workspace.ClipName().isEmpty() ? "Rest pose" : m_workspace.ClipName());
    m_mode->SetCurrent(Modes.indexOf(m_workspace.Mode()));
    m_strength->setVisible(m_workspace.Mode() == "following");
    m_strength->SetPart(m_workspace.Strength());
    m_repeat->setVisible(testing);
    m_repeat->setChecked(m_workspace.Repeats());
    m_place->SetText(Capital(m_workspace.Place()));

    for (QWidget* widget : { static_cast<QWidget*>(m_play), static_cast<QWidget*>(m_clip), static_cast<QWidget*>(m_mode), static_cast<QWidget*>(m_place) })
        widget->setEnabled(m_workspace.IsShown());

    RefreshTime();
}

void BodyScreen::RefreshTime()
{
    const bool clip = !m_workspace.ClipName().isEmpty();
    m_time->setVisible(clip);
    m_seconds->setVisible(clip);
    m_time->SetPart(m_workspace.Length() > 0.0 ? m_workspace.Time() / m_workspace.Length() : 0.0);
    m_seconds->setText(QString::number(m_workspace.Time(), 'f', 2));
}

void BodyScreen::PickTool(int index)
{
    m_workspace.SetTool((m_workspace.IsTesting() ? TestTools : EditTools)[index].name);
    Refresh();   // a click on the tool that is on would turn its button off
}

// How hard a push or a shot is.
void BodyScreen::SetUpTool(const QString& tool, QWidget* at)
{
    if (tool != "push" && tool != "shoot") return;

    auto* popup = new QFrame(this, Qt::Popup | Qt::FramelessWindowHint);
    popup->setAttribute(Qt::WA_DeleteOnClose);
    popup->setObjectName("setup");
    popup->setStyleSheet("#setup { background:#242426; border:1px solid #3c3c40; }");
    popup->setFixedWidth(190);
    auto* grid = new QGridLayout(popup);
    grid->setContentsMargins(12, 10, 12, 10);
    grid->setVerticalSpacing(8);

    const auto row = [&](int index, const QString& name, const QString& unit, double value, auto take) {
        auto* label = new QLabel(name);
        label->setStyleSheet("color:" + Theme::Muted.name());
        auto* field = new NumberField(unit, 0, 1000, 0.5, 1);
        field->SetValue(value);
        connect(field, &NumberField::Edited, this, take);
        grid->addWidget(label, index, 0);
        grid->addWidget(field, index, 1);
    };
    row(0, "Push", "Ns", m_workspace.HitImpulse(tool), [this, tool](double value) { m_workspace.SetHitImpulse(tool, value); });
    if (tool == "shoot") row(1, "Damage", QString(), m_workspace.ShotDamage(), [this](double value) { m_workspace.SetShotDamage(value); });
    popup->move(at->mapToGlobal(QPoint(at->width() + 8, 0)));
    popup->show();
}

void BodyScreen::PickClip()
{
    QList<ListEntry> entries;
    entries.push_back({ "Rest pose", QString(), [this] { m_workspace.SetClip(QString()); } });
    for (const Workspace::Clip& clip : m_workspace.Clips())
        entries.push_back({ clip.name, QString::number(clip.length, 'f', 2), [this, name = clip.name] { m_workspace.SetClip(name); } });
    ListPopup::Open(m_clip, entries, true, 300, ListPopup::Side::Above, false, m_clip->text());
}

void BodyScreen::PickPlace()
{
    QList<ListEntry> entries;
    for (const QString& place : m_workspace.Places())
        entries.push_back({ Capital(place), QString(), [this, place] { m_workspace.SetPlace(place); } });
    ListPopup::Open(m_place, entries, false, 150, ListPopup::Side::Above, true, m_place->text());
}

void BodyScreen::TurnMode(int by)
{
    m_workspace.SetMode(Modes[(Modes.indexOf(m_workspace.Mode()) + by + Modes.size()) % Modes.size()]);
}

void BodyScreen::OpenMenu(const QPoint& globalPoint)
{
    QMenu menu;
    const QString part = m_workspace.Selected();
    const bool editing = !m_workspace.IsTesting();
    const auto change = [this](const char* what) {
        m_workspace.Change({ { "part", m_workspace.Selected().toStdString() }, { "do", what } });
    };

    if (!part.isEmpty())
    {
        if (editing)
        {
            menu.addAction("Fit box to model", [change] { change("fit"); });
            menu.addAction("Fit limits to clips", [change] { change("limits"); })->setEnabled(!Text(*m_workspace.Part(part), "parentBone").isEmpty());
            menu.addAction("Remove\tDel", [change] { change("remove"); });
            menu.addSeparator();
        }
        menu.addAction("Show it near\tF", [this] { m_workspace.FrameSelected(); });
    }
    else menu.addAction("Show all of it\tF", [this] { m_workspace.FrameSelected(); });
    if (!editing) menu.addAction("Start over\tQ", [this] { m_workspace.StartOver(); });
    if (editing) menu.addAction(m_workspace.BoxesShown() ? "Hide boxes\tH" : "Show boxes\tH", [this] { m_workspace.SetBoxesShown(!m_workspace.BoxesShown()); });
    menu.exec(globalPoint);
}

void BodyScreen::CopyBodyFrom()
{
    QList<ListEntry> entries;
    for (const Workspace::Model& model : Workspace::FindModels())
    {
        if (!model.hasMeta || model.path == m_workspace.ModelPath()) continue;
        entries.push_back({ model.name, model.game, [this, path = model.path + ".skmm"] { m_workspace.Change({ { "do", "copy" }, { "from", path.toStdString() } }); } });
    }
    ListPopup::Open(m_view, entries, true, 360);
}

QList<ListEntry> BodyScreen::Commands()
{
    QList<ListEntry> all;
    if (!m_workspace.IsShown()) return all;

    // Without a word typed: what can be done, then the parts. The rest is found by typing.
    QList<ListEntry> parts;
    for (const QString& part : m_workspace.PartNames())
        parts.push_back({ part, "part", [this, part] { m_workspace.Select(part); } });
    for (const Workspace::Clip& clip : m_workspace.Clips())
        all.push_back({ clip.name, "clip", [this, name = clip.name] { m_workspace.SetClip(name); }, false, QString(), true });
    for (const QString& place : m_workspace.Places())
        all.push_back({ Capital(place), "place", [this, place] { m_workspace.SetPlace(place); }, false, QString(), true });

    if (!m_workspace.IsTesting())
    {
        const auto change = [this](const Json& what) { return [this, what] { m_workspace.Change(what); }; };
        const QString part = m_workspace.Selected();
        if (!part.isEmpty())
            all.push_back({ "Fit box to model", part, change({ { "part", part.toStdString() }, { "do", "fit" } }) });
        all.push_back({ "Fit all limits to clips", "body", change({ { "do", "limitsAll" } }) });
        all.push_back({ "Build body from model", "body", change({ { "do", "build" }, { "weight", qMax(1.0, m_workspace.TotalWeight() > 0 ? m_workspace.TotalWeight() : 75.0) } }) });
        all.push_back({ "Copy body from another model", "body", [this] { CopyBodyFrom(); } });
        for (const QString& bone : m_workspace.Bones())
            if (m_workspace.Part(bone) == nullptr)
                all.push_back({ "Add part on " + bone, "body", change({ { "part", bone.toStdString() }, { "do", "add" } }), false, QString(), true });
    }
    else all.push_back({ "Start over", "test", [this] { m_workspace.StartOver(); } });
    all.push_back({ "One frame on", ".", [this] { m_workspace.Step(); } });
    all.push_back({ "Rest pose", "clip", [this] { m_workspace.SetClip(QString()); } });
    return all + parts;
}
