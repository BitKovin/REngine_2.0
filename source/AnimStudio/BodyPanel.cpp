#include "BodyPanel.h"

#include "ListPopup.h"
#include "Theme.h"
#include "Widgets.h"
#include "Workspace.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QScrollArea>
#include <QVBoxLayout>

namespace
{
    const QStringList JointNames = { "Ball", "Hinge", "Stiff" };

    void Colour(QLabel* label, const QColor& color)
    {
        const QString style = "color:" + color.name();
        if (label->styleSheet() != style) label->setStyleSheet(style);
    }

    QVBoxLayout* Column(QWidget* widget)
    {
        auto* column = new QVBoxLayout(widget);
        column->setContentsMargins(0, 0, 0, 0);
        column->setSpacing(0);
        return column;
    }

    // The yellow ring of a hit, as the picture has it.
    class HitRing : public QWidget
    {
    public:
        HitRing() { setFixedSize(18, 18); }

    protected:
        void paintEvent(QPaintEvent*) override
        {
            QPainter p(this);
            Theme::DrawIcon(p, "hit", rect(), Theme::Hit);
        }
    };
}

BodyPanel::BodyPanel(Workspace& workspace, QWidget* parent) : QWidget(parent), m_workspace(workspace)
{
    setFixedWidth(320);

    auto* outer = Column(this);
    outer->setContentsMargins(1, 0, 0, 0);
    auto* scroll = new QScrollArea;
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    outer->addWidget(scroll);

    auto* body = new QWidget;
    scroll->setWidget(body);
    auto* column = Column(body);
    column->setContentsMargins(18, 14, 18, 18);

    // --- the name, and what goes for the whole part
    auto* head = new QHBoxLayout;
    head->setSpacing(6);
    m_title = new QLabel;
    QFont strong = font();
    strong.setPixelSize(16);
    strong.setWeight(QFont::DemiBold);
    m_title->setFont(strong);
    m_trouble = new IconButton("warn", QString(), 24, 15);
    m_trouble->SetInk(Theme::Bad);
    m_mirror = new IconButton("mirror", "Change both sides (M)", 32, 22);
    m_mirror->setCheckable(true);
    m_mirror->SetCheckedInk(Theme::Accent);
    m_when = new Segment({ "Before", "Now" }, true);
    head->addWidget(m_title);
    head->addWidget(m_trouble);
    head->addStretch();
    head->addWidget(m_mirror);
    head->addWidget(m_when);
    auto* headRow = new QWidget;
    headRow->setFixedHeight(32);
    headRow->setLayout(head);
    head->setContentsMargins(0, 0, 0, 0);
    column->addWidget(headRow);
    column->addSpacing(12);

    connect(m_mirror, &QAbstractButton::clicked, this, [this](bool on) { m_workspace.SetBothSides(on); });
    connect(m_when, &Segment::Picked, this, [this](int index) { m_workspace.ShowBefore(index == 0); });

    // --- the last hit
    m_hitRow = new QWidget;
    auto* hit = new QHBoxLayout(m_hitRow);
    hit->setContentsMargins(0, 0, 0, 14);
    hit->setSpacing(10);
    hit->addWidget(new HitRing);
    m_hitText = new QLabel;
    hit->addWidget(m_hitText);
    hit->addStretch();
    column->addWidget(m_hitRow);

    // --- one part
    m_part = new QWidget;
    auto* part = Column(m_part);
    column->addWidget(m_part);

    m_jointGroup = new QWidget;
    auto* joint = Column(m_jointGroup);
    part->addWidget(m_jointGroup);

    m_joint = new PickButton(true);
    connect(m_joint, &QAbstractButton::clicked, this, &BodyPanel::PickJoint);
    PanelRow(joint, "Joint", { m_joint });

    const auto degrees = [](double low, double high) {
        auto* field = new NumberField(QString(), low, high, 0.5, 1);
        field->SetSuffix(QString(QChar(0x00b0)));
        return field;
    };
    const auto bar = [](QVBoxLayout* into, double low, double high) {
        auto* line = new QHBoxLayout;
        line->setContentsMargins(PanelLabel, 6, 0, 16);
        auto* made = new LimitBar(low, high);
        line->addWidget(made);
        into->addLayout(line);
        return made;
    };

    QLabel* label = nullptr;
    m_swingRow = new QWidget;
    auto* swing = Column(m_swingRow);
    joint->addWidget(m_swingRow);
    NumberField* swingField = degrees(0, 180);
    PanelRow(swing, "Swing", { swingField }, &label, 0);
    Bind(swingField, label, "twistParameters", "z");
    m_swingBar = bar(swing, 0, 180);

    NumberField* twistLow = degrees(-180, 0);
    NumberField* twistHigh = degrees(0, 180);
    PanelRow(joint, "Twist", { twistLow, twistHigh }, &m_twistLabel, 0);
    Bind(twistLow, m_twistLabel, "twistParameters", "x");
    Bind(twistHigh, m_twistLabel, "twistParameters", "y");
    m_twistBar = bar(joint, -180, 180);

    auto* fit = new PickButton(true);
    fit->SetIcon("fit");
    fit->SetText("Fit to clips");
    fit->setToolTip("Sets the limits as wide as the clips need them");
    connect(fit, &QAbstractButton::clicked, this, [this] {
        m_workspace.Change({ { "part", m_workspace.Selected().toStdString() }, { "do", "limits" } });
    });
    m_fitRow = PanelRow(joint, QString(), { fit });
    Rule(joint, 6, 18);

    m_weight = new NumberField("kg", 0.1, 5000, 0.1, 2);
    PanelRow(part, "Weight", { m_weight }, &m_weightLabel);
    Bind(m_weight, m_weightLabel, "mass");
    auto* damage = new NumberField("x", 0, 100, 0.02, 2);
    damage->SetFewestDecimals(1);
    PanelRow(part, "Damage", { damage }, &label);
    Bind(damage, label, "damageMultiplier");

    m_fold = new FoldButton;
    part->addSpacing(8);
    part->addWidget(m_fold);
    m_advanced = new QWidget;
    m_advanced->hide();
    part->addWidget(m_advanced);
    connect(m_fold, &QAbstractButton::toggled, m_advanced, &QWidget::setVisible);

    auto* advanced = Column(m_advanced);
    advanced->setContentsMargins(0, 8, 0, 0);
    const auto three = [&](const QString& name, const QString& key, double low, double high, double perPixel, int decimals, double scale) {
        QList<QWidget*> fields;
        QList<NumberField*> numbers;
        for (int i = 0; i < 3; ++i)
        {
            numbers.push_back(new NumberField(QString(), low, high, perPixel, decimals));
            fields.push_back(numbers.last());
        }
        QLabel* made = nullptr;
        QWidget* row = PanelRow(advanced, name, fields, &made);
        for (int i = 0; i < 3; ++i) Bind(numbers[i], made, key, QStringList{ "x", "y", "z" }[i], scale);
        return row;
    };

    m_hingeSwingRow = new QWidget;
    auto* hingeSwing = Column(m_hingeSwingRow);
    advanced->addWidget(m_hingeSwingRow);
    NumberField* play = degrees(0, 180);
    PanelRow(hingeSwing, "Swing", { play }, &label);
    Bind(play, label, "twistParameters", "z");

    m_parent = new PickButton(true);
    connect(m_parent, &QAbstractButton::clicked, this, &BodyPanel::PickParent);
    m_parentRow = PanelRow(advanced, "Hangs on", { m_parent });
    three("Size", "size", 10, 1000, 0.1, 1, 100)->setToolTip("Centimetres");
    three("Position", "position", -1000, 1000, 0.1, 1, 100)->setToolTip("Centimetres from the bone");
    three("Rotation", "rotation", -360, 360, 0.5, 1, 1)->setToolTip("Degrees");
    m_axesRow = three("Joint axes", "constraintRotation", -360, 360, 0.5, 1, 1);
    m_axesRow->setToolTip("Degrees. Sets which way the joint bends and twists");

    // --- the body
    m_whole = new QWidget;
    auto* whole = Column(m_whole);
    column->addWidget(m_whole);
    m_total = new NumberField("kg", 1, 5000, 0.5, 1);
    PanelRow(whole, "Weight", { m_total });
    m_build = new PickButton(true);
    m_build->SetIcon("body");
    m_build->SetText("Build from model");
    m_build->setToolTip("Makes the boxes, the joints and the weights from the model");
    PanelRow(whole, QString(), { m_build });
    connect(m_build, &QAbstractButton::clicked, this, [this] {
        m_workspace.Change({ { "do", "build" }, { "weight", m_total->Value() } });
    });
    connect(m_total, &NumberField::Edited, this, [this](double value, const QString& gesture) {
        if (!m_workspace.PartNames().isEmpty()) m_workspace.Change({ { "do", "weight" }, { "weight", value } }, gesture);
    });

    column->addStretch();

    connect(&m_workspace, &Workspace::Changed, this, &BodyPanel::Refresh);
    Refresh();
}

QWidget* BodyPanel::Rule(QVBoxLayout* into, int above, int below)
{
    auto* line = new QWidget;
    line->setFixedHeight(1);
    line->setAutoFillBackground(true);
    QPalette palette = line->palette();
    palette.setColor(QPalette::Window, Theme::Field);
    line->setPalette(palette);
    into->addSpacing(above);
    into->addWidget(line);
    into->addSpacing(below);
    return line;
}

void BodyPanel::Bind(NumberField* field, QLabel* label, const QString& key, const QString& axis, double scale)
{
    m_bound.push_back({ field, key, axis, scale, label });
    const Bound bound = m_bound.last();

    const auto send = [this, bound](double value, const QString& gesture) {
        const std::string name = bound.key.toStdString();
        const Json changed = bound.axis.isEmpty() ? Json(value) : Json{ { bound.axis.toStdString(), value } };
        m_workspace.Change({ { "part", m_workspace.Selected().toStdString() }, { "set", { { name, changed } } } }, gesture);
    };
    connect(field, &NumberField::Edited, this, [bound, send](double value, const QString& gesture) { send(value / bound.scale, gesture); });
    connect(field, &NumberField::Reset, this, [this, bound, send] {
        if (const Json* before = m_workspace.PartBefore(m_workspace.Selected())) send(ValueOf(*before, bound) / bound.scale, QString());
    });
}

double BodyPanel::ValueOf(const Json& part, const Bound& bound) const
{
    const std::string key = bound.key.toStdString();
    if (bound.axis.isEmpty()) return Number(part, key.c_str(), key == "damageMultiplier" ? 1.0 : 5.0) * bound.scale;
    const auto found = part.find(key);
    return (found == part.end() ? 0.0 : Number(*found, bound.axis.toStdString().c_str())) * bound.scale;
}

void BodyPanel::Refresh()
{
    const bool testing = m_workspace.IsTesting();
    const Json* part = m_workspace.IsShown() ? m_workspace.Part(m_workspace.Selected()) : nullptr;
    const bool before = m_workspace.ShowsBefore();

    m_part->setVisible(part != nullptr);
    m_whole->setVisible(part == nullptr && !testing && m_workspace.IsShown());
    m_mirror->setVisible(part != nullptr && !testing && m_workspace.HasOtherSide(m_workspace.Selected()));
    m_mirror->setChecked(m_workspace.BothSides());
    m_when->setVisible(testing && (m_workspace.ChangedInTest() || before));
    m_when->SetCurrent(before ? 0 : 1);
    m_part->setEnabled(!before);

    const Json& hit = m_workspace.LastHit();
    const bool showHit = testing && part && hit.is_object() && Text(hit, "part") == m_workspace.Selected();
    m_hitRow->setVisible(showHit);
    if (showHit)
    {
        const QString push = QString("%1 Ns").arg(QString::number(Number(hit, "impulse"), 'g', 4));
        const QString damage = QString("%1 damage").arg(QString::number(Number(hit, "damage"), 'g', 4));
        m_hitText->setText(Text(hit, "kind") == "shoot"
            ? QString("<span style='color:%1'>%2</span>&nbsp;&nbsp;<span style='color:%3'>%4</span>").arg(Theme::Hit.name(), damage, Theme::Muted.name(), push)
            : QString("<span style='color:%1'>%2</span>").arg(Theme::Hit.name(), push));
    }

    // The mistakes that no field shows are marked at the name.
    QStringList messages;
    for (const Workspace::Mistake& mistake : m_workspace.Mistakes())
        if (part && mistake.part == m_workspace.Selected() && mistake.kind != "heavier than parent" && mistake.kind != "clip beyond limit")
            messages.push_back(mistake.message);
    m_trouble->setVisible(!messages.isEmpty());
    m_trouble->setToolTip(messages.join('\n'));

    if (part) RefreshPart(*part);
    else
    {
        m_title->setText(m_workspace.IsShown() && !testing ? "Body" : QString());
        const bool empty = m_workspace.PartNames().isEmpty();
        if (!empty) m_total->SetValue(m_workspace.TotalWeight());
        else if (m_total->Value() < 1.0) m_total->SetValue(75.0);
    }
}

void BodyPanel::RefreshPart(const Json& part)
{
    const QString bone = m_workspace.Selected(), parent = Text(part, "parentBone");
    m_title->setText(m_title->fontMetrics().elidedText(bone, Qt::ElideMiddle, 170));
    m_title->setToolTip(m_title->text() == bone ? QString() : bone);

    const bool hasJoint = !parent.isEmpty();
    const QString joint = m_workspace.JointOf(bone);
    const bool hinge = joint == "hinge";
    m_jointGroup->setVisible(hasJoint);
    m_axesRow->setVisible(hasJoint);
    m_swingRow->setVisible(!hinge);
    m_hingeSwingRow->setVisible(hasJoint && hinge);
    m_fitRow->setVisible(!m_workspace.IsTesting());
    m_joint->SetText(joint.left(1).toUpper() + joint.mid(1));
    m_twistLabel->setText(hinge ? "Bend" : "Twist");
    m_parent->SetText(hasJoint ? parent : QString("Nothing"));

    const Json* before = m_workspace.IsTesting() && !m_workspace.ShowsBefore() ? m_workspace.PartBefore(bone) : nullptr;
    QHash<QLabel*, bool> changed;
    for (const Bound& bound : m_bound)
    {
        const double value = ValueOf(part, bound);
        bound.field->SetValue(value);
        const double was = before ? ValueOf(*before, bound) : value;
        const bool differs = qAbs(was - value) > 0.0001;
        bound.field->SetChanged(differs, QString("Was %1").arg(QString::number(was, 'g', 5)));
        changed[bound.label] = changed.value(bound.label) || differs;
    }
    for (auto it = changed.constBegin(); it != changed.constEnd(); ++it) Colour(it.key(), it.value() ? Theme::Text : Theme::Muted);

    const Json limits = part.value("twistParameters", Json::object());
    m_swingBar->SetLimits(0, Number(limits, "z"));
    m_twistBar->SetLimits(Number(limits, "x"), Number(limits, "y"));
    const Workspace::Range* range = m_workspace.RangeOf(bone);
    m_swingBar->SetUsed(range, 0, range ? range->swing : 0);
    m_twistBar->SetUsed(range, range ? range->twistLow : 0, range ? range->twistHigh : 0);
    m_swingBar->setToolTip(range ? QString("The clips need %1%2 (%3)").arg(qRound(range->swing)).arg(QChar(0x00b0)).arg(range->swingClip) : QString());
    m_twistBar->setToolTip(range ? QString("The clips need %1%3 to %2%3 (%4)").arg(qRound(range->twistLow)).arg(qRound(range->twistHigh)).arg(QChar(0x00b0)).arg(range->twistClip) : QString());

    QString heavy;
    for (const Workspace::Mistake& mistake : m_workspace.Mistakes())
        if (mistake.part == bone && mistake.kind == "heavier than parent") heavy = mistake.message;
    m_weight->SetMistake(heavy);
}

void BodyPanel::PickJoint()
{
    QList<ListEntry> entries;
    const QStringList about = { "shoulder, hip", "knee, elbow", "spine" };
    for (int i = 0; i < JointNames.size(); ++i)
        entries.push_back({ JointNames[i], about[i], [this, i] {
            const QString joint = JointNames[i].toLower();
            if (joint != m_workspace.JointOf(m_workspace.Selected()))
                m_workspace.Change({ { "part", m_workspace.Selected().toStdString() }, { "joint", joint.toStdString() } });
        } });
    ListPopup::Open(m_joint, entries, false, m_joint->width(), ListPopup::Side::Below, false, m_joint->text());
}

void BodyPanel::PickParent()
{
    // Not what hangs on it itself.
    const QString bone = m_workspace.Selected();
    const auto below = [this, &bone](QString part) {
        for (int i = 0; i < 100 && !part.isEmpty(); ++i)
        {
            if (part == bone) return true;
            const Json* data = m_workspace.Part(part);
            part = data ? Text(*data, "parentBone") : QString();
        }
        return false;
    };
    const auto hang = [this, bone](const QString& parent) {
        m_workspace.Change({ { "part", bone.toStdString() }, { "set", { { "parentBone", parent.toStdString() } } } });
    };

    QList<ListEntry> entries;
    entries.push_back({ "Nothing", QString(), [hang] { hang(QString()); } });
    for (const QString& part : m_workspace.PartNames())
        if (!below(part)) entries.push_back({ part, QString(), [hang, part] { hang(part); } });
    ListPopup::Open(m_parent, entries, entries.size() > 8, qMax(200, m_parent->width()), ListPopup::Side::Below, true, m_parent->text());
}
