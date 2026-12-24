#include "GraphPanel.h"

#include "GraphFields.h"
#include "GraphPaint.h"
#include "ListPopup.h"
#include "Theme.h"
#include "Workspace.h"

#include <QContextMenuEvent>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QPainter>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>

namespace
{
    constexpr int LabelWidth = 96;
    using Kind = GraphEdit::Item::Kind;

    // Few and short enough to stand beside each other in the panel.
    bool IsShort(const Json& entries)
    {
        size_t letters = 0;
        for (const Json& each : entries) letters += Text(each).size();
        return entries.size() <= 3 && letters <= 26;
    }

    // "StartOver" reads as "Start over".
    QString Spaced(const QString& entry)
    {
        QString text;
        for (int i = 0; i < entry.size(); ++i)
        {
            if (i > 0 && entry[i].isUpper() && !entry[i - 1].isUpper()) text += ' ' + QString(entry[i].toLower());
            else text += entry[i];
        }
        return text;
    }

    QString UnitOf(const Json& field) { const QString unit = Text(field, "unit"); return unit == "deg" ? QString(QChar(0x00b0)) : unit == "deg/s" ? QString(QChar(0x00b0)) + "/s" : unit; }

    // A widget with a painting of its own, and one with a menu.
    class Painted : public QWidget
    {
    public:
        explicit Painted(std::function<int(QPainter*, int)> draw) : m_draw(std::move(draw)) { setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed); }
        void Renew() { const int height = m_draw(nullptr, width()); if (height != this->height()) setFixedHeight(height); update(); }

    protected:
        void paintEvent(QPaintEvent*) override { QPainter p(this); p.setRenderHint(QPainter::Antialiasing); m_draw(&p, width()); }

    private:
        std::function<int(QPainter*, int)> m_draw;
    };

    // A place in the graph: what it is, and small where it is.
    class LinkRow : public QWidget
    {
    public:
        std::function<void()> run;
        LinkRow(const QString& text, const QString& detail, const QColor& ink = Theme::Text) : m_text(text), m_detail(detail), m_ink(ink) { setFixedHeight(26); setCursor(Qt::PointingHandCursor); setAttribute(Qt::WA_Hover); }

    protected:
        void paintEvent(QPaintEvent*) override
        {
            QPainter p(this);
            p.setRenderHint(QPainter::Antialiasing);
            if (underMouse()) { p.setPen(Qt::NoPen); p.setBrush(Theme::Field); p.drawRoundedRect(QRectF(rect()).adjusted(0, 1, 0, -1), 5, 5); }
            const QRect inside = rect().adjusted(8, 0, -8, 0);
            const int first = std::min(fontMetrics().horizontalAdvance(m_text), inside.width() * 3 / 5);
            p.setPen(m_ink);
            p.drawText(inside, Qt::AlignVCenter, fontMetrics().elidedText(m_text, Qt::ElideRight, first + 1));
            p.setPen(Theme::Faint);
            p.drawText(inside, Qt::AlignVCenter | Qt::AlignRight, fontMetrics().elidedText(m_detail, Qt::ElideRight, inside.width() - first - 12));
        }
        void mouseReleaseEvent(QMouseEvent* e) override { if (e->button() == Qt::LeftButton && rect().contains(e->pos()) && run) QTimer::singleShot(0, this, run); }

    private:
        QString m_text, m_detail;
        QColor m_ink;
    };

    // The colours of a comment.
    class Swatches : public QWidget
    {
    public:
        std::function<void(const QString&)> pick;
        QString now;
        Swatches() { setFixedHeight(28); setCursor(Qt::PointingHandCursor); }

    protected:
        void paintEvent(QPaintEvent*) override
        {
            QPainter p(this);
            p.setRenderHint(QPainter::Antialiasing);
            for (int i = 0; i < GraphPaint::CommentColors().size(); ++i)
            {
                const QString& name = GraphPaint::CommentColors()[i];
                p.setPen(name == now ? QPen(Qt::white, 2) : QPen(Qt::NoPen));
                p.setBrush(GraphPaint::OfComment(name));
                p.drawEllipse(QPointF(10 + i * 27, 14), 8.5, 8.5);
            }
        }
        void mousePressEvent(QMouseEvent* e) override
        {
            const int at = int(e->position().x() + 3) / 27;
            if (pick && at >= 0 && at < GraphPaint::CommentColors().size()) pick(GraphPaint::CommentColors()[at]);
        }
    };

    class RowWidget : public QWidget
    {
    public:
        std::function<void(const QPoint&)> menu;

    protected:
        void contextMenuEvent(QContextMenuEvent* e) override { if (menu) menu(e->globalPos()); }
    };

    class Heading : public QWidget
    {
    public:
        Heading(const QString& name, bool folded) : m_name(name), m_folded(folded) { setFixedHeight(28); setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed); }
        std::function<void(bool)> fold;

    protected:
        void paintEvent(QPaintEvent*) override
        {
            QPainter p(this);
            p.setRenderHint(QPainter::Antialiasing);
            const QColor quiet(0x77, 0x77, 0x7c);
            Theme::DrawIcon(p, m_folded ? "fold" : "down", QRectF(-1, 8, 13, 13), quiet);
            QFont strong = font();
            strong.setPixelSize(13);
            strong.setWeight(QFont::DemiBold);
            p.setFont(strong);
            p.setPen(QColor(0xc9, 0xc9, 0xce));
            p.drawText(QRect(17, 0, width(), height()), Qt::AlignVCenter, m_name);
        }
        void mousePressEvent(QMouseEvent*) override { m_folded = !m_folded; update(); if (fold) fold(m_folded); }

    private:
        QString m_name;
        bool m_folded;
    };

    QString Several(const QString& label, bool several) { return several ? label + " *" : label; }
}

// Of a change, when it is short enough to be read in a row.
QString GraphPanel::ValueOf(const GraphEdit::Own& own) const
{
    if (own.lost >= 0 || own.path.isEmpty()) return QString();
    const Json* object = m_graph.ObjectOf(own.view, own.item);
    const Json* value = object ? GraphEdit::At(*object, own.path) : nullptr;
    const QString written = value && !value->is_object() ? GraphPaint::Written(*value) : QString();
    return written.size() > 18 ? QString() : written;
}

GraphPanel::GraphPanel(GraphEdit& graph, QWidget* parent) : QWidget(parent), m_graph(graph)
{
    auto* column = new QVBoxLayout(this);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(0);
    auto* head = new QVBoxLayout;
    head->setContentsMargins(16, 10, 10, 6);
    BuildHead(head);
    column->addLayout(head);

    m_scroll = new QScrollArea;
    m_scroll->setWidgetResizable(true);
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_scroll->setStyleSheet("QScrollArea { background:transparent; }");
    m_scroll->viewport()->setAutoFillBackground(false);
    column->addWidget(m_scroll, 1);

    connect(&graph, &GraphEdit::Changed, this, &GraphPanel::Refresh);
    connect(&graph, &GraphEdit::Ticked, this, &GraphPanel::Tick);
}

void GraphPanel::BuildHead(QVBoxLayout* column)
{
    auto* line = new QHBoxLayout;
    line->setSpacing(8);
    m_name = new QLineEdit;
    QFont strong = font();
    strong.setPixelSize(16);
    strong.setWeight(QFont::DemiBold);
    m_name->setFont(strong);
    m_name->setFixedHeight(28);
    m_name->setFocusPolicy(Qt::ClickFocus);
    m_name->setStyleSheet(QString("QLineEdit { background:transparent; border:none; border-radius:5px; color:#fff; padding:0; } QLineEdit:focus { background:%1; padding:0 6px; }").arg(Theme::Field.name()));
    m_small = new QLabel;
    m_small->setStyleSheet("color:" + Theme::Faint.name());
    m_eye = new IconButton("eye", "Try without this node: its first pose goes through (M). The game does not know about it", 28, 18);
    m_eye->setCheckable(true);
    m_eye->SetCheckedInk(Theme::Limit);
    line->addWidget(m_name, 1);
    line->addWidget(m_small);
    line->addWidget(m_eye);
    column->addLayout(line);

    connect(m_name, &QLineEdit::returnPressed, m_name, [this] { m_name->clearFocus(); });
    connect(m_name, &QLineEdit::editingFinished, this, [this] { TakeTitle(m_name->text().trimmed()); });
    connect(m_eye, &QAbstractButton::clicked, this, [this](bool on) {
        for (const GraphEdit::Item& item : QList<GraphEdit::Item>(m_items)) m_graph.SetMuted(m_view, item.id, on);
    });
}

void GraphPanel::Rename()
{
    if (!m_canRename) return;
    m_name->setFocus();
    m_name->selectAll();
}

void GraphPanel::TakeTitle(const QString& text)
{
    if (!m_canRename || text == m_title) return;
    m_title = text;
    if (m_items.isEmpty())
    {
        if (m_view.IsMontage()) m_graph.RenameMontage(m_view.montage, text);
        else if (!m_view.function.isEmpty() && m_view.steps.isEmpty()) m_graph.RenameFunction(m_view.function, text);
        return;
    }
    const GraphEdit::Item item = m_items.first();
    if (item.kind == Kind::State) { m_graph.RenameState(m_view, item.id, text); return; }
    if (item.kind == Kind::Variable) { m_graph.RenameVariable(item.id, text); return; }
    if (m_view.IsMontage())
    {
        if (text.isEmpty()) { Refresh(); return; }
        const Json* montage = m_graph.MontageAt(m_view.montage);
        m_graph.Set(m_view, { item }, item.kind == Kind::Event ? "eventName" : "name", (item.kind == Kind::Section && montage ? MontageData::FreshName(*montage, text) : text).toStdString());
        return;
    }
    if (item.kind == Kind::Comment) { m_graph.Set(m_view, m_items, "text", text.toStdString()); return; }
    const Json* node = m_graph.ObjectOf(m_view, item);
    if (!node) return;
    if (Text(*node, "type") == "Function") { m_graph.RenameFunction(Text(*node, "function"), text); return; }
    if (Text(*node, "type") == "Input") { m_graph.RenameInput(m_view.function, Text(*node, "name"), text); return; }
    const Json* type = m_graph.TypeOf(Text(*node, "type"));
    m_graph.Set(m_view, m_items, "title", text.isEmpty() || (type && Text(*type, "title") == text) ? Json() : Json(text.toStdString()));
    Refresh();
}

const Json* GraphPanel::One() const { return m_items.isEmpty() ? nullptr : m_graph.ObjectOf(m_view, m_items.first()); }

// The node in the game, and for an arrow or a state where its fields are in it.
QString GraphPanel::EngineIdOfItem(QString* prefix) const
{
    if (m_items.isEmpty()) return QString();
    const GraphEdit::Item& item = m_items.first();
    if (prefix && item.kind == Kind::Variable) *prefix = QString("variables.%1.").arg(m_graph.NamesOf("variable").indexOf(item.id));
    if (m_view.IsMontage() && item.kind != Kind::Variable)
    {
        if (prefix && item.kind == Kind::Clip) *prefix = QString("clips.%1.").arg(item.index);
        if (prefix && item.kind == Kind::Section) *prefix = QString("sections.%1.").arg(item.index);
        return '@' + m_view.montage;
    }
    if (m_view.IsSpace() || item.kind == Kind::Variable || item.kind == Kind::Comment) return QString();
    if (item.kind == Kind::Node) return m_graph.EngineId(m_view, item.id);
    if (!m_view.IsMachine()) return QString();
    GraphEdit::View around = m_view;
    const QString id = around.steps.takeLast();
    if (prefix && item.kind == Kind::Arrow) *prefix = QString("arrows.%1.").arg(item.index);
    if (prefix && item.kind == Kind::State) *prefix = QString("states.%1.").arg(m_graph.NamesOf("state").indexOf(item.id));
    return m_graph.EngineId(around, id);
}

// ---------------------------------------------------------------------------------------------------------------------
// What there is to show

void GraphPanel::Refresh()
{
    if (!isVisible()) { m_signature.clear(); return; }
    Collect();

    QString signature = m_view.Key() + m_kind;
    for (const GraphEdit::Item& item : m_items) signature += QString("|%1 %2 %3").arg(int(item.kind)).arg(item.kind == Kind::State ? QString() : item.id).arg(item.index);
    for (const Row& row : m_rows) signature += '|' + row.path + ' ' + row.label + ':' + row.control;
    for (const Table& table : m_tables) signature += QString("|%1 %2").arg(table.path).arg(table.count);
    if (const Json* one = !m_items.isEmpty() && m_items.first().kind == Kind::Variable ? One() : nullptr)
        signature += '|' + Text(*one, "type") + Text(*one, "unit") + QString::fromStdString(one->value("entries", Json()).dump());
    if (const Json* one = m_items.size() == 1 && m_items.first().kind == Kind::Node ? One() : nullptr)
        if (const QString type = Text(*one, "type"); type == "Input" || type == "Function" || type == "Parent") signature += '|' + QString::fromStdString(m_graph.FieldsOf(m_view, m_items.first()).dump());
    if (m_kind == "Variable") for (const GraphEdit::Place& place : m_graph.Places(m_title)) signature += '|' + place.title + place.detail;
    if (const Json* space = m_view.IsSpace() ? m_graph.SpaceAt(m_view.space) : nullptr) signature += space->contains("y") ? "2" : "1";
    if (m_kind == "Graph" || m_kind == "Child graph")
    {
        signature += QString::fromStdString(m_graph.Root().value("ground", Json()).dump()) + m_graph.ParentPath() + m_graph.Children().join('|');
        for (const GraphEdit::Own& own : m_graph.Changes()) signature += '|' + own.view.Key() + own.item.id + own.title + own.detail + ValueOf(own);
        signature += QString::fromStdString(m_graph.Root().value("clipsFrom", Json()).dump()) + Text(m_graph.Root(), "skeleton");
        for (const Json& clip : m_graph.Clips()) signature += Text(clip, "from").isEmpty() ? QString() : ".";
        for (const GraphEdit::Mistake& mistake : m_graph.Mistakes()) if (mistake.field == "clipsFrom") signature += mistake.message;
    }
    signature += QString::number(m_graph.NodeTypes().size()) + (m_graph.IsRunning() ? "r" : "");

    if (!m_name->hasFocus()) { m_name->setText(m_title); m_name->setCursorPosition(0); }
    m_name->setReadOnly(!m_canRename);
    m_small->setText(m_kind);
    m_eye->setVisible(m_canMute);
    if (m_canMute) m_eye->setChecked(m_graph.IsMuted(m_view, m_items.first().id));

    if (signature != m_signature)
    {
        const bool same = m_signature.section('|', 0, 3) == signature.section('|', 0, 3);
        const int scrolled = same && m_scroll->widget() ? m_scroll->verticalScrollBar()->value() : 0;
        m_signature = signature;
        Build();
        if (scrolled) QTimer::singleShot(0, this, [this, scrolled] { m_scroll->verticalScrollBar()->setValue(scrolled); });
    }
    for (const Row& row : m_rows)
        if (const auto shown = m_shown.constFind(row.path); shown != m_shown.constEnd() && shown->show) shown->show(row);

    // The parts of the rule of an arrow are asked for all the time it is open.
    QString prefix;
    const QString id = EngineIdOfItem(&prefix);
    if (!m_items.isEmpty() && m_items.first().kind == Kind::Arrow) m_graph.Ask(id, prefix + "when");
    else m_graph.Ask(QString(), QString());
    Tick();
}

void GraphPanel::Tick()
{
    if (!isVisible()) return;
    if (m_now) static_cast<Painted*>(m_now)->Renew();
    if (m_parts) static_cast<Painted*>(m_parts)->Renew();
}

void GraphPanel::Collect()
{
    m_view = m_graph.Shown();
    m_items = m_graph.Selected();
    m_rows.clear();
    m_tables.clear();
    m_canRename = m_canMute = false;
    m_fixed = m_graph.IsFixed(m_view) || (m_graph.IsChild() && !m_items.isEmpty() && m_items.first().kind == Kind::Variable);
    m_kind.clear();
    m_title.clear();
    if (!m_graph.IsOpen()) return;

    // Nothing is selected: what is open. Inside of a state that is the state, inside of a machine the machine.
    if (m_items.isEmpty() || m_items.first().kind == Kind::Output)
    {
        m_items.clear();
        if (m_view.IsMontage()) { m_title = m_view.montage; m_kind = "Montage of " + m_graph.ModelOfMontage(m_title); m_canRename = true; }
        else if (m_view.IsSpace()) { m_items = {}; m_title = m_view.space; m_kind = "Blend space"; }
        else if (m_view.IsMachine()) m_items = { { Kind::Node, m_view.steps.takeLast() } };
        else if (!m_view.steps.isEmpty()) m_items = { { Kind::State, m_view.steps.takeLast() } };
        else if (!m_view.function.isEmpty()) { m_title = m_view.function; m_kind = m_graph.Overrides(m_view.function) ? "Overrides that of " + m_graph.ParentName() : QString("Function"); m_canRename = !m_graph.IsChild(); return; }
        else { m_title = m_graph.Name(); m_kind = m_graph.IsChild() ? "Child graph" : "Graph"; return; }
    }

    if (!m_items.isEmpty() && m_items.first().kind == Kind::Variable)
    {
        const Json* variable = One();
        if (!variable) return;
        m_title = m_items.first().id;
        m_kind = "Variable";
        m_canRename = !m_fixed;
        Add(m_graph.FieldsOf(m_view, m_items.first()), *variable, QString(), QString());
        return;
    }
    if (m_view.IsMontage())
    {
        const GraphEdit::Item item = m_items.isEmpty() ? GraphEdit::Item{ Kind::Output } : m_items.first();
        const Json* object = m_graph.ObjectOf(m_view, item);
        if (!object) return;
        if (m_items.size() > 1) m_title = QString("%1 selected").arg(m_items.size());
        else if (item.kind == Kind::Clip) { m_title = Text(*object, "clip"); m_kind = "Clip"; }
        else if (item.kind != Kind::Output)
        {
            m_title = Text(*object, item.kind == Kind::Event ? "eventName" : "name");
            m_kind = item.kind == Kind::Section ? "Section" : item.kind == Kind::Event ? "Event" : "Range";
            m_canRename = true;
        }
        if (std::any_of(m_items.begin(), m_items.end(), [&](const GraphEdit::Item& each) { return each.kind != item.kind; })) return;
        Add(m_graph.FieldsOf(m_view, item), *object, QString(), QString());
        return;
    }
    if (m_view.IsSpace())
    {
        const GraphEdit::Item item = m_items.isEmpty() ? GraphEdit::Item{ Kind::Output } : m_items.first();
        const Json* object = m_graph.ObjectOf(m_view, item);
        if (!object) return;
        if (item.kind == Kind::Point) { m_title = Text(*object, "clip"); m_kind = "Point"; }
        Add(m_graph.FieldsOf(m_view, item), *object, QString(), QString());
        return;
    }

    const Json* first = One();
    if (!first) return;
    const GraphEdit::Item& item = m_items.first();
    const QString type = Text(*first, "type");
    for (const GraphEdit::Item& each : m_items)
    {
        const Json* object = m_graph.ObjectOf(m_view, each);
        if (each.kind != item.kind || !object || Text(*object, "type") != type)
        {
            m_title = QString("%1 selected").arg(m_items.size());
            return;
        }
    }

    if (item.kind == Kind::Arrow)
    {
        QStringList from;
        for (const Json& name : first->value("from", Json::array())) from.push_back(Text(name) == "*" ? "Any" : Text(name));
        m_title = from.join(", ") + ' ' + QChar(0x2192) + ' ' + Text(*first, "to");
    }
    else if (item.kind == Kind::Comment) { m_title = Text(*first, "text"); m_kind = "Comment"; m_canRename = m_items.size() == 1; }
    else if (item.kind == Kind::State) { m_title = item.id; m_kind = "State"; m_canRename = m_items.size() == 1; }
    else
    {
        const Json* known = m_graph.TypeOf(type);
        const bool value = known && known->value("value", false);          // of a kind that has no name of its own
        m_title = m_graph.TitleOf(*first);
        const QString plain = type == "Parent" ? m_title : known ? Text(*known, "title") : type;
        if (plain != m_title) m_kind = plain;
        if (m_items.size() > 1) m_kind = QString("%1 selected").arg(m_items.size());
        m_canRename = m_items.size() == 1 && !value && type != "Parent" && !(type == "Input" && m_graph.Overrides(m_view.function));
        m_canMute = !m_graph.GivesValue(*first);
    }
    if (m_fixed) m_canRename = false;
    if (m_fixed && item.kind == Kind::Comment) return;
    Add(m_graph.FieldsOf(m_view, item), *first, QString(), QString());
}

void GraphPanel::Add(const Json& fields, const Json& object, const QString& path, const QString& group, int list, int entry)
{
    for (const Json& field : fields)
    {
        const QString name = Text(field, "name"), type = Text(field, "type"), place = path + name;
        if (Text(field, "kind") == "pose") continue;
        if (m_items.size() == 1 && m_items.first().kind == Kind::State && name == "name") continue;       // the title
        if (m_fixed && m_items.first().kind == Kind::Variable && name != "default") continue;              // the rest is the parent's
        if (m_fixed && m_items.first().kind == Kind::Arrow && (name == "from" || name == "to")) continue;

        // Rows that do not apply are not there.
        if (const auto only = field.find("showIf"); only != field.end())
        {
            const QString other = Text((*only)[0]);
            QString now;
            for (const Json& each : fields) if (Text(each, "name") == other) now = GraphPaint::Written(object.contains(other.toStdString()) ? object[other.toStdString()] : each.value("default", Json()));
            if (now != GraphPaint::Written((*only)[1])) continue;
        }

        const auto held = object.is_object() ? object.find(name.toStdString()) : object.end();
        const Json* value = object.is_object() && held != object.end() && !held->is_null() ? &*held : nullptr;
        const QString in = !group.isEmpty() ? group : Text(field, "group");

        if (type == "struct")
        {
            static const Json none = Json::object();
            Add(field["fields"], value ? *value : none, place + '.', in.isEmpty() ? Text(field, "label") : in, list, entry);
            continue;
        }
        if (type == "list")
        {
            const int count = value && value->is_array() ? int(value->size()) : 0;
            int others = 0;
            for (const Json& each : field["fields"]) others += Text(each, "kind") != "pose";
            const bool table = others <= 4 && std::none_of(field["fields"].begin(), field["fields"].end(), [](const Json& each) { return Text(each, "type") == "list"; });

            Table one{ place, Text(field, "label"), in.isEmpty() ? Text(field, "label") : in, &field, count, {}, GraphPaint::FirstNumber(fields) };
            if (table)
                for (const Json& each : field["fields"]) if (Text(each, "kind") != "pose") one.columns.push_back(&each);
            const int number = int(m_tables.size());
            m_tables.push_back(one);
            for (int i = 0; i < count; ++i)
            {
                const QString each = QString("%1.%2.").arg(place).arg(i);
                if (table) Add(field["fields"], (*value)[size_t(i)], each, one.group, number, i);
                else Add(field["fields"], (*value)[size_t(i)], each, count > 1 ? QString("%1 %2").arg(Text(field, "label")).arg(i + 1) : Text(field, "label"), -1, i);
            }
            continue;
        }

        Row row{ place, Text(field, "label"), Text(field, "doc"), UnitOf(field), in, QString(), type };
        if (path.isEmpty() && !m_view.IsFile())
        {
            // The inputs of a blend space are called like its axes.
            if (!m_graph.HasPin(object, name)) continue;
            if (const QString axis = m_graph.AxisOf(object, name); !axis.isEmpty()) row.label = axis;
            if (const QString unit = m_graph.AxisOf(object, name, "unit"); !unit.isEmpty()) row.unit = unit;
        }
        row.field = &field;
        row.value = value;
        row.pin = Text(field, "kind") == "pin" && !m_view.IsFile();
        row.own = m_fixed ? std::any_of(m_items.begin(), m_items.end(), [&](const GraphEdit::Item& item) { return m_graph.IsOwn(m_view, item, place); }) : value != nullptr;
        row.list = list;
        row.entry = entry;
        row.control = ControlOf(field, value, place);
        for (const GraphEdit::Item& item : m_items)
            if (const Json* object = m_graph.ObjectOf(m_view, item))
            {
                const Json* other = GraphEdit::At(*object, place);
                if ((other && !value) || (!other && value) || (other && value && *other != *value)) row.several = true;
            }
        if (row.pin && !m_items.isEmpty())
        {
            // Whether it is on the node: as the node says, unless it was turned round here.
            const Json* object = One();
            const Json turned = object ? object->value("pins", Json::array()) : Json::array();
            row.onNode = (!field.value("inPanel", false)) != (std::find(turned.begin(), turned.end(), Json(place.toStdString())) != turned.end());
        }
        m_rows.push_back(row);
    }
}

QString GraphPanel::ControlOf(const Json& field, const Json* value, const QString& path) const
{
    const QString type = Text(field, "type"), kind = Text(field, "kind");
    const bool pin = kind == "pin";
    if (value && value->is_object()) return "wired";
    if (type == "place" || type == "color" || type == "entries" || type == "next") return type;
    if (type == "range" || (kind == "setting" && (type == "vec2" || type == "vec3"))) return "numbers";
    if (kind == "pin" && (type == "vec2" || type == "vec3") && !m_written.contains(path) && (!value || value->is_array())) return "numbers";
    if (type == "bone") return "bone";
    if (type == "names") return "names";
    if (type == "variable" || type == "slot" || type == "cached pose") return "pick";
    if (type == "text") return "line";
    if (type == "name" && !field.contains("entries")) return ChoicesOf(path, type).isEmpty() ? "text" : "pick";
    if (kind == "rule" && type == "bool") return "line";

    const bool text = value && value->is_string();
    if (type == "clip" || type == "mask" || type == "blend space")
        return m_written.contains(path) || (text && !m_graph.NamesOf(type).contains(Text(*value))) ? "line" : type == "clip" ? "clip" : "pick";
    if (field.contains("entries")) return pin && text && m_written.contains(path) ? "line" : IsShort(field["entries"]) ? "segment" : "pick";
    if (m_written.contains(path) || text || type == "enum" || type == "any" || type == "vec2" || type == "vec3") return "line";
    if (type == "bool") return "switch";
    if (type == "float" || type == "int") return "number";
    return "line";
}

QStringList GraphPanel::ChoicesOf(const QString& path, const QString& type) const
{
    if (type == "variable" || type == "slot" || type == "cached pose" || type == "mask" || type == "blend space") return m_graph.NamesOf(type);
    const Json* object = One();
    const QString name = path.section('.', -1);
    if (!object || m_items.isEmpty()) return {};
    if (m_items.first().kind == Kind::Arrow && name == "to") return m_graph.NamesOf("state");
    if (Text(*object, "type") == "StateMachine" && name == "start")
    {
        QStringList names;
        for (const Json& state : object->value("states", Json::array())) names.push_back(Text(state, "name"));
        return names;
    }
    if (Text(*object, "type") == "BlendByEnum" && (name == "value" || name == "others") && path != "value")
    {
        QStringList names;
        if (const Json* variable = object->contains("value") ? m_graph.Known(GraphPaint::Written((*object)["value"])) : nullptr; variable && variable->contains("entries"))
            for (const Json& entry : (*variable)["entries"]) names.push_back(Text(entry));
        if (name == "others" && !names.isEmpty()) names.prepend(QString());
        return names;
    }
    return {};
}

void GraphPanel::Put(const QString& path, const Json& value, const QString& gesture)
{
    m_graph.Set(m_view, m_items.isEmpty() ? QList<GraphEdit::Item>{ { Kind::Output } } : m_items, path, value, gesture);
}

// ---------------------------------------------------------------------------------------------------------------------
// The rows

void GraphPanel::Build()
{
    m_shown.clear();
    m_now = m_parts = nullptr;
    if (QWidget* old = m_scroll->takeWidget()) old->deleteLater();
    auto* page = new QWidget;
    auto* column = new QVBoxLayout(page);
    column->setContentsMargins(16, 0, 8, 16);
    column->setSpacing(0);

    const bool root = m_graph.IsOpen() && m_items.isEmpty() && (m_kind == "Graph" || m_kind == "Child graph");
    if (root)
    {
        if (m_graph.IsChild()) { BuildParent(column); BuildChanges(column); }
        QVBoxLayout* body = BuildGroup(column, QString());
        const auto row = [&](const QString& label, const QString& tip, QWidget* control) {
            auto* line = new QHBoxLayout;
            line->setContentsMargins(0, 0, 18, 4);
            auto* name = new QLabel(label);
            name->setToolTip(tip);
            name->setFixedWidth(LabelWidth);
            name->setStyleSheet("color:" + Theme::Muted.name());
            line->addWidget(name);
            line->addWidget(control, 1);
            body->addLayout(line);
        };
        auto* masks = new PickButton(true);
        masks->SetText(Text(m_graph.Root(), "skeleton").isEmpty() ? "None" : Text(m_graph.Root(), "skeleton"));
        connect(masks, &QAbstractButton::clicked, this, [this, masks] {
            GraphFields::PickName(masks, QStringList{ QString() } + m_graph.SkeletonFiles(), masks->text(), [this](const QString& name) { m_graph.SetRoot("skeleton", name.isEmpty() ? Json() : Json(name.toStdString())); });
        });
        row("Masks", "The file with the masks of the skeleton", masks);
        auto* model = new QLabel(Text(m_graph.Root(), "model").section('/', -2));
        model->setToolTip(Text(m_graph.Root(), "model"));
        row("Made with", "The model it was made with. It runs on every model with the bones it names, and brings the clips of this one along", model);
        BuildClipSources(column);

        body = BuildGroup(column, "Preview ground");
        QStringList numbers{ QString() };
        for (const Json& variable : m_graph.Variables()) if (Text(variable, "type") == "float" || Text(variable, "type") == "int") numbers.push_back(Text(variable, "name"));
        for (const auto& [way, label] : { std::pair("forward", "Forward"), std::pair("right", "Right") })
        {
            const QString now = Text(Named(m_graph.Root(), "ground"), way);
            auto* pick = new PickButton(true);
            pick->SetText(now.isEmpty() ? "None" : now);
            connect(pick, &QAbstractButton::clicked, this, [this, pick, numbers, way = way, now] {
                GraphFields::PickName(pick, numbers, now.isEmpty() ? "None" : now, [this, way](const QString& name) {
                    Json next = m_graph.Root().value("ground", Json::object());
                    if (name.isEmpty()) next.erase(way); else next[way] = name.toStdString();
                    m_graph.SetRoot("ground", next.empty() ? Json() : next);
                });
            });
            row(label, "The ground of the preview goes by as fast as this variable says, in m/s. Only to look at: the game does not use it", pick);
        }
        BuildChildren(column);
    }

    // Groups in the order in which they come first, with their tables where they stand.
    QStringList groups;
    const auto note = [&groups](const QString& name) { if (!groups.contains(name)) groups.push_back(name); };
    for (const Row& row : m_rows) if (row.list < 0) note(row.group);
    for (const Table& table : m_tables) note(table.group);
    for (const QString& name : groups)
    {
        const Table* sections = nullptr;                    // "Layer": the heading of one that has no rows of its own yet
        const bool rows = std::any_of(m_rows.begin(), m_rows.end(), [&](const Row& row) { return row.group == name && row.list < 0; });
        std::function<void()> add;
        for (const Table& table : m_tables)
            if (table.group == name) { if (table.columns.isEmpty()) sections = &table; if (!IsFixed(table)) add = [this, table] { AddTo(table); }; }
        if (sections && !rows) continue;

        // One of several layers can be taken out with its heading.
        std::function<void()> out;
        for (const Row& row : m_rows)
            if (!m_fixed && row.group == name && row.list < 0 && row.entry >= 0) out = [this, path = row.path.section('.', 0, 1)] { Put(path, Json()); };

        QVBoxLayout* body = BuildGroup(column, name == m_kind ? QString() : name.isEmpty() ? m_title : name, rows ? nullptr : add);
        for (int i = 0; i < m_rows.size(); ++i)
            if (m_rows[i].group == name && m_rows[i].list < 0) BuildRow(body, i);
        for (int i = 0; i < m_tables.size(); ++i)
            if (m_tables[i].group == name && !m_tables[i].columns.isEmpty()) BuildTable(body, m_tables[i], i, rows);
        if (out)
        {
            auto* remove = new PickButton(false);
            remove->SetPlain(true);
            remove->SetInk(Theme::Faint);
            remove->SetText("Remove " + name.toLower());
            connect(remove, &QAbstractButton::clicked, this, [out] { out(); });
            body->addWidget(remove);
        }
    }
    for (const Table& table : m_tables)
        if (table.columns.isEmpty() && !IsFixed(table))
        {
            auto* more = new PickButton(false);
            more->SetPlain(true);
            more->SetInk(Theme::Muted);
            more->SetText("+  Add " + table.label.toLower());
            connect(more, &QAbstractButton::clicked, this, [this, table] { AddTo(table); });
            column->addSpacing(8);
            column->addWidget(more);
        }

    if (m_view.IsSpace() && m_items.isEmpty())
    {
        const Json* space = m_graph.SpaceAt(m_view.space);
        const bool two = space && space->contains("y");
        auto* axis = new PickButton(false);
        axis->SetPlain(true);
        axis->SetInk(Theme::Muted);
        axis->SetText(two ? "Remove vertical axis" : "+  Add vertical axis");
        connect(axis, &QAbstractButton::clicked, this, [this, two] { Put("y", two ? Json() : Json({ { "name", "Y" }, { "min", -1 }, { "max", 1 } })); });
        column->addSpacing(8);
        column->addWidget(axis, 0, Qt::AlignLeft);
    }
    if (m_kind == "Variable") BuildUses(column);
    BuildNow(column);
    column->addStretch(1);
    m_scroll->setWidget(page);
    page->show();
}

// A list of poses, or of layers with one: in a child graph it is as long as in the parent.
bool GraphPanel::IsFixed(const Table& table) const
{
    if (!m_fixed) return false;
    const Json& parts = (*table.field)["fields"];
    return table.columns.isEmpty() || std::any_of(parts.begin(), parts.end(), [](const Json& each) { return Text(each, "kind") == "pose"; });
}

void GraphPanel::BuildParent(QVBoxLayout* column)
{
    auto* line = new QHBoxLayout;
    line->setContentsMargins(0, 0, 0, 0);
    line->setSpacing(4);
    auto* name = new QLabel("Parent");
    name->setToolTip("Nodes and wires are those of the parent, except in functions that are overridden here");
    name->setFixedWidth(LabelWidth - 4);
    name->setStyleSheet("color:" + Theme::Muted.name());
    auto* pick = new PickButton(true);
    pick->SetText(m_graph.ParentName());
    pick->setToolTip(m_graph.ParentPath());
    connect(pick, &QAbstractButton::clicked, this, [this, pick] {
        QList<ListEntry> entries;
        for (const GraphEdit::File& file : GraphEdit::FindFiles())
        {
            // Not itself, nor one that comes from it.
            bool below = Workspace::GameOf(file.path) != Workspace::GameOf(m_graph.Path());
            QString at = file.path;
            for (int i = 0; i < 30 && !below && !at.isEmpty(); ++i, at = GraphEdit::ParentOf(at)) below = at.compare(m_graph.Path(), Qt::CaseInsensitive) == 0;
            if (!below) entries.push_back({ file.name, file.parent.isEmpty() ? QString() : "child of " + GraphEdit::NameOf(file.parent), [this, path = file.path] { m_graph.SetParent(path); }, false, file.path });
        }
        entries.push_back({ "None", "a graph of its own", [this] { m_graph.SetParent(QString()); } });
        ListPopup::Open(pick, entries, true, 300, ListPopup::Side::Below, true, m_graph.ParentName());
    });
    auto* open = new IconButton("forward", "Open the parent", 24, 15);
    connect(open, &QAbstractButton::clicked, this, [this] { emit GraphAsked(m_graph.ParentPath()); });
    line->addWidget(name);
    line->addWidget(pick, 1);
    line->addWidget(open);
    BuildGroup(column, QString())->addLayout(line);
}

// Everything that is another way than in the parent. A click goes there, the cross takes it back.
void GraphPanel::BuildChanges(QVBoxLayout* column)
{
    QVBoxLayout* body = BuildGroup(column, "Changes");
    if (m_graph.Changes().isEmpty())
    {
        auto* none = new QLabel("none yet");
        none->setFixedHeight(24);
        none->setStyleSheet("color:" + Theme::Faint.name());
        body->addWidget(none);
    }
    for (const GraphEdit::Own& own : m_graph.Changes())
    {
        auto* line = new QHBoxLayout;
        line->setContentsMargins(0, 0, 0, 0);
        line->setSpacing(4);
        const QString value = ValueOf(own);
        auto* row = new LinkRow(own.title, value.isEmpty() ? own.detail : own.detail + ' ' + value, own.lost >= 0 ? Theme::Bad : Theme::Text);
        row->setToolTip(own.lost >= 0 ? own.detail : QString());
        row->run = [this, own] {
            if (own.lost >= 0 || !own.root.isEmpty()) return;
            if (own.item.kind != Kind::Variable) m_graph.Show(own.view);
            if (!own.path.isEmpty()) m_graph.Go({ own.view, own.item, own.title, own.detail, QString() });
        };
        auto* back = new IconButton(own.lost >= 0 ? "cross" : "undo", own.lost >= 0 ? "Forget it" : "Back to that of " + m_graph.ParentName(), 22, 14);
        connect(back, &QAbstractButton::clicked, this, [this, own] { m_graph.Reset(own); });
        line->addWidget(row, 1);
        line->addWidget(back);
        body->addLayout(line);
    }
}

void GraphPanel::BuildChildren(QVBoxLayout* column)
{
    QVBoxLayout* body = BuildGroup(column, "Child graphs", [this] { emit ChildAsked(); });
    for (const QString& path : m_graph.Children())
    {
        auto* row = new LinkRow(GraphEdit::NameOf(path), QString());
        row->setToolTip(path);
        row->run = [this, path] { emit GraphAsked(path); };
        body->addWidget(row);
    }
}

// The other models whose clips can be used too.
void GraphPanel::BuildClipSources(QVBoxLayout* column)
{
    const Json from = m_graph.Root().value("clipsFrom", Json::array());
    const auto add = [this] {
        QList<ListEntry> entries;
        const Json now = m_graph.Root().value("clipsFrom", Json::array());
        for (const QString& model : m_graph.ModelFiles())
        {
            if (std::find(now.begin(), now.end(), Json(model.toStdString())) != now.end()) continue;
            ListEntry entry{ model.section('/', -1).section('.', 0, -2), model.section('/', -2, -2), [this, model] {
                Json next = m_graph.Root().value("clipsFrom", Json::array());
                next.push_back(model.toStdString());
                m_graph.SetRoot("clipsFrom", next);
            } };
            entry.words = model;
            entries.push_back(entry);
        }
        ListPopup::Open(m_scroll, entries, true, qMax(300, m_scroll->width() - 20), ListPopup::Side::Below, true)->MoveTo(QCursor::pos());
    };
    QVBoxLayout* body = BuildGroup(column, "Clips from other models", add);
    for (int i = 0; i < int(from.size()); ++i)
    {
        const QString model = Text(from[size_t(i)]);
        int count = 0;
        for (const Json& clip : m_graph.Clips()) count += Text(clip, "from") == model;
        QString wrong;
        for (const GraphEdit::Mistake& mistake : m_graph.Mistakes()) if (mistake.field == "clipsFrom" && mistake.message.contains('"' + model + '"')) wrong = mistake.message;

        auto* line = new QHBoxLayout;
        line->setContentsMargins(0, 0, 0, 2);
        auto* name = new QLabel(model.section('/', -1));
        name->setToolTip(wrong.isEmpty() ? model : wrong);
        name->setFixedHeight(28);
        if (!wrong.isEmpty()) name->setStyleSheet("color:" + Theme::Bad.name());
        auto* clips = new QLabel(wrong.isEmpty() ? QString("%1 clips").arg(count) : QString());
        clips->setStyleSheet("color:" + Theme::Faint.name());
        auto* remove = new IconButton("cross", "Without its clips", 18, 12);
        connect(remove, &QAbstractButton::clicked, this, [this, i] {
            Json next = m_graph.Root().value("clipsFrom", Json::array());
            if (i < int(next.size())) next.erase(size_t(i));
            m_graph.SetRoot("clipsFrom", next.empty() ? Json() : next);
        });
        line->addWidget(name, 1);
        line->addWidget(clips);
        line->addSpacing(6);
        line->addWidget(remove);
        body->addLayout(line);
    }
}

// Everything that reads the variable; a click goes there.
void GraphPanel::BuildUses(QVBoxLayout* column)
{
    const QList<GraphEdit::Place> places = m_graph.Places(m_title);
    if (places.isEmpty()) return;
    QVBoxLayout* body = BuildGroup(column, "Used in");
    for (const GraphEdit::Place& place : places)
    {
        auto* row = new LinkRow(place.title, place.detail);
        row->run = [this, place] { m_graph.Go(place); };
        body->addWidget(row);
    }
}

QVBoxLayout* GraphPanel::BuildGroup(QVBoxLayout* column, const QString& name, std::function<void()> add)
{
    auto* line = new QWidget;
    line->setFixedHeight(1);
    line->setStyleSheet("background:#29292b");
    column->addSpacing(5);
    column->addWidget(line);
    column->addSpacing(2);

    // The title says it already.
    if (name.isEmpty())
    {
        column->addSpacing(6);
        auto* body = new QVBoxLayout;
        body->setSpacing(0);
        column->addLayout(body);
        return body;
    }

    const QString key = "fold/" + name;
    const bool folded = QSettings().value(key, false).toBool();
    auto* heading = new Heading(name, folded);
    auto* row = new QHBoxLayout;
    row->setContentsMargins(0, 0, 0, 0);
    row->addWidget(heading, 1);
    if (add)
    {
        auto* plus = new IconButton("plus", "Add", 24, 15);
        connect(plus, &QAbstractButton::clicked, this, [add] { add(); });
        row->addWidget(plus);
    }
    column->addLayout(row);

    auto* inside = new QWidget;
    auto* body = new QVBoxLayout(inside);
    body->setContentsMargins(0, 0, 0, 0);
    body->setSpacing(0);
    column->addWidget(inside);
    if (folded) inside->hide();                             // never shown before it has a parent: it would be a window of its own
    heading->fold = [inside, key](bool on) { inside->setVisible(!on); QSettings().setValue(key, on); };
    return body;
}

void GraphPanel::BuildRow(QVBoxLayout* column, int index)
{
    const Row& row = m_rows[index];
    auto* widget = new RowWidget;
    widget->menu = [this, index](const QPoint& at) { Menu(index, at); };
    auto* line = new QHBoxLayout(widget);
    line->setContentsMargins(0, 0, 0, 4);
    line->setSpacing(0);

    auto* label = new QLabel(row.label);
    label->setToolTip(row.doc);
    label->setFixedWidth(LabelWidth);
    if (row.control == "entries") label->setFixedHeight(28);
    line->addWidget(label, 0, row.control == "entries" ? Qt::AlignTop : Qt::Alignment());

    QWidget* control = MakeControl(index);
    const bool small = row.control == "switch" || row.control == "segment";
    line->addWidget(control, small ? 0 : 1);
    if (small) line->addStretch(1);

    PinDot* dot = nullptr;
    if (row.pin && !m_fixed)
    {
        dot = new PinDot;
        line->addSpacing(4);
        line->addWidget(dot);
        connect(dot, &QAbstractButton::clicked, this, [this, path = row.path, dot] {
            Json turned = One() ? One()->value("pins", Json::array()) : Json::array();
            const auto found = std::find(turned.begin(), turned.end(), Json(path.toStdString()));
            if (found != turned.end()) turned.erase(found);
            else turned.push_back(path.toStdString());
            Put("pins", turned.empty() ? Json() : turned);
        });
    }
    else line->addSpacing(22);

    const auto show = m_shown[row.path].show;
    m_shown[row.path].show = [label, dot, show](const Row& now) {
        label->setText(Several(now.label, now.several));
        label->setStyleSheet(QString("color:%1").arg(now.own ? "#ffffff" : Theme::Muted.name()));
        const bool wired = now.control == "wired";
        if (dot) dot->SetPin(GraphPaint::Of(now.type), now.onNode || wired, wired);
        if (show) show(now);
    };
    column->addWidget(widget);

    if (row.type == "bool" && Text(*row.field, "kind") == "rule")
    {
        // "Why does it not switch?": every part of the rule with its value now.
        auto* parts = new Painted([this](QPainter* p, int width) {
            const Json list = m_graph.IsRunning() ? m_graph.NowAll().value("parts", Json::array()) : Json::array();
            int y = 0;
            for (const Json& part : list)
            {
                const Json& value = part.contains("value") ? part["value"] : Json();
                if (p)
                {
                    QFont code("Consolas");
                    code.setPixelSize(12);
                    p->setFont(code);
                    const QString now = GraphPaint::Written(value);
                    const int kept = p->fontMetrics().horizontalAdvance(now) + 10;
                    GraphPaint::DrawExpression(*p, QRectF(LabelWidth + 7, y, width - LabelWidth - 7 - 22 - kept, 20), Text(part, "text"), m_graph);
                    p->setPen(value.is_boolean() && !value.get<bool>() ? QColor(0xff, 0x7a, 0x6e) : GraphPaint::Live);
                    p->drawText(QRect(0, y, width - 26, 20), Qt::AlignVCenter | Qt::AlignRight, now);
                }
                y += 20;
            }
            return y ? y + 4 : 0;
        });
        m_parts = parts;
        column->addWidget(parts);
    }
}

// One among other rows has its name before it and the way to add to it below; one that is a group has both in its heading.
void GraphPanel::BuildTable(QVBoxLayout* column, const Table& table, int index, bool among)
{
    const auto adder = [&](const QString& text) {
        auto* more = new PickButton(false);
        more->SetPlain(true);
        more->SetInk(Theme::Faint);
        more->SetText(text);
        more->setFixedHeight(28);
        connect(more, &QAbstractButton::clicked, this, [this, table] { AddTo(table); });
        return more;
    };
    // A list of poses is named after the poses, the poses themselves are pins.
    const Json& parts = (*table.field)["fields"];
    const bool poses = std::any_of(parts.begin(), parts.end(), [](const Json& each) { return Text(each, "kind") == "pose"; }), fixed = IsFixed(table);
    if (fixed && table.count == 0) return;
    const QString first = (poses ? table.label : Text(*table.columns.first(), "label")).toLower();
    if (table.count == 0)
    {
        auto* line = new QHBoxLayout;
        line->setContentsMargins(0, 0, 0, 4);
        line->setSpacing(0);
        if (among)
        {
            auto* label = new QLabel(table.label);
            label->setToolTip(Text(*table.field, "doc"));
            label->setFixedWidth(LabelWidth);
            label->setStyleSheet("color:" + Theme::Muted.name());
            line->addWidget(label);
        }
        line->addWidget(adder("+  Add " + first));
        line->addStretch(1);
        column->addLayout(line);
        return;
    }

    auto* holder = new QWidget;
    auto* grid = new QGridLayout(holder);
    grid->setContentsMargins(0, 0, 0, 6);
    grid->setHorizontalSpacing(6);
    grid->setVerticalSpacing(4);
    // Which pose a row is of, unless its first column says it.
    const bool numbered = poses && Text(*table.columns.first(), "name") != "value";
    for (int i = 0; numbered && i < table.count; ++i)
    {
        auto* name = new QLabel(QString("%1 %2").arg(table.label).arg(i + table.from));
        name->setFixedWidth(LabelWidth - grid->horizontalSpacing());
        name->setStyleSheet("color:" + Theme::Muted.name());
        grid->addWidget(name, i + 1, 0);
    }
    const int before = numbered ? 1 : 0;
    int at = before;
    for (const Json* each : table.columns)
    {
        auto* head = new QLabel(Text(*each, "label"));
        head->setToolTip(Text(*each, "doc"));
        QFont small = head->font();
        small.setPixelSize(12);
        head->setFont(small);
        head->setStyleSheet("color:#77777c");
        grid->addWidget(head, 0, at);
        grid->setColumnStretch(at, at == before ? 1 : 0);
        ++at;
    }

    for (int i = 0; i < m_rows.size(); ++i)
    {
        if (m_rows[i].list != index) continue;
        int in = 0;
        for (int c = 0; c < table.columns.size(); ++c) if (Text(*table.columns[c], "name") == m_rows[i].path.section('.', -1)) in = c;
        QWidget* control = MakeControl(i);
        if (in > 0) control->setFixedWidth(table.columns.size() > 3 ? 56 : 84);
        control->setToolTip(m_rows[i].doc);
        grid->addWidget(control, m_rows[i].entry + 1, in + before);
    }
    for (int i = 0; i < table.count && !fixed; ++i)
    {
        auto* remove = new IconButton("cross", "Remove. Right click: more", 18, 12);
        const QString path = QString("%1.%2").arg(table.path).arg(i);
        connect(remove, &QAbstractButton::clicked, this, [this, path] { Put(path, Json()); });
        connect(remove, &IconButton::Menu, this, [this, table, i, path, remove] {
            QMenu menu;
            QAction* up = menu.addAction("Move up");
            QAction* down = menu.addAction("Move down");
            up->setEnabled(i > 0);
            down->setEnabled(i + 1 < table.count);
            const QAction* picked = menu.exec(remove->mapToGlobal(QPoint(0, remove->height())));
            if (picked == up) m_graph.Swap(table.path, i, i - 1);
            else if (picked == down) m_graph.Swap(table.path, i, i + 1);
        });
        grid->addWidget(remove, i + 1, int(table.columns.size()) + before);
    }
    if (among && !fixed) grid->addWidget(adder("+  Add " + first), table.count + 1, 0, Qt::AlignLeft);
    column->addWidget(holder);
}

void GraphPanel::AddTo(const Table& table)
{
    Json fresh = Json::object();
    const Json* object = One();
    const Json* list = object ? GraphEdit::At(*object, table.path) : nullptr;

    // Of an enum the first value that is not there yet.
    const QStringList choices = ChoicesOf(table.path + ".0.value", "name");
    if (!choices.isEmpty())
    {
        QStringList used;
        for (const Json& each : list ? *list : Json::array()) used.push_back(Text(each, "value"));
        for (const QString& each : choices) if (!used.contains(each)) { fresh["value"] = each.toStdString(); break; }
    }
    const int at = table.count;
    if (!table.columns.isEmpty() && Text(*table.columns.first(), "type") == "bone")
    {
        // A row begins with its bone.
        const std::string key = Text(*table.columns.first(), "name").toStdString();
        const int copied = at - 1;
        if (list && copied >= 0) for (const auto& [name, value] : (*list)[size_t(copied)].items()) if (name != key && name != "depth") fresh[name] = value;
        GraphFields::PickBone(m_scroll, m_graph, QString(), [this, table, at, fresh, key](const QString& bone) {
            Json entry = fresh;
            entry[key] = bone.toStdString();
            Put(QString("%1.%2").arg(table.path).arg(at), entry);
        });
        return;
    }
    Put(QString("%1.%2").arg(table.path).arg(at), fresh);
}

QWidget* GraphPanel::MakeControl(int index)
{
    const Row& row = m_rows[index];
    const QString path = row.path, type = row.type;
    const Json& field = *row.field;
    const Json start = field.value("default", Json());
    std::function<void(const Row&)>& show = m_shown[path].show;

    const auto mistake = [this](const QString& at) -> const GraphEdit::Mistake* {
        QString prefix;
        const QString id = EngineIdOfItem(&prefix);
        return id.isEmpty() && prefix.isEmpty() ? nullptr : m_graph.MistakeOf(id, prefix + at);
    };

    if (row.control == "number")
    {
        const bool whole = type == "int";
        const Json range = field.value("range", Json());
        const double low = range.is_array() ? range[0].get<double>() : -1.0e6, high = range.is_array() ? range[1].get<double>() : 1.0e6;
        const QString unit = row.unit;
        const bool angle = unit.startsWith(QChar(0x00b0));
        auto* number = new NumberField(row.list >= 0 ? QString() : unit, low, high, whole ? 0.1 : angle ? 0.5 : 0.01, whole ? 0 : 3);
        number->setFixedHeight(28);
        number->SetFewestDecimals(whole || angle ? 0 : 2);
        number->SetTakesText(row.pin || Text(field, "kind") == "rule");
        connect(number, &NumberField::Edited, this, [this, path, whole](double value, const QString& gesture) { Put(path, whole ? Json(int(std::lround(value))) : Json(value), gesture); });
        connect(number, &NumberField::Wrote, this, [this, path](const QString& text) { m_written.remove(path); Put(path, text.toStdString()); });
        show = [number, start, mistake, path](const Row& now) {
            const Json value = now.value ? *now.value : start.is_string() ? GraphFields::ReadTyped(Text(start)) : start;
            number->SetValue(value.is_number() ? value.get<double>() : 0.0);
            const GraphEdit::Mistake* wrong = mistake(path);
            number->SetMistake(wrong ? wrong->message : QString());
        };
        return number;
    }
    if (row.control == "line")
    {
        auto* line = new ExpressionLine(m_graph, type);
        line->SetStates(Text(field, "kind") == "rule");
        connect(line, &ExpressionLine::Edited, this, [this, path](const QString& text) { m_written.remove(path); Put(path, GraphFields::ReadTyped(text)); });
        connect(line, &ExpressionLine::Left, this, [this, path] { if (m_written.remove(path)) QTimer::singleShot(0, this, &GraphPanel::Refresh); });
        show = [line, start, mistake, path](const Row& now) {
            line->SetValue(now.value ? GraphPaint::Written(*now.value) : QString());
            line->setPlaceholderText(GraphPaint::Written(start));
            const GraphEdit::Mistake* wrong = mistake(path);
            line->SetMistake(wrong ? wrong->message : QString(), wrong ? wrong->from : 0, wrong ? wrong->length : 0);
        };
        if (m_written.contains(path)) QTimer::singleShot(0, line, [line] { line->setFocus(); line->selectAll(); });
        return line;
    }
    if (row.control == "next")
    {
        // What plays after a section: what follows it, another one, itself, or nothing.
        auto* pick = new PickButton(true);
        pick->setFixedHeight(28);
        const auto own = [this] { return One() ? Text(*One(), "name") : QString(); };
        const auto written = [this, own] {
            const Json* section = One();
            if (!section || !section->contains("next")) return QString("What follows");
            const QString next = Text(*section, "next");
            return next.isEmpty() ? QString("The end") : next == own() ? QString("Itself again") : next;
        };
        connect(pick, &QAbstractButton::clicked, this, [this, pick, own, written] {
            const Json* montage = m_graph.MontageAt(m_view.montage);
            if (!montage || m_items.isEmpty()) return;
            const int section = m_items.first().index;
            QList<ListEntry> entries{
                { "What follows", QString(), [this, section] { m_graph.SetNext(section, Json(Json::value_t::discarded)); } },
                { "Itself again", QString(), [this, section, own] { m_graph.SetNext(section, own().toStdString()); } },
                { "The end", QString(), [this, section] { m_graph.SetNext(section, Json()); } } };
            for (const MontageData::Section& each : MontageData::Sections(*montage, m_graph.MontageLength()))
                if (!each.name.isEmpty() && each.name != own()) entries.push_back({ each.name, QString(), [this, section, name = each.name] { m_graph.SetNext(section, name.toStdString()); }, false, {}, false, 0, "Sections" });
            ListPopup::Open(pick, entries, false, 220, ListPopup::Side::Below, true, written());
        });
        show = [pick, written](const Row&) { pick->SetText(written()); };
        return pick;
    }
    if (row.control == "switch")
    {
        auto* box = new QWidget;
        box->setFixedHeight(28);
        auto* in = new QHBoxLayout(box);
        in->setContentsMargins(0, 0, 0, 0);
        auto* on = new Switch;
        in->addWidget(on);
        connect(on, &QAbstractButton::clicked, this, [this, path](bool value) { Put(path, value); });
        show = [on, start](const Row& now) { const Json value = now.value ? *now.value : start; on->setChecked(value.is_boolean() && value.get<bool>()); on->update(); };
        return box;
    }
    if (row.control == "segment")
    {
        QStringList entries, names;
        for (const Json& each : field["entries"]) { entries.push_back(Text(each)); names.push_back(Spaced(Text(each))); }
        auto* segment = new Segment(names, true);
        segment->setFixedHeight(28);
        connect(segment, &Segment::Picked, this, [this, path, entries](int picked) { Put(path, entries[picked].toStdString()); });
        show = [segment, start, entries](const Row& now) { segment->SetCurrent(qMax(0, int(entries.indexOf(Text(now.value ? *now.value : start))))); };
        return segment;
    }
    if (row.control == "text")
    {
        auto* text = new TextField;
        text->setFixedHeight(28);
        connect(text, &TextField::Edited, this, [this, path](const QString& typed) { Put(path, typed.isEmpty() ? Json() : Json(typed.toStdString())); });
        show = [text](const Row& now) { text->SetValue(now.value ? GraphPaint::Written(*now.value) : QString()); };
        return text;
    }
    if (row.control == "numbers")
    {
        auto* box = new QWidget;
        auto* in = new QHBoxLayout(box);
        in->setContentsMargins(0, 0, 0, 0);
        in->setSpacing(6);
        const int count = type == "vec3" ? 3 : 2;
        const auto all = [this, path, start] {
            const Json* object = One();
            const Json* held = object ? GraphEdit::At(*object, path) : nullptr;
            return held && held->is_array() && held->size() == start.size() ? *held : start;
        };
        QList<NumberField*> fields;
        for (int i = 0; i < count; ++i)
        {
            auto* number = new NumberField(QString(), -1.0e6, 1.0e6, 0.05, 3);
            number->setFixedHeight(28);
            fields.push_back(number);
            in->addWidget(number);
            connect(number, &NumberField::Edited, this, [this, i, all, path](double value, const QString& gesture) {
                Json next = all();
                next[size_t(i)] = value;
                Put(path, next, gesture);
            });
        }
        show = [fields, all](const Row&) { const Json now = all(); for (int i = 0; i < fields.size() && i < int(now.size()); ++i) fields[i]->SetValue(now[size_t(i)].get<double>()); };
        return box;
    }
    if (row.control == "color")
    {
        auto* swatches = new Swatches;
        swatches->pick = [this, path](const QString& name) { Put(path, name.isEmpty() ? Json() : Json(name.toStdString())); };
        show = [swatches](const Row& now) { swatches->now = now.value ? Text(*now.value) : QString(); swatches->update(); };
        return swatches;
    }
    if (row.control == "entries")
    {
        // Of an enum: one line for each.
        auto* box = new QWidget;
        auto* down = new QVBoxLayout(box);
        down->setContentsMargins(0, 0, 0, 0);
        down->setSpacing(4);
        const QString variable = m_items.first().id;
        const Json held = row.value ? *row.value : Json::array();
        for (int i = 0; i < int(held.size()); ++i)
        {
            auto* line = new QHBoxLayout;
            line->setSpacing(4);
            auto* text = new TextField;
            text->setFixedHeight(28);
            text->SetValue(Text(held[size_t(i)]));
            connect(text, &TextField::Edited, this, [this, variable, i](const QString& to) { m_graph.RenameEntry(variable, i, to.trimmed()); });
            auto* remove = new IconButton("cross", "Remove", 18, 12);
            remove->setEnabled(held.size() > 1);
            connect(remove, &QAbstractButton::clicked, this, [this, path, i] {
                Json next = One() ? One()->value("entries", Json::array()) : Json::array();
                if (i < int(next.size())) next.erase(size_t(i));
                Put(path, next);
            });
            line->addWidget(text, 1);
            line->addWidget(remove);
            down->addLayout(line);
        }
        auto* more = new PickButton(false);
        more->SetPlain(true);
        more->SetInk(Theme::Faint);
        more->SetText("+  Add entry");
        more->setFixedHeight(28);
        connect(more, &QAbstractButton::clicked, this, [this, path] {
            Json next = One() ? One()->value("entries", Json::array()) : Json::array();
            QString name = "Entry";
            for (int i = 2; std::find(next.begin(), next.end(), Json(name.toStdString())) != next.end(); ++i) name = QString("Entry%1").arg(i);
            next.push_back(name.toStdString());
            Put(path, next);
        });
        down->addWidget(more, 0, Qt::AlignLeft);
        return box;
    }
    if (row.control == "wired")
    {
        auto* from = new QLabel;
        from->setFixedHeight(28);
        from->setStyleSheet(QString("color:%1; padding-left:8px;").arg(Theme::Muted.name()));
        show = [this, from](const Row& now) {
            const Json* node = now.value ? m_graph.NodeAt(m_view, Text(*now.value, "node")) : nullptr;
            from->setText(node ? "from " + m_graph.TitleOf(*node) : "from nothing");
        };
        return from;
    }
    if (row.control == "place")
    {
        // Of a point: one number for each axis.
        auto* box = new QWidget;
        auto* in = new QHBoxLayout(box);
        in->setContentsMargins(0, 0, 0, 0);
        in->setSpacing(6);
        const Json* space = m_graph.SpaceAt(m_view.space);
        const auto place = [this] { const Json* object = One(); return object && object->contains("at") ? QPointF((*object)["at"][0].get<double>(), (*object)["at"][1].get<double>()) : QPointF(); };
        QList<NumberField*> fields;
        for (int i = 0; i < (space && space->contains("y") ? 2 : 1); ++i)
        {
            const Json& axis = Named(*space, i == 0 ? "x" : "y");
            auto* number = new NumberField(Text(axis, "unit"), Number(axis, "min", 0), Number(axis, "max", 1), (Number(axis, "max", 1) - Number(axis, "min", 0)) / 500, 3);
            number->setFixedHeight(28);
            number->setToolTip(Text(axis, "name"));
            fields.push_back(number);
            in->addWidget(number);
            connect(number, &NumberField::Edited, this, [this, i, place, path](double value, const QString& gesture) {
                QPointF at = place();
                (i == 0 ? at.rx() : at.ry()) = value;
                Put(path, { at.x(), at.y() }, gesture);
            });
        }
        show = [fields, place](const Row&) { for (int i = 0; i < fields.size(); ++i) fields[i]->SetValue(i == 0 ? place().x() : place().y()); };
        return box;
    }

    // What is left is chosen from a list.
    auto* pick = new PickButton(true);
    pick->setFixedHeight(28);
    const QString control = row.control;
    const bool pin = row.pin;
    QStringList entries;
    for (const Json& each : field.value("entries", Json::array())) entries.push_back(Text(each));
    connect(pick, &QAbstractButton::clicked, this, [this, pick, path, type, control, pin, entries, index] {
        const auto take = [this, path](const QString& name) { Put(path, name.isEmpty() ? Json() : Json(name.toStdString())); };
        const std::function<void()> other = pin ? std::function<void()>([this, index] { Write(index); }) : nullptr;
        const QString now = pick->property("value").toString();
        if (control == "bone") GraphFields::PickBone(pick, m_graph, now, take);
        else if (control == "clip") GraphFields::PickClip(pick, m_graph, now, take, other);
        else if (control == "names")
        {
            // Several states: each click puts one in or out.
            const Json* object = One();
            const Json* held = object ? GraphEdit::At(*object, path) : nullptr;
            const Json list = held && held->is_array() ? *held : Json::array();
            QList<ListEntry> all;
            const auto entry = [&](const QString& name, const QString& shown) {
                const bool on = std::find(list.begin(), list.end(), Json(name.toStdString())) != list.end();
                all.push_back({ shown, on ? "in" : "", [this, path, list, name, on] {
                    Json next = Json::array();
                    if (name == "*") { if (!on) next.push_back("*"); }
                    else
                    {
                        for (const Json& each : list) if (Text(each) != name && Text(each) != "*") next.push_back(each);
                        if (!on) next.push_back(name.toStdString());
                    }
                    if (!next.empty()) Put(path, next);
                } });
            };
            entry("*", "Any state");
            for (const QString& name : m_graph.NamesOf("state")) entry(name, name);
            ListPopup::Open(pick, all, false, pick->width(), ListPopup::Side::Below, true);
        }
        else if (!entries.isEmpty() && !pin)
        {
            // The choices of a node, in words.
            QStringList words;
            for (const QString& each : entries) words.push_back(Spaced(each));
            GraphFields::PickName(pick, words, Spaced(now), [take, words, entries](const QString& picked) { take(entries.value(int(words.indexOf(picked)))); }, other);
        }
        else if (!entries.isEmpty()) GraphFields::PickName(pick, entries, now, take, other);
        else if (type == "slot")
        {
            QList<ListEntry> all;
            const auto add = [this, take](const QString& name, bool named) {
                QString added;
                m_graph.Together([&] { added = m_graph.AddSlot(name); take(added); });
                if (!named) emit SlotAdded(added);
            };
            for (const QString& name : m_graph.NamesOf("slot")) all.push_back({ name, QString(), [take, name] { take(name); } });
            if (!now.isEmpty() && !m_graph.NamesOf("slot").contains(now)) all.push_back({ QString("Add \"%1\"").arg(now), QString(), [add, now] { add(now, true); } });
            all.push_back({ "New slot", QString(), [add] { add("Slot", false); } });
            ListPopup::Open(pick, all, all.size() > 10, qMax(200, pick->width()), ListPopup::Side::Below, true, now);
        }
        else
        {
            QStringList names = ChoicesOf(path, type);
            if (type == "mask") names.prepend(QString());
            GraphFields::PickName(pick, names, now, take, other);
        }
    });
    show = [pick, start, type, control, mistake, path, inWords = !entries.isEmpty() && !pin](const Row& now) {
        QString text = GraphPaint::Written(now.value ? *now.value : start);
        pick->setProperty("value", text);
        if (control == "names") text.replace("*", "Any state");
        if (inWords) text = Spaced(text);
        const GraphEdit::Mistake* wrong = mistake(path);
        pick->SetText(text.isEmpty() ? type == "mask" ? "All bones" : path.endsWith("others") ? "The last one" : "None" : text);
        pick->SetInk(wrong ? Theme::Bad : text.isEmpty() ? Theme::Faint : QColor());
        pick->setToolTip(wrong ? wrong->message : QString());
    };
    return pick;
}

void GraphPanel::Menu(int index, const QPoint& at)
{
    if (index >= m_rows.size()) return;
    const Row row = m_rows[index];
    QMenu menu;
    QAction* reset = menu.addAction(m_fixed ? "Back to that of " + m_graph.ParentName() : "Back to the default");
    reset->setEnabled(row.own);
    QAction* write = row.pin && row.control != "line" && row.control != "wired" ? menu.addAction("Write an expression") : nullptr;
    QAction* cut = row.control == "wired" && !m_fixed ? menu.addAction("Disconnect") : nullptr;
    const QAction* picked = menu.exec(at);
    if (!picked) return;
    if (picked == reset || picked == cut) { m_written.remove(row.path); m_fixed ? m_graph.Reset(m_view, m_items, row.path) : Put(row.path, Json()); }
    else if (picked == write) Write(index);
}

void GraphPanel::Write(int index)
{
    if (index >= m_rows.size()) return;
    m_written.insert(m_rows[index].path);
    Refresh();
}

// ---------------------------------------------------------------------------------------------------------------------
// Now

void GraphPanel::BuildNow(QVBoxLayout* column)
{
    if (!m_graph.IsRunning()) return;
    const Json* object = One();
    const bool node = object && m_items.size() == 1 && m_items.first().kind == Kind::Node && !m_view.IsFile();
    const Json* type = node ? m_graph.TypeOf(Text(*object, "type")) : nullptr;
    if (type && m_graph.GivesValue(*object)) return;

    if (m_kind == "Graph" || m_kind == "Child graph")
    {
        // The last ones it told, the newest first. While the preview is paused nothing comes.
        QVBoxLayout* body = BuildGroup(column, "Notifies");
        auto* told = new Painted([this](QPainter* p, int width) {
            const Json& came = MontageData::List(m_graph.NowAll(), "came");
            QList<QPair<QString, QString>> lines;
            for (size_t i = came.size(); i-- > 0 && lines.size() < 8;)
            {
                const QString kind = Text(came[i], "kind");
                lines.push_back({ Text(came[i], "name") + (kind == "begin" ? " begins" : kind == "end" ? " ends" : ""), Text(came[i], "from") });
            }
            if (lines.isEmpty()) lines.push_back({ "none yet", QString() });
            for (int i = 0; p && i < lines.size(); ++i)
            {
                QFont small = p->font();
                small.setPixelSize(13);
                p->setFont(small);
                p->setPen(came.empty() ? Theme::Faint : i == 0 ? Theme::Text : Theme::Muted);
                const QString name = p->fontMetrics().elidedText(lines[i].first, Qt::ElideRight, width * 3 / 5);
                p->drawText(QRect(0, i * 22, width - 26, 22), Qt::AlignVCenter, name);
                p->setPen(Theme::Faint);
                const int left = p->fontMetrics().horizontalAdvance(name) + 14;
                p->drawText(QRect(left, i * 22, width - left - 26, 22), Qt::AlignVCenter | Qt::AlignRight, p->fontMetrics().elidedText(lines[i].second, Qt::ElideRight, width - left - 26));
            }
            return int(lines.size()) * 22;
        });
        body->addWidget(told);
        m_now = told;
        return;
    }

    if (node && Text(*object, "type") == "Slot")
    {
        // A montage or a clip as the game would play it here.
        QVBoxLayout* body = BuildGroup(column, "Try");
        auto* line = new QHBoxLayout;
        line->setContentsMargins(0, 0, 18, 4);
        line->setSpacing(6);
        auto* name = new QLabel("Play");
        name->setFixedWidth(LabelWidth - 6);
        name->setStyleSheet("color:" + Theme::Muted.name());
        auto* clip = new PickButton(true);
        clip->setFixedHeight(28);
        clip->SetText(m_try.isEmpty() ? "None" : m_try);
        auto* play = new IconButton("play", "Play it in this slot", 28, 15);
        auto* stop = new IconButton("stop", "Stop it", 28, 15);
        line->addWidget(name);
        line->addWidget(clip, 1);
        line->addWidget(play);
        line->addWidget(stop);
        body->addLayout(line);
        const auto slot = [this] { return One() ? Text(*One(), "name") : QString(); };
        const auto run = [this, slot] {
            if (m_try.isEmpty()) return;
            m_graph.NamesOf("montage").contains(m_try) ? m_graph.PlayMontage(slot(), m_try) : m_graph.Play(slot(), m_try);
        };
        connect(clip, &QAbstractButton::clicked, this, [this, clip, run] {
            const auto take = [this, clip, run](const QString& picked) { m_try = picked; clip->SetText(picked); run(); };
            QList<ListEntry> entries;
            for (const QString& montage : m_graph.NamesOf("montage")) entries.push_back({ montage, QString(), [take, montage] { take(montage); }, false, {}, false, 0, "Montages" });
            for (const Json& each : m_graph.Clips()) entries.push_back({ Text(each, "name"), GraphEdit::ClipDetail(each), [take, name = Text(each, "name")] { take(name); }, false, {}, false, 0, "Clips" });
            ListPopup::Open(clip, entries, true, 320, ListPopup::Side::Below, true, m_try);
        });
        connect(play, &QAbstractButton::clicked, this, run);
        connect(stop, &QAbstractButton::clicked, this, [this, slot] { m_graph.Stop(slot()); });
    }
    if (!node || (type && Text(*type, "category") == "Functions")) return;

    QVBoxLayout* body = BuildGroup(column, "Now");
    auto* now = new Painted([this](QPainter* p, int width) {
        const Json* object = One();
        const Json* live = object ? m_graph.Now(EngineIdOfItem()) : nullptr;
        QList<QPair<QString, QString>> lines;
        double part = -1.0;
        if (!live) lines.push_back({ "does not run", QString() });
        else
        {
            lines.push_back({ "Shown", QString::number(qRound(Number(*live, "weight") * 100)) + '%' });
            const auto share = [](const QString& name) { return name == "Weight" || name == "Covers" || name == "Blended in" || name.startsWith("Layer"); };
            const Json now = live->value("now", Json::object());
            for (const auto& [name, value] : now.items())
            {
                if (name == "Length") { if (now.contains("Time") && value.get<double>() > 0) part = Number(now, "Time") / value.get<double>(); continue; }
                lines.push_back({ QString::fromStdString(name), name == "Time" && now.contains("Length") ? GraphPaint::Written(value) + " / " + GraphPaint::Written(now["Length"]) + " s"
                    : value.is_number() && share(QString::fromStdString(name)) ? QString::number(qRound(value.get<double>() * 100)) + '%' : GraphPaint::Written(value) });
            }
            const Json values = live->value("values", Json::object());
            for (const Row& row : m_rows)
            {
                const auto found = values.find(row.path.toStdString());
                if (found == values.end() || std::any_of(lines.begin(), lines.end(), [&](const auto& line) { return line.first == row.label; })) continue;
                lines.push_back({ row.label, GraphPaint::Written(*found) });
            }
        }
        if (p)
        {
            QFont small = p->font();
            small.setPixelSize(13);
            p->setFont(small);
            for (int i = 0; i < lines.size(); ++i)
            {
                p->setPen(live ? Theme::Muted : Theme::Faint);
                p->drawText(QRect(0, i * 22, width - 26, 22), Qt::AlignVCenter, lines[i].first);
                p->setPen(GraphPaint::Live);
                p->drawText(QRect(LabelWidth, i * 22, width - LabelWidth - 26, 22), Qt::AlignVCenter | Qt::AlignRight, p->fontMetrics().elidedText(lines[i].second, Qt::ElideRight, width - LabelWidth - 26));
            }
            if (part >= 0.0)
            {
                const double y = lines.size() * 22 + 6, wide = width - 26;
                p->setPen(Qt::NoPen);
                p->setBrush(Theme::Raised);
                p->drawRoundedRect(QRectF(0, y, wide, 3), 1.5, 1.5);
                p->setBrush(QColor(0xec, 0xec, 0xef));
                p->drawRoundedRect(QRectF(0, y, wide * qBound(0.0, part, 1.0), 3), 1.5, 1.5);
            }
        }
        return int(lines.size()) * 22 + (part >= 0.0 ? 14 : 0);
    });
    m_now = now;
    body->addWidget(now);
}
