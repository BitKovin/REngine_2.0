#include "GraphScreen.h"

#include "GraphCanvas.h"
#include "GraphFields.h"
#include "GraphPaint.h"
#include "GraphPanel.h"
#include "ModelView.h"
#include "MontageTimeline.h"
#include "Theme.h"
#include "Widgets.h"
#include "Workspace.h"

#include <QApplication>
#include <QDataStream>
#include <QDrag>
#include <QFileInfo>
#include <QGridLayout>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QScrollArea>
#include <QScrollBar>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTimer>
#include <QVBoxLayout>

namespace
{
    constexpr int SideWidth = 239, RowHeight = 28, FieldWidth = 84;

    QString Capital(const QString& text) { return text.left(1).toUpper() + text.mid(1); }

    // Clips that can be dragged into the graph.
    class ClipList : public QListWidget
    {
    protected:
        QMimeData* mimeData(const QList<QListWidgetItem*>& items) const override
        {
            auto* data = new QMimeData;
            if (!items.isEmpty()) data->setData("application/x-animstudio-clip", items.first()->text().toUtf8());
            return data;
        }
    };

    // The name of a variable with the colour of its type. Dragged into the graph it becomes a node.
    class VariableName : public QWidget
    {
    public:
        VariableName(const QString& name, const QString& type) : m_name(name), m_color(GraphPaint::Of(type)) { setFixedHeight(RowHeight); }
        std::function<void()> pick, rename;
        std::function<void(const QPoint&)> menu;
        void SetState(bool on, bool bad) { if (on != m_on || bad != m_bad) { m_on = on; m_bad = bad; update(); } }

    protected:
        void paintEvent(QPaintEvent*) override
        {
            QPainter p(this);
            p.setRenderHint(QPainter::Antialiasing);
            p.setPen(Qt::NoPen);
            if (m_on) { p.setBrush(Theme::Chosen); p.drawRoundedRect(QRectF(rect()).adjusted(0, 1, 0, -1), 6, 6); }
            p.setBrush(m_color);
            p.drawRoundedRect(QRectF(8, height() / 2.0 - 3, 12, 6), 3, 3);
            p.setPen(m_bad ? Theme::Bad : m_on ? QColor(Qt::white) : Theme::Text);
            p.drawText(QRect(28, 0, width() - 30, height()), Qt::AlignVCenter, fontMetrics().elidedText(m_name, Qt::ElideRight, width() - 30));
        }
        void mousePressEvent(QMouseEvent* e) override { m_press = e->pos(); }
        void mouseReleaseEvent(QMouseEvent* e) override { if (e->button() == Qt::LeftButton && rect().contains(e->pos()) && pick) pick(); }
        void mouseDoubleClickEvent(QMouseEvent*) override { if (rename) rename(); }
        void contextMenuEvent(QContextMenuEvent* e) override { if (menu) menu(e->globalPos()); }
        void mouseMoveEvent(QMouseEvent* e) override
        {
            if (!(e->buttons() & Qt::LeftButton) || (e->pos() - m_press).manhattanLength() < QApplication::startDragDistance()) return;
            auto* data = new QMimeData;
            data->setData("application/x-animstudio-variable", m_name.toUtf8());
            auto* drag = new QDrag(this);
            drag->setMimeData(data);
            QPixmap picture(size() * devicePixelRatioF());
            picture.setDevicePixelRatio(devicePixelRatioF());
            picture.fill(Qt::transparent);
            render(&picture, QPoint(), QRegion(), {});
            drag->setPixmap(picture);
            drag->exec(Qt::CopyAction);
        }

    private:
        QString m_name;
        QColor m_color;
        QPoint m_press;
        bool m_on = false, m_bad = false;
    };

    QListWidget* Dress(QListWidget* list)
    {
        list->setItemDelegate(new RowPainter(list));
        list->setFont(QApplication::font());
        list->setFrameShape(QFrame::NoFrame);
        list->setFocusPolicy(Qt::NoFocus);
        list->setStyleSheet("QListWidget { background:transparent; outline:none; }");
        list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        list->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
        list->viewport()->setAutoFillBackground(false);
        return list;
    }
}

GraphScreen::GraphScreen(Workspace& workspace, GraphEdit& graph, ModelView* view, QWidget* parent)
    : QWidget(parent), m_workspace(workspace), m_graph(graph), m_view(view)
{
    m_canvas = new GraphCanvas(graph);
    m_panel = new GraphPanel(graph);

    auto* across = new QHBoxLayout(this);
    across->setContentsMargins(0, 0, 0, 0);
    across->setSpacing(0);
    across->addWidget(MakeSide());
    across->addWidget(EdgeLine(true));

    const auto split = [](Qt::Orientation orientation) {
        auto* made = new QSplitter(orientation);
        made->setChildrenCollapsible(false);
        made->setHandleWidth(1);
        made->setStyleSheet("QSplitter::handle { background:" + Theme::Edge.name() + "; }");
        return made;
    };
    m_across = split(Qt::Horizontal);
    m_right = split(Qt::Vertical);
    across->addWidget(m_across, 1);

    // The canvas; with no graph there is only a button on it.
    auto* middle = new QWidget;
    auto* grid = new QGridLayout(middle);
    grid->setContentsMargins(0, 0, 0, 0);
    m_new = new PickButton(true);
    m_new->SetIcon("plus");
    m_new->SetText("New graph");
    grid->addWidget(m_canvas, 0, 0);
    m_film = split(Qt::Vertical);
    m_montage = new MontageTimeline(workspace, graph);
    m_film->addWidget(m_montage);
    m_film->hide();
    grid->addWidget(m_film, 0, 0);
    m_other = new PickButton(false);
    m_other->SetText("Open a graph");
    m_other->SetPlain(true);
    m_other->SetInk(Theme::Muted);
    m_other->SetWidest(300);
    auto* start = new QVBoxLayout;
    start->setSpacing(6);
    start->addStretch();
    start->addWidget(m_new, 0, Qt::AlignCenter);
    start->addWidget(m_other, 0, Qt::AlignCenter);
    start->addStretch();
    grid->addLayout(start, 0, 0, Qt::AlignCenter);
    m_canvas->setMinimumWidth(320);
    m_across->addWidget(middle);

    auto* picture = m_frame = new QWidget;
    m_picture = new QVBoxLayout(picture);
    m_picture->setContentsMargins(0, 0, 0, 0);
    m_picture->setSpacing(0);
    m_picture->addWidget(MakeBar());
    picture->setMinimumHeight(200);
    m_right->addWidget(picture);
    m_right->addWidget(m_panel);
    m_right->setMinimumWidth(340);
    m_right->setStretchFactor(0, 0);
    m_right->setStretchFactor(1, 1);
    m_right->setSizes({ 400, 600 });
    m_across->addWidget(m_right);
    m_across->setStretchFactor(0, 1);
    m_across->setStretchFactor(1, 0);
    m_across->setSizes({ 1200, 400 });

    connect(&graph, &GraphEdit::Changed, this, &GraphScreen::Refresh);
    connect(&workspace, &Workspace::Changed, this, &GraphScreen::Refresh);
    connect(&graph, &GraphEdit::Ticked, this, &GraphScreen::Tick);
    connect(m_montage, &MontageTimeline::ClipAsked, this, &GraphScreen::ClipAsked);
    connect(m_new, &QAbstractButton::clicked, this, &GraphScreen::NewAsked);
    connect(m_canvas, &GraphCanvas::GraphAsked, this, &GraphScreen::GraphAsked);
    connect(m_panel, &GraphPanel::GraphAsked, this, [this](const QString& path) { emit GraphAsked(path); });
    connect(m_panel, &GraphPanel::ChildAsked, this, &GraphScreen::ChildAsked);
    connect(&m_graph, &GraphEdit::Found, this, [this] { m_canvas->Reveal(); });
    connect(m_other, &QAbstractButton::clicked, this, [this] { emit OpenAsked(m_other); });

    const auto key = [this](const QKeySequence& keys, auto run) { connect(new QShortcut(keys, this), &QShortcut::activated, this, run); };
    key(Qt::Key_Space, [this] { m_workspace.SetPlaying(!m_workspace.IsPlaying()); });
    const auto montage = [this] { return m_graph.Shown().IsMontage(); };
    const auto onCanvas = [this, montage, key](const QKeySequence& keys, auto run) { key(keys, [montage, run] { if (!montage()) run(); }); };
    key(Qt::Key_Period, [this] { m_graph.ReleaseMontage(); m_workspace.Step(); });
    key(Qt::Key_F, [this, montage] { montage() ? m_montage->ShowAll() : m_canvas->ShowAll(); });
    key(Qt::Key_A, [this, montage] { m_graph.Select({}); montage() ? m_montage->ShowAll() : m_canvas->ShowAll(); });
    key(Qt::Key_L, [this, montage] { if (montage()) m_graph.SetMontageLoops(!m_graph.MontageLoops()); });
    key(Qt::Key_Tab, [this, montage] {
        if (montage()) m_montage->PickClip();
        else m_canvas->AddMenu(m_canvas->underMouse() ? QCursor::pos() : m_canvas->mapToGlobal(m_canvas->rect().center()));
    });
    onCanvas(Qt::Key_C, [this] { m_canvas->AddComment(); });
    onCanvas(Qt::Key_M, [this] { m_canvas->Mute(); });
    key(Qt::Key_Delete, [this, montage] { montage() ? m_graph.Remove(m_graph.Selected()) : m_canvas->Remove(); });
    key(Qt::Key_F2, [this] { m_panel->Rename(); });
    key(Qt::Key_Escape, [this] { m_graph.Select({}); });
    onCanvas(Qt::Key_Return, [this] { m_canvas->OpenSelected(); });
    onCanvas(Qt::Key_Backspace, [this] { m_canvas->GoUp(); });
    onCanvas(QKeySequence::SelectAll, [this] { m_canvas->SelectAll(); });
    key(QKeySequence::Copy, [this] { m_graph.Copy(); });
    key(QKeySequence::Cut, [this, montage] { m_graph.Copy(); montage() ? m_graph.Remove(m_graph.Selected()) : m_canvas->Remove(); });
    key(QKeySequence::Paste, [this, montage] { m_graph.Paste(montage() ? QPointF(m_graph.MontageTime(), 0.0) : m_canvas->UnderMouse()); });
    key(Qt::CTRL | Qt::Key_D, [this] { m_graph.Duplicate(); });

    Refresh();
}

QWidget* GraphScreen::MakeSide()
{
    auto* side = new QWidget;
    side->setFixedWidth(SideWidth);
    auto* column = new QVBoxLayout(side);
    column->setContentsMargins(8, 8, 0, 8);
    column->setSpacing(8);

    auto* line = new QHBoxLayout;
    line->setContentsMargins(0, 0, 8, 0);
    m_segment = new Segment({ "Graph", "Clips" }, true);
    m_add = new IconButton("plus", "Add a function, a blend space or a montage", 28, 16);
    m_override = new PickButton(false);
    m_override->SetText("Override");
    m_override->SetPlain(true);
    line->addWidget(m_segment);
    line->addStretch();
    line->addWidget(m_override);
    line->addWidget(m_add);
    column->addLayout(line);

    // The graph and its variables.
    m_parts = new QWidget;
    auto* parts = new QVBoxLayout(m_parts);
    parts->setContentsMargins(0, 0, 0, 0);
    parts->setSpacing(0);
    m_tree = Dress(new QListWidget);
    m_tree->setContextMenuPolicy(Qt::CustomContextMenu);
    auto* tree = new QHBoxLayout;
    tree->setContentsMargins(0, 0, 8, 0);
    tree->addWidget(m_tree);
    parts->addLayout(tree);
    parts->addSpacing(10);
    parts->addWidget(EdgeLine(false));
    parts->addSpacing(8);
    const auto heading = [parts](const char* title, const char* adds) {
        auto* line = new QHBoxLayout;
        line->setContentsMargins(10, 0, 8, 2);
        auto* label = new QLabel(title);
        label->setStyleSheet("color:" + Theme::Faint.name());
        label->setFixedHeight(26);
        auto* add = new IconButton("plus", adds, 24, 15);
        line->addWidget(label, 1);
        line->addWidget(add);
        parts->addLayout(line);
        return add;
    };
    m_addVariable = heading("Variables", "Add a variable. Code sets it by its name");
    m_scroll = new QScrollArea;
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setWidgetResizable(true);
    m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_scroll->setStyleSheet("QScrollArea { background:transparent; }");
    m_scroll->viewport()->setAutoFillBackground(false);
    parts->addWidget(m_scroll, 1);

    // They are the model's: every graph for it has the same ones.
    parts->addSpacing(8);
    parts->addWidget(EdgeLine(false));
    parts->addSpacing(8);
    m_addSlot = heading("Slots", "Add a slot, where montages play. All graphs for the model have it");
    m_slots = Dress(new QListWidget);
    m_slots->setContextMenuPolicy(Qt::CustomContextMenu);
    auto* slotLine = new QHBoxLayout;
    slotLine->setContentsMargins(0, 0, 8, 0);
    slotLine->addWidget(m_slots);
    parts->addLayout(slotLine);
    column->addWidget(m_parts, 1);

    m_clips = new QWidget;
    auto* clips = new QVBoxLayout(m_clips);
    clips->setContentsMargins(0, 0, 8, 0);
    clips->setSpacing(6);
    m_search = new QLineEdit;
    m_search->setFocusPolicy(Qt::ClickFocus);
    m_search->setFixedHeight(30);
    m_search->setStyleSheet("QLineEdit { background:transparent; border:none; border-radius:6px; padding:0 8px 0 4px; } QLineEdit:hover, QLineEdit:focus { background:" + Theme::Field.name() + "; }");
    m_search->addAction(QIcon(Theme::Icon("find", 16, Theme::Muted, devicePixelRatioF())), QLineEdit::LeadingPosition);
    clips->addWidget(m_search);
    m_clipList = Dress(new ClipList);
    m_clipList->setDragEnabled(true);
    m_clipList->setDragDropMode(QAbstractItemView::DragOnly);
    clips->addWidget(m_clipList, 1);
    column->addWidget(m_clips, 1);
    m_clips->hide();

    connect(m_segment, &Segment::Picked, this, [this](int index) {
        m_segment->SetCurrent(index);
        m_parts->setVisible(index == 0 && m_graph.IsOpen());
        m_clips->setVisible(index == 1 && m_graph.IsOpen());
        Refresh();
    });
    connect(m_override, &QAbstractButton::clicked, this, [this] {
        QList<ListEntry> entries;
        for (const QString& name : m_graph.Overridable()) entries.push_back({ name, QString(), [this, name] { m_graph.Override(name); m_graph.Show({ name, {}, {} }); } });
        ListPopup::Open(m_override, entries, entries.size() > 8, 200, ListPopup::Side::Below, true);
    });
    connect(m_add, &QAbstractButton::clicked, this, &GraphScreen::AddPart);
    connect(m_addVariable, &QAbstractButton::clicked, this, &GraphScreen::AddVariable);
    connect(m_search, &QLineEdit::textChanged, this, &GraphScreen::FillClips);
    m_clipList->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_clipList, &QWidget::customContextMenuRequested, this, [this](const QPoint& at) {
        const QListWidgetItem* item = m_clipList->itemAt(at);
        if (!item) return;
        QMenu menu;
        if (!m_graph.IsFixed(m_graph.Shown())) menu.addAction(m_graph.Shown().IsMontage() ? "Add to the montage" : "Add to the graph", this, [this, clip = item->text()] { AddClip(clip); });
        menu.addAction("New montage with it", this, [this, clip = item->text()] { m_segment->SetCurrent(0); emit m_segment->Picked(0); NameNew({ {}, {}, {}, m_graph.AddMontage(clip, clip) }); });
        menu.addAction("Open in Clips", this, [this, clip = item->text()] { emit ClipAsked(clip); });
        menu.exec(m_clipList->viewport()->mapToGlobal(at));
    });
    connect(m_canvas, &GraphCanvas::ClipAsked, this, &GraphScreen::ClipAsked);
    connect(m_clipList, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem* item) { AddClip(item->text()); });
    connect(m_tree, &QListWidget::itemPressed, this, [this](QListWidgetItem* item) {
        if (const int row = m_tree->row(item); row >= 0 && row < m_rows.size() && QApplication::mouseButtons() != Qt::RightButton) m_graph.Show(m_rows[row].view);
    });
    connect(m_tree, &QListWidget::customContextMenuRequested, this, &GraphScreen::TreeMenu);
    connect(m_tree, &QListWidget::itemChanged, this, [this](QListWidgetItem* item) {
        // A name was typed over that of a function or a new blend space.
        const int row = m_tree->row(item);
        if (row < 0 || row >= m_rows.size()) return;
        const GraphEdit::Row was = m_rows[row];
        const QString to = item->text().trimmed();
        m_treeIs.clear();
        QMetaObject::invokeMethod(this, [this, was, to] {
            if (was.view.IsMontage()) m_graph.RenameMontage(was.view.montage, to);
            else was.view.IsSpace() ? m_graph.RenameSpace(was.view.space, to) : m_graph.RenameFunction(was.view.function, to);
            FillTree();
        }, Qt::QueuedConnection);
    });

    // A slot shows its node, when this graph has one.
    connect(m_slots, &QListWidget::itemPressed, this, [this](QListWidgetItem* item) {
        if (QApplication::mouseButtons() == Qt::RightButton) return;
        for (const GraphEdit::Place& place : m_graph.Places())
            if (const Json* node = place.item.kind == GraphEdit::Item::Kind::Node ? m_graph.NodeAt(place.view, place.item.id) : nullptr; node && Text(*node, "type") == "Slot" && Text(*node, "name") == item->text())
            {
                m_graph.Go(place);
                return;
            }
    });
    connect(m_slots, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem* item) { NameSlot(item->text()); });
    connect(m_slots, &QListWidget::customContextMenuRequested, this, &GraphScreen::SlotMenu);
    connect(m_slots, &QListWidget::itemChanged, this, [this](QListWidgetItem* item) {
        const QString was = item->data(RowPainter::Index).toString(), to = item->text().trimmed();
        m_slotsAre.clear();
        QMetaObject::invokeMethod(this, [this, was, to] { m_graph.RenameSlot(was, to); FillSlots(); }, Qt::QueuedConnection);
    });
    connect(m_addSlot, &QAbstractButton::clicked, this, [this] { NameSlot(m_graph.AddSlot()); });
    connect(m_panel, &GraphPanel::SlotAdded, this, &GraphScreen::NameSlot);
    return side;
}

QWidget* GraphScreen::MakeBar()
{
    auto* bar = new QWidget;
    bar->setFixedHeight(42);
    auto* line = new QHBoxLayout(bar);
    line->setContentsMargins(10, 0, 14, 0);
    line->setSpacing(8);
    m_play = new IconButton("play", "Play (Space)", 30, 18);
    m_play->SetInk(Qt::white);
    m_speed = new PickButton(false);
    m_speed->SetPlain(true);
    m_beside = new IconButton("beside", "The old animator beside it", 30, 18);
    m_beside->setCheckable(true);
    m_model = new PickButton(false);
    m_model->SetKind("body");
    m_model->SetWidest(110);
    m_model->setToolTip("The model that runs the graph here");
    m_place = new PickButton(false);
    m_around = new Segment({ "In the graph", "Alone" }, true);
    m_unseen = new QLabel("The graph does not show its slot now");
    m_unseen->setStyleSheet("color:" + Theme::Limit.name());
    line->addWidget(m_play);
    line->addWidget(m_speed);
    line->addWidget(m_around);
    line->addWidget(m_unseen);
    line->addStretch();
    connect(m_around, &Segment::Picked, this, [this](int index) { m_graph.SetAlone(index == 1); });
    line->addWidget(m_beside);
    line->addWidget(m_model);
    line->addSpacing(8);
    line->addWidget(m_place);

    connect(m_play, &QAbstractButton::clicked, this, [this] { m_workspace.SetPlaying(!m_workspace.IsPlaying()); });
    connect(m_speed, &QAbstractButton::clicked, this, [this] {
        QList<ListEntry> speeds;
        for (const double speed : { 0.1, 0.25, 0.5, 1.0, 2.0 })
            speeds.push_back({ QString("%1x").arg(speed), QString(), [this, speed] { m_workspace.SetSpeed(speed); } });
        ListPopup::Open(m_speed, speeds, false, 110, ListPopup::Side::Above, false, m_speed->text());
    });
    connect(m_model, &QAbstractButton::clicked, this, &GraphScreen::PickModel);
    connect(m_beside, &QAbstractButton::clicked, this, [this](bool on) { m_graph.SetCompares(on); });
    connect(m_place, &QAbstractButton::clicked, this, [this] {
        QList<ListEntry> entries;
        for (const QString& place : m_workspace.Places()) entries.push_back({ Capital(place), QString(), [this, place] { m_workspace.SetPlace(place); } });
        ListPopup::Open(m_place, entries, false, 150, ListPopup::Side::Above, true, m_place->text());
    });
    return bar;
}

void GraphScreen::TakeView()
{
    m_picture->insertWidget(0, m_view, 1);
    m_view->show();
}

QByteArray GraphScreen::Sizes() const
{
    QByteArray both;
    QDataStream(&both, QIODevice::WriteOnly) << m_across->saveState() << m_right->saveState() << (m_film->count() > 1 ? m_film->saveState() : m_filmSizes);
    return both;
}

void GraphScreen::SetSizes(const QByteArray& sizes)
{
    QByteArray across, right;
    QDataStream from(sizes);
    from >> across >> right >> m_filmSizes;
    if (!across.isEmpty()) m_across->restoreState(across);
    if (!right.isEmpty()) m_right->restoreState(right);
    m_across->setHandleWidth(1);
    m_right->setHandleWidth(1);
}

// ---------------------------------------------------------------------------------------------------------------------

// The character is in the middle over the timeline of a montage, and else on the right.
void GraphScreen::Arrange()
{
    const bool montage = m_graph.IsOpen() && m_graph.Shown().IsMontage();
    if (montage == (m_film->count() > 1)) return;
    if (montage)
    {
        m_film->insertWidget(0, m_frame);
        m_film->setStretchFactor(0, 1);
        m_film->setStretchFactor(1, 0);
        if (m_filmSizes.isEmpty() || !m_film->restoreState(m_filmSizes)) m_film->setSizes({ 600, 300 });
        m_film->setHandleWidth(1);
    }
    else
    {
        m_filmSizes = m_film->saveState();
        m_right->insertWidget(0, m_frame);
        m_right->setStretchFactor(0, 0);
        m_right->setStretchFactor(1, 1);
        m_right->setSizes({ 400, 600 });
    }
    m_canvas->setVisible(!montage);
    m_film->setVisible(montage);
    m_frame->show();
}

void GraphScreen::Tick()
{
    m_unseen->setVisible(m_graph.Shown().IsMontage() && !m_graph.IsAlone() && !m_graph.IsMontageSeen());
}

void GraphScreen::AddClip(const QString& clip)
{
    if (m_graph.Shown().IsMontage()) m_montage->AddClip(clip);
    else m_canvas->AddClip(clip, m_canvas->Middle());
}

void GraphScreen::Refresh()
{
    if (m_workspace.Shown() != Workspace::Screen::Graph) return;
    Arrange();
    const bool montage = m_graph.IsOpen() && m_graph.Shown().IsMontage();
    m_play->setVisible(!montage);                           // the timeline has its own
    m_speed->setVisible(!montage);
    m_around->setVisible(montage);
    m_around->SetCurrent(m_graph.IsAlone() ? 1 : 0);
    m_around->SetAvailable(0, m_graph.HasSlot(), m_graph.HasSlot() ? QString() : QString("The graph has no slot \"%1\"").arg(montage ? Text(*m_graph.MontageAt(m_graph.Shown().montage), "slot") : QString()));
    Tick();
    m_new->setVisible(!m_graph.IsOpen() && m_workspace.IsShown() && !m_graph.NodeTypes().empty());
    m_other->setVisible(!m_graph.IsOpen());
    m_panel->setVisible(m_graph.IsOpen());
    m_parts->setVisible(m_graph.IsOpen() && m_segment->Current() == 0);
    m_clips->setVisible(m_graph.IsOpen() && m_segment->Current() == 1);
    m_segment->setVisible(m_graph.IsOpen());
    m_addVariable->setVisible(!m_graph.IsChild());
    m_add->setVisible(m_graph.IsOpen() && m_segment->Current() == 0);
    m_add->setToolTip(m_graph.IsChild() ? "Add a blend space or a montage" : "Add a function, a blend space or a montage");
    const bool some = !m_graph.Overridable().isEmpty();
    m_override->setVisible(m_graph.IsOpen() && m_graph.IsChild() && m_segment->Current() == 0 && m_graph.Root().contains("functions"));
    m_override->setEnabled(some);
    m_override->setToolTip(some ? QString("A function of %1 made another way here").arg(m_graph.ParentName()) : QString("All functions of %1 are overridden").arg(m_graph.ParentName()));

    m_play->SetIcon(m_workspace.IsPlaying() ? "pause" : "play");
    m_play->setToolTip(m_workspace.IsPlaying() ? "Pause (Space)" : "Play (Space)");
    m_speed->SetText(QString("%1x").arg(m_workspace.Speed()));
    m_beside->setVisible(m_graph.CanCompare() && !montage);
    m_beside->setChecked(m_graph.Compares());
    m_model->SetText(m_workspace.Name());
    m_model->setVisible(!m_workspace.Name().isEmpty());
    m_place->SetText(Capital(m_workspace.Place()));
    for (QWidget* widget : { static_cast<QWidget*>(m_play), static_cast<QWidget*>(m_speed), static_cast<QWidget*>(m_beside), static_cast<QWidget*>(m_place) })
        widget->setEnabled(m_workspace.IsShown());

    FillTree();
    FillVariables();
    FillSlots();
    FillClips();
}

void GraphScreen::FillTree()
{
    const QList<GraphEdit::Row> rows = m_graph.Tree();
    // What has a mistake in it is marked.
    const auto wrong = [this](const GraphEdit::Row& row) {
        if (row.view.IsSpace())
        {
            const Json* space = m_graph.SpaceNow(row.view.space);
            return space && !space->value("mistakes", Json::array()).empty();
        }
        if (row.view.IsMontage())
        {
            const Json* montage = m_graph.MontageNow(row.view.montage);
            return montage && !montage->value("mistakes", Json::array()).empty();
        }
        if (row.view.IsMachine()) return false;
        const Json* graph = m_graph.GraphAt(row.view);
        for (const Json& node : graph ? graph->value("nodes", Json::array()) : Json::array())
            if (m_graph.MistakeOf(m_graph.EngineId(row.view, Text(node, "id")))) return true;
        return false;
    };
    const auto own = [this](const GraphEdit::Row& row) { return row.view.steps.isEmpty() && m_graph.Overrides(row.view.function); };
    QString are;
    for (const GraphEdit::Row& row : rows) are += QString("%1 %2 %3%4\n").arg(row.depth).arg(row.view.Key(), row.name).arg(QString(wrong(row) ? "!" : "") + (own(row) ? "own" : ""));

    const QSignalBlocker quiet(m_tree);
    m_rows = rows;
    if (are != m_treeIs)
    {
        m_treeIs = are;
        m_tree->clear();
        for (const GraphEdit::Row& row : rows)
        {
            auto* item = new QListWidgetItem(row.name, m_tree);
            item->setData(RowPainter::Depth, row.depth);
            item->setData(RowPainter::Bad, wrong(row));
            if (row.view.IsFile()) item->setData(RowPainter::Detail, row.view.IsSpace() ? "blend" : "montage");
            if (own(row)) item->setData(RowPainter::Detail, "override");
        }
        m_tree->setFixedHeight(qMin(int(rows.size()) * m_tree->sizeHintForRow(0) + 2, qMax(180, height() * 45 / 100)));
        m_tree->setVisible(!rows.isEmpty());
    }

    int current = -1;
    for (int i = 0; i < rows.size(); ++i)
        if (rows[i].view == m_graph.Shown() || (m_graph.Shown().IsSpace() && rows[i].view.space == m_graph.Shown().space)) current = i;
    if (current == m_tree->currentRow()) return;
    m_tree->setCurrentRow(current);
    if (current < 0) m_tree->clearSelection();
    else m_tree->scrollToItem(m_tree->item(current));
}

// Every variable of the graph with a field to try it: what the game would put there.
void GraphScreen::FillVariables()
{
    const Json& variables = m_graph.Variables();
    const QString are = m_graph.Path() + '\n' + QString::fromStdString(variables.dump());
    if (are != m_variablesAre)
    {
        m_variablesAre = are;
        m_variables.clear();

        auto* page = new QWidget;
        page->setObjectName("page");
        page->setStyleSheet("#page { background:transparent; }");
        auto* column = new QVBoxLayout(page);
        column->setContentsMargins(2, 0, 8, 0);
        column->setSpacing(0);
        for (const Json& variable : variables)
        {
            const QString name = Text(variable, "name"), type = Text(variable, "type"), doc = Text(variable, "doc");
            auto* line = new QHBoxLayout;
            line->setSpacing(6);
            auto* label = new VariableName(name, type);
            line->addWidget(label, 1);
            const int place = int(&variable - &variables[0]);
            label->pick = [this, name] { m_graph.Select({ { GraphEdit::Item::Kind::Variable, name } }); };
            label->rename = [this, name] { m_graph.Select({ { GraphEdit::Item::Kind::Variable, name } }); m_panel->Rename(); };
            label->menu = [this, name](const QPoint& at) { VariableMenu(name, at); };
            m_variables.push_back({ name, [this, label, name, doc, place] {
                const GraphEdit::Mistake* wrong = nullptr;
                for (const GraphEdit::Mistake& mistake : m_graph.Mistakes()) if (mistake.node.isEmpty() && mistake.field.startsWith(QString("variables.%1.").arg(place))) wrong = &mistake;
                label->SetState(m_graph.IsSelected({ GraphEdit::Item::Kind::Variable, name }), wrong);
                label->setToolTip(wrong ? wrong->message : doc);
            } });

            if (type == "bool")
            {
                auto* field = new Switch;
                connect(field, &QAbstractButton::clicked, this, [this, name](bool on) { m_graph.SetVariable(name, on); });
                line->addWidget(field);
                m_variables.push_back({ name, [this, field, name] { const Json value = m_graph.ValueOf(name); field->setChecked(value.is_boolean() && value.get<bool>()); } });
            }
            else if (type == "float" || type == "int")
            {
                const bool whole = type == "int";
                double low = -10000, high = 10000;
                if (variable.contains("range")) { low = variable["range"][0].get<double>(); high = variable["range"][1].get<double>(); }
                auto* field = new NumberField(QString(), low, high, whole ? 0.1 : qMin(0.5, (high - low) / 300.0), whole ? 0 : 2);
                if (!whole) field->SetFewestDecimals(1);
                field->setToolTip(Text(variable, "unit"));
                field->setFixedSize(FieldWidth, 24);
                connect(field, &NumberField::Edited, this, [this, name, whole](double value) { m_graph.SetVariable(name, whole ? Json(int(value)) : Json(value)); });
                line->addWidget(field);
                m_variables.push_back({ name, [this, field, name] { const Json value = m_graph.ValueOf(name); if (value.is_number()) field->SetValue(value.get<double>()); } });
            }
            else if (variable.contains("entries"))
            {
                auto* field = new PickButton(true);
                field->setFixedSize(FieldWidth + 20, 24);
                connect(field, &QAbstractButton::clicked, this, [this, field, name, entries = variable["entries"]] {
                    QList<ListEntry> choices;
                    for (const Json& entry : entries) choices.push_back({ Text(entry), QString(), [this, name, entry] { m_graph.SetVariable(name, entry); } });
                    ListPopup::Open(field, choices, false, 150, ListPopup::Side::Below, true, field->text());
                });
                line->addWidget(field);
                m_variables.push_back({ name, [this, field, name] { field->SetText(Text(m_graph.ValueOf(name))); } });
            }
            else if (type == "vec2" || type == "vec3")
            {
                for (int i = 0; i < (type == "vec2" ? 2 : 3); ++i)
                {
                    auto* field = new NumberField(QString(), -10000, 10000, 0.02, 2);
                    field->setFixedSize(type == "vec2" ? 39 : 34, 24);
                    connect(field, &NumberField::Edited, this, [this, name, i](double value) {
                        Json all = m_graph.ValueOf(name);
                        if (!all.is_array() || i >= int(all.size())) return;
                        all[size_t(i)] = value;
                        m_graph.SetVariable(name, all);
                    });
                    line->addWidget(field);
                    m_variables.push_back({ name, [this, field, name, i] { const Json value = m_graph.ValueOf(name); if (value.is_array() && i < int(value.size())) field->SetValue(value[size_t(i)].get<double>()); } });
                }
            }
            else if (type == "clip" || type == "blend space")
            {
                auto* field = new PickButton(true);
                field->setFixedSize(FieldWidth + 20, 24);
                connect(field, &QAbstractButton::clicked, this, [this, field, name, type] {
                    const auto take = [this, name](const QString& to) { m_graph.SetVariable(name, to.toStdString()); };
                    if (type == "clip") GraphFields::PickClip(field, m_graph, field->text(), take);
                    else GraphFields::PickName(field, m_graph.NamesOf(type), field->text(), take);
                });
                line->addWidget(field);
                m_variables.push_back({ name, [this, field, name] { const QString now = Text(m_graph.ValueOf(name)); field->SetText(now.isEmpty() ? "None" : now); } });
            }
            column->addLayout(line);
        }
        column->addStretch();
        const int scrolled = m_scroll->verticalScrollBar()->value();
        m_scroll->setWidget(page);
        QTimer::singleShot(0, this, [this, scrolled] { m_scroll->verticalScrollBar()->setValue(scrolled); });
    }
    for (const Shown& each : m_variables) each.refresh();
}

void GraphScreen::FillSlots()
{
    const QStringList names = m_graph.NamesOf("slot"), used = m_graph.UsedSlots();
    const QString are = names.join('\n') + '|' + used.join('\n');
    const QSignalBlocker quiet(m_slots);
    if (are != m_slotsAre)
    {
        m_slotsAre = are;
        m_slots->clear();
        for (const QString& name : names)
        {
            auto* item = new QListWidgetItem(name, m_slots);
            item->setData(RowPainter::Index, name);
            if (!used.contains(name)) item->setData(RowPainter::Detail, "no node"), item->setToolTip("Nothing can play in it in this graph");
        }
        m_slots->setFixedHeight(qMin(int(names.size()), 6) * m_slots->sizeHintForRow(0) + 2);
        m_slots->setVisible(!names.isEmpty());
    }

    const Json* node = m_graph.Selected().size() == 1 ? m_graph.ObjectOf(m_graph.Shown(), m_graph.Selected().first()) : nullptr;
    const int current = node && Text(*node, "type") == "Slot" ? int(names.indexOf(Text(*node, "name"))) : -1;
    if (current == m_slots->currentRow()) return;
    m_slots->setCurrentRow(current);
    if (current < 0) m_slots->clearSelection();
}

void GraphScreen::FillClips()
{
    const QStringList words = m_search->text().toLower().split(' ', Qt::SkipEmptyParts);
    QString are;
    QList<QPair<QString, QString>> clips;
    const auto offer = [&](const QString& name, const QString& detail) {
        if (!std::all_of(words.begin(), words.end(), [&](const QString& word) { return (name + ' ' + detail).contains(word, Qt::CaseInsensitive); })) return;
        clips.push_back({ name, detail });
        are += name + ' ' + detail + '\n';
    };
    if (m_graph.Clips().empty()) for (const Workspace::Clip& clip : m_workspace.Clips()) offer(clip.name, QString::number(clip.length, 'f', 2));
    else for (const Json& clip : m_graph.Clips()) offer(Text(clip, "name"), GraphEdit::ClipDetail(clip));
    if (are == m_clipsAre) return;
    m_clipsAre = are;
    m_clipList->clear();
    for (const auto& [name, detail] : clips) (new QListWidgetItem(name, m_clipList))->setData(RowPainter::Detail, detail);
}

// ---------------------------------------------------------------------------------------------------------------------

void GraphScreen::TreeMenu(const QPoint& at)
{
    const int row = m_tree->row(m_tree->itemAt(at));
    if (row < 0 || row >= m_rows.size()) { AddPart(); return; }
    const GraphEdit::View view = m_rows[row].view;
    const bool function = !view.function.isEmpty() && view.steps.isEmpty() && !view.IsFile(), fresh = view.IsSpace() && m_graph.IsNewSpace(view.space);
    if ((!function && !view.IsFile()) || m_graph.ComesFromParent(view)) return;

    QMenu menu;
    if (function && m_graph.IsChild())
    {
        menu.addAction("Open in " + m_graph.ParentName(), this, [this, view] { emit GraphAsked(m_graph.ParentPath(), view.function); });
        menu.addAction("Back to that of " + m_graph.ParentName(), this, [this, view] { m_graph.DropOverride(view.function); });
        menu.exec(m_tree->viewport()->mapToGlobal(at));
        return;
    }
    if (m_graph.ReplacesParents(view))
    {
        menu.addAction("Back to that of " + m_graph.ParentName(), this, [this, view] { m_graph.RemoveFile(view); });
        menu.exec(m_tree->viewport()->mapToGlobal(at));
        return;
    }
    if (!view.IsSpace() || fresh) menu.addAction("Rename", this, [this, row] {
        const QSignalBlocker quiet(m_tree);
        m_tree->item(row)->setFlags(m_tree->item(row)->flags() | Qt::ItemIsEditable);
        m_tree->editItem(m_tree->item(row));
    });
    menu.addAction("Delete", this, [this, view, function] { function ? m_graph.RemoveFunction(view.function) : m_graph.RemoveFile(view); });
    menu.exec(m_tree->viewport()->mapToGlobal(at));
}

void GraphScreen::NameNew(const GraphEdit::View& view)
{
    m_graph.Show(view);
    FillTree();
    const int row = m_tree->currentRow();
    if (row < 0) return;
    const QSignalBlocker quiet(m_tree);
    m_tree->item(row)->setFlags(m_tree->item(row)->flags() | Qt::ItemIsEditable);
    m_tree->editItem(m_tree->item(row));
}

void GraphScreen::AddPart()
{
    if (!m_graph.IsOpen()) return;
    QList<ListEntry> parts{
        { "Blend space", QString(), [this] { NameNew({ {}, {}, m_graph.AddSpace("blend") }); } },
        { "Montage", QString(), [this] { NameNew({ {}, {}, {}, m_graph.AddMontage("montage") }); } },
    };
    if (!m_graph.IsChild()) parts.prepend({ "Function", QString(), [this] { NameNew({ m_graph.AddFunction("Function"), {}, {} }); } });
    ListPopup::Open(m_add, parts, false, 160, ListPopup::Side::Below, true);
}

// It is selected, with its name ready to be typed.
void GraphScreen::AddVariable()
{
    QList<ListEntry> types;
    for (const auto& [type, says] : { std::pair("bool", "yes or no"), std::pair("float", "number"), std::pair("int", "whole number"), std::pair("vec2", "x, y"), std::pair("vec3", "x, y, z"),
        std::pair("enum", "one of several"), std::pair("clip", ""), std::pair("blend space", "") })
        types.push_back({ Capital(type), says, [this, type = QString(type)] {
            m_graph.AddVariable(type);
            QTimer::singleShot(0, this, [this] { m_scroll->verticalScrollBar()->setValue(m_scroll->verticalScrollBar()->maximum()); });
            m_panel->Rename();
        } });
    ListPopup::Open(m_addVariable, types, false, 210, ListPopup::Side::Below, true);
}

void GraphScreen::VariableMenu(const QString& name, const QPoint& globalPoint)
{
    m_graph.Select({ { GraphEdit::Item::Kind::Variable, name } });
    QMenu menu;
    if (m_graph.IsChild())
    {
        const GraphEdit::Item item{ GraphEdit::Item::Kind::Variable, name };
        menu.addAction("Back to that of " + m_graph.ParentName(), this, [this, item] { m_graph.Reset({}, { item }, "default"); })->setEnabled(m_graph.IsOwn({}, item, "default"));
        menu.exec(globalPoint);
        return;
    }
    menu.addAction("Rename", this, [this] { m_panel->Rename(); });
    menu.addAction("Move up", this, [this, name] { m_graph.MoveVariable(name, -1); });
    menu.addAction("Move down", this, [this, name] { m_graph.MoveVariable(name, 1); });
    menu.addSeparator();
    menu.addAction("Delete", this, [this, name] { m_graph.RemoveVariable(name); });
    menu.exec(globalPoint);
}

// Its name is ready to be typed.
void GraphScreen::NameSlot(const QString& name)
{
    FillSlots();
    const int row = int(m_graph.NamesOf("slot").indexOf(name));
    if (row < 0) return;
    const QSignalBlocker quiet(m_slots);
    m_slots->item(row)->setFlags(m_slots->item(row)->flags() | Qt::ItemIsEditable);
    m_slots->scrollToItem(m_slots->item(row));
    m_slots->editItem(m_slots->item(row));
}

void GraphScreen::SlotMenu(const QPoint& at)
{
    const QListWidgetItem* item = m_slots->itemAt(at);
    if (!item) return;
    const QString name = item->text();
    QMenu menu;
    if (m_graph.Shown().IsPose() && !m_graph.IsFixed(m_graph.Shown()) && !m_graph.UsedSlots().contains(name))
        menu.addAction("Add to the graph", this, [this, name] { m_graph.AddNode("Slot", m_canvas->Middle(), { { "name", name.toStdString() } }); });
    menu.addAction("Rename", this, [this, name] { NameSlot(name); });
    menu.addAction("Delete", this, [this, name] { m_graph.RemoveSlot(name); });
    menu.exec(m_slots->viewport()->mapToGlobal(at));
}

// The models of the game that the graph is in. The one it was made for is named, whichever runs it.
void GraphScreen::PickModel()
{
    const QString made = GraphEdit::ModelOf(m_graph.Path());
    QList<ListEntry> entries;
    for (const Workspace::Model& model : Workspace::FindModels())
    {
        if (Workspace::GameOf(model.path) != m_workspace.GameFolder()) continue;
        ListEntry entry{ model.name, model.path == made ? "made for it" : QString(), [this, path = model.path] { if (path != m_workspace.ModelPath()) emit ModelPicked(path); }, false, model.path, !model.hasMeta };
        model.path == made ? entries.prepend(entry) : entries.push_back(entry);
    }
    ListPopup::Open(m_model, entries, true, 300, ListPopup::Side::Above, true, m_workspace.Name());
}

QList<ListEntry> GraphScreen::Commands()
{
    QList<ListEntry> all;
    if (!m_workspace.IsShown() || !m_graph.IsOpen()) return all;
    all.push_back({ "Show everything", "A", [this] { m_graph.Select({}); m_canvas->ShowAll(); } });
    if (m_graph.CanCompare()) all.push_back({ m_graph.Compares() ? "Hide the old animator" : "Show the old animator beside it", QString(), [this] { m_graph.SetCompares(!m_graph.Compares()); } });
    all.push_back({ "New child graph...", QString(), [this] { emit ChildAsked(); } });
    if (m_graph.IsChild()) all.push_back({ "Open " + m_graph.ParentName(), "parent", [this] { emit GraphAsked(m_graph.ParentPath()); } });
    for (const GraphEdit::Row& row : m_graph.Tree())
        all.push_back({ row.name, "open", [this, view = row.view] { m_graph.Show(view); } });
    for (const GraphEdit::Place& place : m_graph.Places())
    {
        ListEntry entry{ place.title, place.detail, [this, place] { m_graph.Go(place); } };
        entry.words = place.words;
        entry.onlyFound = true;
        all.push_back(entry);
    }
    for (const QString& name : m_graph.NamesOf("variable"))
    {
        ListEntry entry{ name, "variable", [this, name] { m_graph.Select({ { GraphEdit::Item::Kind::Variable, name } }); } };
        entry.onlyFound = true;
        all.push_back(entry);
    }
    for (ListEntry entry : m_canvas->Offers(m_canvas->Middle()))
    {
        if (entry.text == "Comment") entry.detail.clear();
        entry.group.clear();
        entry.detail = entry.detail.isEmpty() ? "add" : "add " + entry.detail.toLower();
        entry.onlyFound = true;
        all.push_back(entry);
    }
    return all;
}
