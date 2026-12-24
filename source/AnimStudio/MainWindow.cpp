#include "MainWindow.h"

#include "BodyScreen.h"
#include "ClipsScreen.h"
#include "GraphScreen.h"
#include "ListPopup.h"
#include "ModelView.h"
#include "Theme.h"
#include "Widgets.h"

#include <QApplication>
#include <QCloseEvent>
#include <QDir>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QLabel>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QSettings>
#include <QShortcut>
#include <QStackedWidget>
#include <QToolTip>
#include <QVBoxLayout>

namespace
{
    // The dot of a file with changes that are not saved.
    class Dot : public QWidget
    {
    public:
        Dot() { setFixedSize(7, 7); setToolTip("Not saved (Ctrl+S)"); }

    protected:
        void paintEvent(QPaintEvent*) override
        {
            QPainter p(this);
            p.setRenderHint(QPainter::Antialiasing);
            p.setPen(Qt::NoPen);
            p.setBrush(Theme::Text);
            p.drawEllipse(rect());
        }
    };
}

MainWindow::MainWindow(QWidget* parent) : QWidget(parent)
{
    setAcceptDrops(true);
    setMinimumSize(1100, 640);
    resize(1600, 940);

    auto* down = new QVBoxLayout(this);
    down->setContentsMargins(0, 0, 0, 0);
    down->setSpacing(0);
    down->addWidget(MakeTop());
    auto* line = new QWidget;
    line->setFixedHeight(1);
    line->setStyleSheet("background:" + Theme::Edge.name());
    down->addWidget(line);

    m_view = new ModelView(m_workspace);
    m_clips = new ClipsScreen(m_workspace, m_view);
    m_body = new BodyScreen(m_workspace, m_view);
    m_graphs = new GraphScreen(m_workspace, m_graph, m_view);
    m_screens = new QStackedWidget;
    m_screens->addWidget(m_clips);
    m_screens->addWidget(m_body);
    m_screens->addWidget(m_graphs);
    m_body->TakeView();
    m_screens->setCurrentWidget(m_body);
    down->addWidget(m_screens, 1);
    connect(&m_workspace.Host(), &PreviewHost::Promoted, this, [this](PreviewProcess* process) { m_view->Attach(process->Id()); });

    connect(&m_workspace, &Workspace::Changed, this, &MainWindow::Refresh);
    connect(&m_workspace, &Workspace::Said, this, &MainWindow::Say);
    connect(&m_graph, &GraphEdit::Changed, this, &MainWindow::Refresh);
    connect(&m_graph, &GraphEdit::Said, this, &MainWindow::Say);
    connect(m_graphs, &GraphScreen::ClipAsked, this, [this](const QString& clip) {
        if (std::none_of(m_workspace.Clips().begin(), m_workspace.Clips().end(), [&](const Workspace::Clip& own) { return own.name == clip; }))
        {
            for (const Json& each : m_graph.Clips()) if (Text(each, "name") == clip) Say(QString("\"%1\" is a clip of %2").arg(clip, Text(each, "from").section('/', -1)));
            return;
        }
        m_workspace.SetClip(clip);
        ShowScreen(Workspace::Screen::Clips);
    });
    connect(m_graphs, &GraphScreen::NewAsked, this, [this] { AskNewGraph(); });
    connect(m_graphs, &GraphScreen::ChildAsked, this, [this] { AskNewGraph(true); });
    connect(m_graphs, &GraphScreen::GraphAsked, this, [this](const QString& path, const QString& function) {
        m_travels = true;                                   // one step to go back, not two
        Open(path);
        if (!function.isEmpty() && m_graph.Path() == path && m_graph.Exists({ function, {}, {} })) m_graph.Show({ function, {}, {} });
        m_travels = false;
        Refresh();
    });
    connect(m_graphs, &GraphScreen::OpenAsked, this, &MainWindow::PickGraph);
    connect(m_graphs, &GraphScreen::ModelPicked, this, &MainWindow::Open);

    qApp->installEventFilter(new EndsTyping(this));
    qApp->installEventFilter(this);
    const auto key = [this](const QKeySequence& keys, auto run) { connect(new QShortcut(keys, this), &QShortcut::activated, this, run); };
    key(QKeySequence::Save, [this] { Save(); });
    key(QKeySequence::Undo, [this] { Undo(); });
    key(Qt::CTRL | Qt::Key_Y, [this] { Redo(); });
    key(Qt::CTRL | Qt::SHIFT | Qt::Key_Z, [this] { Redo(); });
    key(Qt::CTRL | Qt::Key_P, [this] { Search(); });
    key(QKeySequence::Open, [this] { PickFile(); });
    key(Qt::ALT | Qt::Key_Left, [this] { Travel(true); });
    key(Qt::ALT | Qt::Key_Right, [this] { Travel(false); });
    key(Qt::CTRL | Qt::Key_Tab, [this] { ShowScreen(Workspace::Screen((int(m_workspace.Shown()) + 1) % 3)); });
    key(Qt::CTRL | Qt::SHIFT | Qt::Key_Tab, [this] { ShowScreen(Workspace::Screen((int(m_workspace.Shown()) + 2) % 3)); });
    key(Qt::CTRL | Qt::Key_1, [this] { ShowScreen(Workspace::Screen::Clips); });
    key(Qt::CTRL | Qt::Key_2, [this] { ShowScreen(Workspace::Screen::Body); });
    key(Qt::CTRL | Qt::Key_3, [this] { ShowScreen(Workspace::Screen::Graph); });

    const QString last = QSettings().value("screen", "body").toString();
    if (last == "clips") ShowScreen(Workspace::Screen::Clips);
    if (last == "graph") ShowScreen(Workspace::Screen::Graph);
    m_clips->SetSizes(QSettings().value("timeline").toByteArray());
    m_graphs->SetSizes(QSettings().value("graph sizes").toByteArray());
    const QByteArray place = QSettings().value("window").toByteArray();
    if (!place.isEmpty()) restoreGeometry(place);
    Refresh();
}

QWidget* MainWindow::MakeTop()
{
    auto* top = new QWidget;
    top->setFixedHeight(47);
    auto* line = new QGridLayout(top);
    line->setContentsMargins(10, 0, 10, 0);
    line->setHorizontalSpacing(0);
    line->setColumnStretch(0, 1);
    line->setColumnStretch(2, 1);

    auto* left = new QHBoxLayout;
    left->setSpacing(8);
    m_file = new PickButton(false);
    m_file->SetStrong(true);
    m_file->SetWidest(360);
    m_unsaved = new Dot;
    m_back = new IconButton("back", "Back (Alt+Left)");
    m_forward = new IconButton("forward", "Forward (Alt+Right)");
    left->addWidget(m_back);
    left->addWidget(m_forward);
    left->addSpacing(4);
    left->addWidget(m_file);
    left->addWidget(m_unsaved);
    m_game = new QLabel;
    m_game->setStyleSheet("color:" + Theme::Faint.name());
    left->addWidget(m_game);
    left->addStretch();
    line->addLayout(left, 0, 0);

    m_mode = new Segment({ "Clips", "Body", "Graph" });
    m_mode->SetCurrent(1);
    m_mode->SetAvailable(0, true, "Ctrl+1");
    m_mode->SetAvailable(1, true, "Ctrl+2");
    m_mode->SetAvailable(2, true, "Ctrl+3");
    line->addWidget(m_mode, 0, 1);

    auto* right = new QHBoxLayout;
    right->setSpacing(8);
    m_mistakes = new IconButton("warn", "Mistakes", 28, 17);
    m_mistakes->SetInk(Theme::Bad);
    m_undo = new IconButton("undo", "Undo (Ctrl+Z)");
    m_redo = new IconButton("redo", "Redo (Ctrl+Y)");
    m_search = new IconButton("find", "Search (Ctrl+P)");
    right->addStretch();
    right->addWidget(m_mistakes);
    right->addWidget(m_undo);
    right->addWidget(m_redo);
    right->addWidget(m_search);
    line->addLayout(right, 0, 2);

    connect(m_mode, &Segment::Picked, this, [this](int index) { ShowScreen(Workspace::Screen(index)); });
    connect(m_back, &QAbstractButton::clicked, this, [this] { Travel(true); });
    connect(m_forward, &QAbstractButton::clicked, this, [this] { Travel(false); });
    connect(m_file, &QAbstractButton::clicked, this, &MainWindow::PickFile);
    connect(m_mistakes, &QAbstractButton::clicked, this, &MainWindow::ShowMistakes);
    connect(m_undo, &QAbstractButton::clicked, this, &MainWindow::Undo);
    connect(m_redo, &QAbstractButton::clicked, this, &MainWindow::Redo);
    connect(m_search, &QAbstractButton::clicked, this, &MainWindow::Search);
    return top;
}

void MainWindow::ShowScreen(Workspace::Screen screen)
{
    if (screen == m_workspace.Shown()) return;
    if (QWidget* typing = QApplication::focusWidget()) typing->clearFocus();
    switch (screen)
    {
    case Workspace::Screen::Clips: m_clips->TakeView(); m_screens->setCurrentWidget(m_clips); break;
    case Workspace::Screen::Body: m_body->TakeView(); m_screens->setCurrentWidget(m_body); break;
    case Workspace::Screen::Graph: m_graphs->TakeView(); m_screens->setCurrentWidget(m_graphs); break;
    }
    m_mode->SetCurrent(int(screen));
    if (screen != Workspace::Screen::Graph) m_graph.SetActive(false);
    m_workspace.SetShown(screen);
    if (screen == Workspace::Screen::Graph) m_graph.SetActive(true);
    QSettings().setValue("screen", screen == Workspace::Screen::Clips ? "clips" : screen == Workspace::Screen::Body ? "body" : "graph");
    Refresh();
}

void MainWindow::Undo() { IsGraph() ? m_graph.Undo() : m_workspace.Undo(); }
void MainWindow::Redo() { IsGraph() ? m_graph.Redo() : m_workspace.Redo(); }

void MainWindow::Refresh()
{
    m_view->SetMessage(m_workspace.Trouble());
    const MetaFile& file = m_workspace.File();
    const QString name = IsGraph() ? m_graph.Name() : m_workspace.Name(), path = IsGraph() ? m_graph.Path() : m_workspace.ModelPath();
    m_file->SetKind(IsGraph() ? "graph" : "body");
    m_file->SetText(!name.isEmpty() ? name : IsGraph() ? "Open a graph" : "Open a model");
    m_file->setToolTip(QDir::toNativeSeparators(path));
    const bool changed = IsGraph() ? m_graph.IsChanged() : file.IsChanged();
    m_unsaved->setVisible(changed);

    // The folder a file is in says which game it is for, and that game runs the preview.
    const QString game = QFileInfo(m_workspace.GameFolder()).fileName();
    m_game->setText(game);
    m_game->setToolTip(QString("This file is in the GameData of %1, so the preview runs %1:\n%2").arg(game, QDir::toNativeSeparators(m_workspace.GameProgram())));
    setWindowTitle(name.isEmpty() ? "Anim Studio" : QString("%1%2 - Anim Studio").arg(QFileInfo(path).fileName().section(".json", 0, 0), changed ? "*" : ""));

    const auto mistakes = IsGraph() ? m_graph.Mistakes().size() : m_workspace.Mistakes().size();
    m_mistakes->setVisible(mistakes > 0);
    m_mistakes->SetNumber(QString::number(mistakes));
    m_undo->setEnabled(IsGraph() ? m_graph.CanUndo() : file.CanUndo());
    m_redo->setEnabled(IsGraph() ? m_graph.CanRedo() : file.CanRedo());
    Note();
}

// ---------------------------------------------------------------------------------------------------------------------
// Back and forward

MainWindow::Place MainWindow::Here() const
{
    Place place;
    place.screen = m_workspace.Shown();
    place.model = m_workspace.ModelPath();
    if (place.screen == Workspace::Screen::Clips) place.clip = m_workspace.ClipName();
    if (place.screen == Workspace::Screen::Graph) { place.graph = m_graph.Path(); place.view = m_graph.Shown(); place.selected = m_graph.Selected(); }
    return place;
}

void MainWindow::Note()
{
    if (m_travels) return;
    const Place now = Here();
    if (!now.IsSame(m_here))
    {
        // What opens by itself, or is only passed while going through the list of clips, is no place to go back to.
        const bool sameScreen = now.screen == m_here.screen;
        const bool opened = m_here.model.isEmpty() || (sameScreen && ((IsGraph() && m_here.graph.isEmpty()) || (now.screen == Workspace::Screen::Clips && m_here.clip.isEmpty() && now.model == m_here.model)));
        const bool passed = sameScreen && now.screen == Workspace::Screen::Clips && m_since.isValid() && m_since.elapsed() < 700;
        if (!opened && !passed)
        {
            m_behind.push_back(m_here);
            if (m_behind.size() > 100) m_behind.removeFirst();
            m_ahead.clear();
        }
        m_since.start();
    }
    m_here = now;
    m_back->setEnabled(std::any_of(m_behind.begin(), m_behind.end(), [this](const Place& place) { return IsThere(place); }));
    m_forward->setEnabled(std::any_of(m_ahead.begin(), m_ahead.end(), [this](const Place& place) { return IsThere(place); }));
}

// It may have been deleted or renamed since.
bool MainWindow::IsThere(const Place& place) const
{
    if (place.IsSame(m_here)) return false;
    if (place.screen == Workspace::Screen::Graph) return place.graph == m_graph.Path() ? m_graph.Exists(place.view) : QFileInfo::exists(place.graph);
    if (place.model != m_workspace.ModelPath()) return QFileInfo::exists(place.model);
    if (place.screen == Workspace::Screen::Clips)
        return place.clip.isEmpty() || std::any_of(m_workspace.Clips().begin(), m_workspace.Clips().end(), [&](const Workspace::Clip& clip) { return clip.name == place.clip; });
    return true;
}

void MainWindow::Travel(bool back)
{
    QList<Place>& from = back ? m_behind : m_ahead;
    QList<Place>& to = back ? m_ahead : m_behind;
    while (!from.isEmpty() && !IsThere(from.last())) from.removeLast();
    if (from.isEmpty()) { Note(); return; }

    const Place place = from.last();
    const bool toGraph = place.screen == Workspace::Screen::Graph, otherGraph = toGraph && place.graph != m_graph.Path();
    const bool otherModel = place.model != m_workspace.ModelPath() && (otherGraph || !toGraph);
    if (!MayLeave(otherModel, otherGraph)) return;
    from.removeLast();
    to.push_back(m_here);

    m_travels = true;
    ShowScreen(place.screen);
    if (otherModel) OpenModel(place.model);
    if (place.screen == Workspace::Screen::Clips) m_workspace.SetClip(place.clip);
    if (toGraph)
    {
        if (otherGraph) m_graph.Open(place.graph);
        if (m_graph.Exists(place.view)) m_graph.Show(place.view);
        QList<GraphEdit::Item> selected;
        for (const GraphEdit::Item& item : place.selected) if (item.kind == GraphEdit::Item::Kind::Output || m_graph.ObjectOf(m_graph.Shown(), item)) selected.push_back(item);
        m_graph.Select(selected);
    }
    m_travels = false;
    m_here = Here();
    Refresh();
}

bool MainWindow::eventFilter(QObject* object, QEvent* event)
{
    const auto type = event->type();
    if (type != QEvent::MouseButtonPress && type != QEvent::MouseButtonDblClick && type != QEvent::MouseButtonRelease) return false;
    const Qt::MouseButton button = static_cast<QMouseEvent*>(event)->button();
    if (button != Qt::BackButton && button != Qt::ForwardButton) return false;
    const auto* widget = qobject_cast<QWidget*>(object);    // the window behind the widgets gets it first
    if (!widget || widget->window() != this) return false;
    if (type != QEvent::MouseButtonRelease) Travel(button == Qt::BackButton);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------

void MainWindow::OpenFromArguments(const QStringList& arguments)
{
    for (int i = 1; i < arguments.size(); ++i)
        if (!arguments[i].startsWith('-')) { Open(arguments[i]); return; }

    const QString model = QSettings().value("last").toString(), graph = QSettings().value("last graph").toString();
    const bool runs = QFileInfo::exists(graph) && Workspace::GameOf(graph) == Workspace::GameOf(model);
    if (QFileInfo::exists(model) && OpenModel(model) && runs) m_graph.Open(graph);
}

void MainWindow::Remember(const char* list, const QString& path)
{
    QSettings settings;
    settings.setValue(QString(list) == "recent" ? "last" : "last graph", path);
    QStringList recent = settings.value(list).toStringList();
    recent.removeAll(path);
    recent.prepend(path);
    settings.setValue(list, recent.mid(0, 8));
}

bool MainWindow::OpenModel(const QString& path)
{
    QString error;
    if (!m_workspace.Open(path, &error))
    {
        QMessageBox::warning(this, "Anim Studio", error);
        return false;
    }
    Remember("recent", m_workspace.ModelPath());
    return true;
}

bool MainWindow::OpenGraph(const QString& path, const QString& model)
{
    const bool other = !model.isEmpty() && model != m_workspace.ModelPath();
    if (!other && Workspace::GameOf(path) != m_workspace.GameFolder())
    {
        Say(QString("The model of %1 is not there").arg(QFileInfo(path).fileName()));
        return false;
    }
    if (!MayLeave(other, true) || (other && !OpenModel(model)) || !m_graph.Open(path)) return false;
    Remember("recent graphs", m_graph.Path());
    ShowScreen(Workspace::Screen::Graph);
    return true;
}

bool MainWindow::Open(const QString& asked)
{
    const QString path = QDir::fromNativeSeparators(QFileInfo(asked).absoluteFilePath());
    if (path.endsWith(".animgraph.json")) return OpenGraph(path, GraphEdit::ModelOf(path));

    // Another game cannot run the open graph: it goes too.
    const bool otherGame = m_graph.IsOpen() && Workspace::GameOf(path) != Workspace::GameOf(m_graph.Path());
    return MayLeave(true, otherGame) && OpenModel(path);
}

bool MainWindow::NewGraph(const QString& path, const QString& parent)
{
    if (!MayLeave(false, true)) return false;
    if (Workspace::GameOf(path).compare(m_workspace.GameFolder(), Qt::CaseInsensitive) != 0) { Say("A graph belongs in the GameData folder of the game"); return false; }
    if (!m_graph.Create(path, parent)) return false;
    Remember("recent graphs", m_graph.Path());
    ShowScreen(Workspace::Screen::Graph);
    return true;
}

void MainWindow::PickFile() { IsGraph() ? PickGraph(m_file) : PickModel(); }

void MainWindow::PickModel()
{
    const QStringList recent = QSettings().value("recent").toStringList();
    QList<ListEntry> entries;
    const QList<Workspace::Model> models = Workspace::FindModels();

    const auto entry = [this](const Workspace::Model& model) {
        return ListEntry{ model.name, model.game, [this, path = model.path] { Open(path); }, false, model.path, !model.hasMeta };
    };
    for (const QString& path : recent)
        for (const Workspace::Model& model : models)
            if (model.path == path) { entries.push_back(entry(model)); entries.last().onlyFound = false; }
    for (const Workspace::Model& model : models)
        if (!recent.contains(model.path)) entries.push_back(entry(model));
    entries.push_back({ "Browse...", QString(), [this] { Browse(); } });

    ListPopup::Open(m_file, entries, true, 380, ListPopup::Side::Below, false, m_workspace.Name());
}

// All graphs there are, the last ones first; beside each the model it was made for.
void MainWindow::PickGraph(QWidget* at)
{
    const QStringList recent = QSettings().value("recent graphs").toStringList();
    QList<GraphEdit::File> files = GraphEdit::FindFiles();
    std::stable_sort(files.begin(), files.end(), [&](const GraphEdit::File& a, const GraphEdit::File& b) {
        const auto place = [&](const GraphEdit::File& file) { const auto found = recent.indexOf(file.path); return found < 0 ? recent.size() : found; };
        return place(a) < place(b);
    });
    QList<ListEntry> entries;
    for (const GraphEdit::File& file : files)
        entries.push_back({ file.name, !file.parent.isEmpty() ? "child of " + GraphEdit::NameOf(file.parent) : file.model.isEmpty() ? file.game : QFileInfo(file.model).fileName(), [this, path = file.path] { if (path != m_graph.Path()) Open(path); }, false, file.path });
    if (m_workspace.IsShown()) entries.push_back({ "New graph...", QString(), [this] { AskNewGraph(); } });
    if (m_graph.IsOpen()) entries.push_back({ "New child of " + m_graph.Name() + "...", QString(), [this] { AskNewGraph(true); } });
    entries.push_back({ "Browse...", QString(), [this] { Browse(); } });
    ListPopup::Open(at, entries, true, 380, ListPopup::Side::Below, false, m_graph.Name());
}

// Beside the open graph, else beside the model it is for.
void MainWindow::AskNewGraph(bool child)
{
    const QString parent = child ? m_graph.Path() : QString(), name = child ? m_graph.Name() + "_child" : m_workspace.Name();
    const QString folder = QFileInfo(m_graph.IsOpen() ? m_graph.Path() : m_workspace.ModelPath()).path(), end = ".animgraph.json";
    QString path = folder + '/' + name + end;
    for (int i = 2; QFileInfo::exists(path); ++i) path = folder + '/' + name + QString::number(i) + end;
    path = QFileDialog::getSaveFileName(this, child ? "New child of " + m_graph.Name() : QString("New graph for %1 of %2").arg(m_workspace.Name(), QFileInfo(m_workspace.GameFolder()).fileName()), path, "Graphs (*.animgraph.json)");
    if (path.isEmpty()) return;
    if (!path.endsWith(end)) path = path.section(".json", 0, 0).section(".animgraph", 0, 0) + end;
    NewGraph(path, parent);
}

void MainWindow::Browse()
{
    const QString now = IsGraph() && m_graph.IsOpen() ? m_graph.Path() : m_workspace.ModelPath();
    const QString path = IsGraph() ? QFileDialog::getOpenFileName(this, "Open a graph", QFileInfo(now).path(), "Graphs (*.animgraph.json)")
        : QFileDialog::getOpenFileName(this, "Open a model", QFileInfo(now).path(), "Models (*.glb *.gltf *.fbx *.skmm)");
    if (!path.isEmpty()) Open(path);
}

// The body and the clips are one file, the graph and its blend spaces others: all that changed are written.
bool MainWindow::Save(bool model, bool graph)
{
    if (m_workspace.ModelPath().isEmpty()) return true;
    const auto replace = [this](const QString& name) {
        return QMessageBox::question(this, "Anim Studio", QString("%1 was changed by another program. Replace it?").arg(name), QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes;
    };
    QString error;
    if (model && (m_workspace.File().IsChanged() || !m_graph.IsChanged()))
    {
        if (m_workspace.File().ChangedOnDisk() && !replace(QFileInfo(m_workspace.File().Path()).fileName())) return false;
        if (!m_workspace.Save(&error)) { QMessageBox::warning(this, "Anim Studio", error); return false; }
    }
    if (graph && m_graph.IsChanged())
    {
        if (m_graph.ChangedOnDisk() && !replace("The graph")) return false;
        if (!m_graph.Save(&error)) { QMessageBox::warning(this, "Anim Studio", error); return false; }
    }
    return true;
}

bool MainWindow::MayLeave(bool model, bool graph)
{
    model = model && m_workspace.File().IsChanged();
    graph = graph && m_graph.IsChanged();
    if (!model && !graph) return true;
    QStringList names;
    if (model) names.push_back("the model " + m_workspace.Name());
    if (graph) names.push_back("the graph " + m_graph.Name());
    const auto answer = QMessageBox::question(this, "Anim Studio", QString("Save the changes to %1?").arg(names.join(" and ")),
        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Save);
    return answer == QMessageBox::Discard || (answer == QMessageBox::Save && Save(model, graph));
}

void MainWindow::ShowMistakes()
{
    QList<ListEntry> entries;
    if (IsGraph())
        for (const GraphEdit::Mistake& mistake : m_graph.Mistakes())
            entries.push_back({ m_graph.PlaceOf(mistake), mistake.message, [this, mistake] { m_graph.ShowMistake(mistake); } });
    else for (const Workspace::Mistake& mistake : m_workspace.Mistakes())
        entries.push_back({ !mistake.clip.isEmpty() ? mistake.clip : mistake.part.isEmpty() ? "Body" : mistake.part, mistake.message, [this, mistake] {
            ShowScreen(mistake.clip.isEmpty() ? Workspace::Screen::Body : Workspace::Screen::Clips);
            if (!mistake.clip.isEmpty()) { m_workspace.SetClip(mistake.clip); return; }
            if (m_workspace.Part(mistake.part) == nullptr)
            {
                if (!mistake.part.isEmpty()) Say(QString("%1 has no part. Add one from the search (Ctrl+P).").arg(mistake.part));
                return;
            }
            if (!m_workspace.IsTesting()) m_workspace.SetTool(mistake.kind == "clip beyond limit" ? "limits" : "size");
            m_workspace.Select(mistake.part);
            m_workspace.FrameSelected();
        } });
    ListPopup::Open(m_mistakes, entries, false, 540, ListPopup::Side::Below, true);
}

void MainWindow::Search()
{
    ListPopup::Open(m_search, IsGraph() ? m_graphs->Commands() : m_workspace.Shown() == Workspace::Screen::Clips ? m_clips->Commands() : m_body->Commands(), true, 420, ListPopup::Side::Below, true);
}

void MainWindow::Say(const QString& message)
{
    const QWidget* view = m_view;
    QToolTip::showText(view->mapToGlobal(QPoint(view->width() / 2 - 120, view->height() - 60)), message.left(1).toUpper() + message.mid(1), nullptr, QRect(), 5000);
}

// ---------------------------------------------------------------------------------------------------------------------

void MainWindow::closeEvent(QCloseEvent* e)
{
    if (!MayLeave(true, true)) { e->ignore(); return; }
    QSettings().setValue("window", saveGeometry());
    QSettings().setValue("timeline", m_clips->Sizes());
    QSettings().setValue("graph sizes", m_graphs->Sizes());
    e->accept();
}

// Back from another program: a file that it changed is read again, unless there are changes here.
void MainWindow::changeEvent(QEvent* e)
{
    QWidget::changeEvent(e);
    if (e->type() != QEvent::ActivationChange || !isActiveWindow() || m_workspace.ModelPath().isEmpty()) return;
    QString error;
    if (!m_workspace.File().IsChanged() && m_workspace.File().ChangedOnDisk() && !m_workspace.Reload(&error)) Say(error);
    if (m_graph.IsOpen() && !m_graph.IsChanged() && m_graph.ChangedOnDisk() && !m_graph.Reload(&error)) Say(error);
}

void MainWindow::dragEnterEvent(QDragEnterEvent* e)
{
    if (e->mimeData()->hasUrls()) e->acceptProposedAction();
}

void MainWindow::dropEvent(QDropEvent* e)
{
    const QList<QUrl> urls = e->mimeData()->urls();
    if (!urls.isEmpty() && urls.first().isLocalFile()) Open(urls.first().toLocalFile());
}
