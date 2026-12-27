#include "GraphEdit.h"

#include "GraphPaint.h"

#include "PreviewProcess.h"
#include "Workspace.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSaveFile>

#include <algorithm>

namespace
{
    constexpr int MostSteps = 300;
    const QString GraphEnd = ".animgraph.json", SpaceEnd = ".blendspace.json", MetaEnd = ".skmm";
    const Json Nothing;
    const Json NoList = Json::array();

    std::string S(const QString& text) { return text.toStdString(); }

    QByteArray ReadAll(const QString& path)
    {
        QFile file(path);
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    }

    // One line for every value, so that a change is one changed line; lists of plain values stay on theirs.
    void Write(const Json& value, int depth, QByteArray& out)
    {
        const auto plain = [](const Json& list) { return std::none_of(list.begin(), list.end(), [](const Json& each) { return each.is_structured(); }); };
        const auto text = [](const Json& each) { return QByteArray::fromStdString(each.dump(-1, ' ', false, Json::error_handler_t::replace)); };
        if (!value.is_structured() || value.empty()) { out += text(value); return; }
        if (value.is_array() && plain(value))
        {
            out += '[';
            for (size_t i = 0; i < value.size(); ++i) out += (i ? ", " : "") + text(value[i]);
            out += ']';
            return;
        }
        const QByteArray in(depth + 1, '\t');
        out += value.is_array() ? "[\n" : "{\n";
        bool first = true;
        for (const auto& [key, each] : value.items())
        {
            if (!first) out += ",\n";
            first = false;
            out += in;
            if (value.is_object()) out += text(Json(key)) + ": ";
            Write(each, depth + 1, out);
        }
        out += '\n' + QByteArray(depth, '\t') + (value.is_array() ? ']' : '}');
    }

    // Where the parts of a montage are in it.
    const char* ListOf(GraphEdit::Item::Kind kind)
    {
        using Kind = GraphEdit::Item::Kind;
        return kind == Kind::Clip ? "clips" : kind == Kind::Section ? "sections" : kind == Kind::Event ? "animationEvents" : kind == Kind::Range ? "ranges" : nullptr;
    }

    Json* Find(Json& list, const char* key, const QString& name)
    {
        if (!list.is_array()) return nullptr;
        for (Json& each : list)
            if (Text(each, key) == name) return &each;
        return nullptr;
    }

    Json* NodesOf(Json& graph)
    {
        if (!graph.is_object()) return nullptr;
        if (!graph.contains("nodes") || !graph["nodes"].is_array()) graph["nodes"] = Json::array();
        return &graph["nodes"];
    }

    // As reading it would leave it: with a list of nodes everywhere, and a graph in every state.
    void Complete(Json& graph)
    {
        Json* nodes = NodesOf(graph);
        if (!nodes) return;
        for (Json& node : *nodes)
            if (node.contains("states") && node["states"].is_array())
                for (Json& state : node["states"])
                {
                    if (!state.contains("pose") || !state["pose"].is_object()) state["pose"] = { { "nodes", Json::array() }, { "output", "" } };
                    Complete(state["pose"]);
                }
    }

    void CompleteAll(Json& root)
    {
        if (root.contains("graph")) Complete(root["graph"]);
        if (root.contains("functions") && root["functions"].is_object()) for (auto& [name, graph] : root["functions"].items()) Complete(graph);
    }

    // The wires that lead into a node: every pose input, and every value that is wired.
    void ForWires(Json& node, const Json& fields, const std::function<void(Json& holder, const std::string& key, bool pose)>& visit)
    {
        for (const Json& field : fields)
        {
            const std::string name = field.value("name", std::string()), type = field.value("type", std::string());
            const auto found = node.find(name);
            if (found == node.end()) continue;
            if (type == "list" && found->is_array())
            {
                for (Json& each : *found) if (each.is_object()) ForWires(each, field["fields"], visit);
            }
            else if (type == "struct" && found->is_object()) ForWires(*found, field["fields"], visit);
            else if (field.value("kind", std::string()) == "pose") { if (found->is_string()) visit(node, name, true); }
            else if (found->is_object() && found->contains("node")) visit(node, name, false);
        }
    }
}

namespace
{
    // The expressions in a node, also those of its rules.
    void ForTexts(Json& node, const Json& fields, const std::function<void(Json& text, const QString& type)>& visit)
    {
        for (const Json& field : fields)
        {
            const QString type = Text(field, "type"), kind = Text(field, "kind");
            const auto found = node.find(field.value("name", std::string()));
            if (found == node.end()) continue;
            if (type == "list" && found->is_array()) { for (Json& each : *found) if (each.is_object()) ForTexts(each, field["fields"], visit); }
            else if (type == "struct" && found->is_object()) ForTexts(*found, field["fields"], visit);
            else if (found->is_string() && (kind == "pin" || kind == "rule" || type == "text")) visit(*found, type);
        }
    }

    void ForBones(Json& node, const Json& fields, const std::function<void(Json& bone)>& visit)
    {
        for (const Json& field : fields)
        {
            const QString type = Text(field, "type");
            const auto found = node.find(field.value("name", std::string()));
            if (found == node.end()) continue;
            if (type == "list" && found->is_array()) { for (Json& each : *found) if (each.is_object()) ForBones(each, field["fields"], visit); }
            else if (type == "struct" && found->is_object()) ForBones(*found, field["fields"], visit);
            else if (type == "bone" && found->is_string()) visit(*found);
        }
    }

    // What a value is as long as nobody says it.
    Json StartOf(const QString& type, const Json& entries)
    {
        if (type == "bool") return false;
        if (type == "vec2") return Json({ 0, 0 });
        if (type == "vec3") return Json({ 0, 0, 0 });
        if (type == "enum") return entries.empty() ? Json("") : entries[0];
        return type == "clip" || type == "blend space" ? Json() : Json(0);
    }

    // The first name of a new variable or input of a type.
    QString FirstNameOf(const QString& type)
    {
        return type.isEmpty() ? "Pose" : type == "bool" ? "isOn" : type == "enum" ? "choice" : type == "clip" ? "clip" : type == "blend space" ? "space" : type.startsWith("vec") ? "vector" : "value";
    }

    // A word of an expression replaced by another one; what is in quotes or after a point is something else.
    QString Replaced(const QString& text, const QString& word, const QString& by)
    {
        static const QRegularExpression parts("\"[^\"]*\"|'[^']*'|\\.?[A-Za-z_][A-Za-z0-9_]*");
        QString result;
        int at = 0;
        for (auto each = parts.globalMatch(text); each.hasNext();)
        {
            const QRegularExpressionMatch match = each.next();
            if (match.captured() != word) continue;
            result += text.mid(at, match.capturedStart() - at) + by;
            at = int(match.capturedEnd());
        }
        return result + text.mid(at);
    }
}

namespace
{
    // Of a slot or a montage.
    bool IsName(const QString& name)
    {
        static const QRegularExpression fits("^[A-Za-z0-9_][A-Za-z0-9_ -]*$");
        return fits.match(name).hasMatch();
    }
}

GraphEdit::Meta GraphEdit::ReadMeta(const QString& path)
{
    Meta meta;
    const Json file = Json::parse(ReadAll(path).toStdString(), nullptr, false);
    if (!file.is_object()) return meta;
    for (const Json& slot : file.value("slots", NoList)) if (slot.is_string() && !meta.slotNames.contains(Text(slot))) meta.slotNames.push_back(Text(slot));
    for (Json montage : file.value("montages", NoList))
    {
        const QString name = Text(montage, "name");
        if (name.isEmpty() || meta.montages.contains(name)) continue;
        montage.erase("name");
        meta.montages.insert(name, std::move(montage));
    }
    return meta;
}

GraphEdit::GraphEdit(Workspace& workspace, QObject* parent) : QObject(parent), m_workspace(workspace)
{
    connect(&workspace, &Workspace::Changed, this, [this] {
        if (m_model != m_workspace.ModelPath()) OtherModel();
        if (m_played != m_workspace.IsPlaying())
        {
            m_played = !m_played;
            if (m_played) ReleaseMontage();
        }
        if (m_ready == m_workspace.IsShown()) return;
        m_ready = !m_ready;
        m_running = false;
        if (m_ready) Send();
    });
    connect(&workspace.Host(), &PreviewHost::Promoted, this, [this] {
        m_ready = m_workspace.IsShown();
        m_told = nullptr;
        m_running = false;
        if (m_active) Send();
    });
    m_tick.setInterval(50);
    connect(&m_tick, &QTimer::timeout, this, &GraphEdit::Tick);
}

// ---------------------------------------------------------------------------------------------------------------------
// The files

QString GraphEdit::Folder() const { return QFileInfo(m_path).path() + '/'; }
QString GraphEdit::Name() const { return NameOf(m_path); }
QString GraphEdit::NameOf(const QString& path) { return path.endsWith(GraphEnd) ? QFileInfo(path).fileName().chopped(GraphEnd.size()) : QFileInfo(path).fileName(); }

QString GraphEdit::ParentOf(const QString& path)
{
    const QString game = Workspace::GameOf(path) + '/';
    const std::string parent = ChildGraph::ParentOf(Json::parse(ReadAll(path).toStdString(), nullptr, false), S(QFileInfo(path).path().mid(game.size()) + '/'));
    return parent.empty() ? QString() : game + QString::fromStdString(parent);
}

QList<GraphEdit::File> GraphEdit::FindFiles()
{
    QList<File> found;
    for (const QString& game : Workspace::Games())
    {
        QDirIterator files(game + "/GameData", { "*" + GraphEnd }, QDir::Files, QDirIterator::Subdirectories);
        while (files.hasNext())
        {
            const QString path = files.nextFileInfo().filePath();
            found.push_back({ path, QFileInfo(path).fileName().chopped(GraphEnd.size()), QFileInfo(game).fileName(), ModelOf(path), ParentOf(path) });
        }
    }
    std::sort(found.begin(), found.end(), [](const File& a, const File& b) { return a.name.compare(b.name, Qt::CaseInsensitive) < 0; });
    return found;
}

QString GraphEdit::ModelOf(const QString& path)
{
    QString model, at = path;
    for (int i = 0; i < 30 && model.isEmpty() && !at.isEmpty(); ++i, at = ParentOf(at)) model = Text(Json::parse(ReadAll(at).toStdString(), nullptr, false), "model");
    const QString whole = Workspace::GameOf(path) + '/' + model;
    return model.isEmpty() || !QFile::exists(whole) ? QString() : whole;
}

// The graph stays: it runs on the new one as soon as the preview has it. Only another game cannot run it.
void GraphEdit::OtherModel()
{
    m_model = m_workspace.ModelPath();
    m_running = false;
    m_now = Json::object();
    m_clips = Json::array();
    m_mistakes.clear();
    if (IsOpen() && Workspace::GameOf(m_path).compare(m_workspace.GameFolder(), Qt::CaseInsensitive) != 0) Close();
    else emit Changed();
}

void GraphEdit::Close()
{
    m_path.clear();
    m_state = m_saved = {};
    m_disk.clear();
    m_read.clear();
    m_undo.clear();
    m_redo.clear();
    m_muted.clear();
    m_mistakes.clear();
    m_set.clear();
    Settle();
}

bool GraphEdit::Read(const QString& path, State* into, QString* error) const
{
    const QByteArray text = ReadAll(path);
    into->graph = Json::parse(text.toStdString(), nullptr, false);
    if (!into->graph.is_object()) { *error = QString("%1 is not valid JSON.").arg(path); return false; }
    into->spaces.clear();
    for (const QFileInfo& file : QFileInfo(path).dir().entryInfoList({ "*" + SpaceEnd }, QDir::Files))
    {
        Json each = Json::parse(ReadAll(file.filePath()).toStdString(), nullptr, false);
        if (each.is_object()) into->spaces.insert(file.fileName().chopped(SpaceEnd.size()), std::move(each));
    }
    const Json file = into->graph;
    return !ChildGraph::IsChild(file) || ReadParent(path, file, into, error);
}

bool GraphEdit::ReadParent(const QString& path, const Json& file, State* into, QString* error) const
{
    const QString game = Workspace::GameOf(path) + '/';
    const std::string folder = S(QFileInfo(path).path().mid(game.size()) + '/'), own = S(path.mid(game.size())), parent = ChildGraph::ParentOf(file, folder);
    const auto read = [&game](const std::string& name) { return Json::parse(ReadAll(game + QString::fromStdString(name)).toStdString(), nullptr, false); };
    const ChildGraph::Whole whole = ChildGraph::Load(file, folder, read);
    if (!whole.problem.empty() || std::find(whole.files.begin(), whole.files.end(), own) != whole.files.end())
    {
        *error = whole.problem.empty() ? QString("%1 has %2 as a parent itself").arg(NameOf(QString::fromStdString(parent)), NameOf(path)) : NameOf(path) + ": " + QString::fromStdString(whole.problem);
        return false;
    }

    auto from = std::make_shared<State>();
    from->graph = ChildGraph::Load(read(parent), parent.substr(0, parent.find_last_of('/') + 1), read).graph;
    CompleteAll(from->graph);
    for (const std::string& each : whole.files) from->files.push_back(game + QString::fromStdString(each));
    for (const std::string& each : whole.models) from->models.push_back(QString::fromStdString(each));
    for (const std::string& each : whole.folders)
        for (const QFileInfo& beside : QDir(game + QString::fromStdString(each)).entryInfoList({ "*" + SpaceEnd }, QDir::Files))
        {
            const QString name = beside.fileName().chopped(SpaceEnd.size());
            Json content = from->spaces.contains(name) ? Json() : Json::parse(ReadAll(beside.filePath()).toStdString(), nullptr, false);
            if (!content.is_object()) continue;
            from->spaces.insert(name, std::move(content));
            from->files.push_back(beside.filePath());
        }

    into->parent = Text(file, "parent");
    into->graph = from->graph;
    into->lost = Json::array();
    for (const ChildGraph::Lost& each : ChildGraph::Apply(into->graph, file))
        into->lost.push_back({ { "function", each.function }, { "node", each.node }, { "field", each.field }, { "value", each.value }, { "message", each.message } });
    CompleteAll(into->graph);
    for (auto each = from->spaces.begin(); each != from->spaces.end(); ++each) if (!into->spaces.contains(each.key())) into->spaces.insert(each.key(), each.value());
    into->from = from;
    return true;
}

Json GraphEdit::FileOf(const State& state)
{
    if (!state.from) return state.graph;
    Json file = ChildGraph::Changes(state.from->graph, state.graph);
    file["parent"] = S(state.parent);
    for (const Json& each : state.lost) ChildGraph::Put(file, { each["function"], each["node"], each["field"], each["value"], {} });
    return file;
}

void GraphEdit::ReadBeside()
{
    m_disk.clear();
    m_disk.insert(m_path, ReadAll(m_path));
    for (const QString& name : m_saved.spaces.keys()) m_disk.insert(Folder() + name + SpaceEnd, ReadAll(Folder() + name + SpaceEnd));
    if (m_saved.from) for (const QString& file : m_saved.from->files) m_disk.insert(file, ReadAll(file));
    FindChildren();
}

void GraphEdit::FindChildren()
{
    m_children.clear();
    QDirIterator files(Workspace::GameOf(m_path) + "/GameData", { "*" + GraphEnd }, QDir::Files, QDirIterator::Subdirectories);
    while (files.hasNext())
        if (const QString path = files.nextFileInfo().filePath(); QDir::cleanPath(ParentOf(path)).compare(m_path, Qt::CaseInsensitive) == 0) m_children.push_back(path);
    m_children.sort(Qt::CaseInsensitive);
}

bool GraphEdit::Open(const QString& asked)
{
    const QString path = QDir::fromNativeSeparators(QFileInfo(asked).absoluteFilePath());
    State state;
    QString error;
    if (!Read(path, &state, &error)) { emit Said(error); return false; }
    if (path != m_path) m_set.clear();
    m_path = path;
    m_read.clear();
    m_state = m_saved = std::move(state);
    ReadBeside();
    m_undo.clear();
    m_redo.clear();
    m_view = {};
    m_selected.clear();
    m_muted.clear();
    m_mistakes.clear();
    m_running = false;
    Settle();
    return true;
}

bool GraphEdit::Reload(QString* error)
{
    State state;
    if (!Read(m_path, &state, error)) return false;
    m_read.clear();
    m_saved = state;
    ReadBeside();
    m_undo.clear();
    m_redo.clear();
    m_state = std::move(state);
    Settle();
    return true;
}

bool GraphEdit::Create(const QString& path, const QString& parent)
{
    const std::string model = S(m_model.mid(m_workspace.GameFolder().size() + 1));
    Json graph = { { "variables", Json::array() }, { "model", model },
        { "graph", { { "nodes", Json::array() }, { "output", "" }, { "outputAt", { 0, 0 } } } } };
    if (!parent.isEmpty())
    {
        graph = { { "parent", S(QFileInfo(parent).path() == QFileInfo(path).path() ? QFileInfo(parent).fileName() : parent.mid(Workspace::GameOf(parent).size() + 1)) } };
        if (const QString theirs = ModelOf(parent); !theirs.isEmpty() && theirs != m_model) graph["model"] = model;
    }
    QByteArray text;
    Write(graph, 0, text);
    text += '\n';
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(text) != text.size() || !file.commit())
    {
        emit Said(QString("%1 cannot be written: %2").arg(path, file.errorString()));
        return false;
    }
    return Open(path);
}

bool GraphEdit::Save(QString* error)
{
    if (!IsOpen()) return true;
    const auto write = [&](const QString& path, const Json& value) {
        QByteArray text;
        Write(value, 0, text);
        text += '\n';
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(text) != text.size() || !file.commit())
        {
            *error = QString("%1 cannot be written: %2").arg(path, file.errorString());
            return false;
        }
        m_disk.insert(path, text);
        return true;
    };
    const Json file = FileOf(m_state);
    if ((file != FileOf(m_saved) || !QFile::exists(m_path)) && !write(m_path, file)) return false;
    m_saved.graph = m_state.graph;
    m_saved.parent = m_state.parent;
    m_saved.from = m_state.from;
    m_saved.lost = m_state.lost;
    // First what is no longer there: a new name may differ from the old one only in capitals.
    for (const QString& name : m_saved.spaces.keys())
    {
        const QString path = Folder() + name + SpaceEnd;
        if (m_state.spaces.contains(name)) continue;
        if (QFile::exists(path) && !QFile::moveToTrash(path)) { *error = QString("%1 cannot be deleted").arg(path); return false; }
        m_disk.remove(path);
        m_saved.spaces.remove(name);
    }
    const QMap<QString, Json> theirs = m_state.from ? m_state.from->spaces : QMap<QString, Json>();
    for (auto each = m_state.spaces.cbegin(); each != m_state.spaces.cend(); ++each)
    {
        const QString path = Folder() + each.key() + SpaceEnd;
        const bool same = m_saved.spaces.contains(each.key()) && m_saved.spaces.value(each.key()) == each.value();
        if (theirs.contains(each.key()) && theirs.value(each.key()) == each.value())
        {
            // The one of the parent does: no file of its own.
            if (!same && QFile::exists(path) && !QFile::moveToTrash(path)) { *error = QString("%1 cannot be deleted").arg(path); return false; }
            m_disk.insert(path, ReadAll(path));
            m_saved.spaces.insert(each.key(), each.value());
            continue;
        }
        if (same && QFile::exists(path)) continue;
        if (!write(path, each.value())) return false;
        m_saved.spaces.insert(each.key(), each.value());
    }
    if (!SaveMetas(error)) return false;
    m_gesture.clear();
    emit Changed();
    return true;
}

bool GraphEdit::ChangedOnDisk() const
{
    for (auto file = m_disk.begin(); file != m_disk.end(); ++file)
        if (ReadAll(file.key()) != file.value()) return true;
    for (const QString& model : m_read.keys()) if (ReadMeta(MetaPath(model)) != MetaOf(m_saved, model)) return true;
    return false;
}

void GraphEdit::Together(const std::function<void()>& changes)
{
    static int serial = 0;
    m_together = QString("together %1").arg(++serial);
    changes();
    m_together.clear();
}

void GraphEdit::Apply(State next, const QString& ownGesture)
{
    const QString gesture = m_together.isEmpty() ? ownGesture : m_together;
    next.metas.removeIf([this](const std::pair<const QString&, Meta&>& each) { return each.second == Read(each.first); });
    if (next == m_state) return;
    if (next.from)
    {
        // What a child cannot say would be gone when it is opened again.
        Json again = next.from->graph;
        ChildGraph::Apply(again, ChildGraph::Changes(next.from->graph, next.graph));
        if (again != next.graph) { emit Said(QString("The nodes are those of %1. Open it to change them").arg(ParentName())); emit Changed(); return; }
    }
    if (gesture.isEmpty() || gesture != m_gesture)
    {
        m_undo.push_back({ m_state, m_view });
        if (m_undo.size() > MostSteps) m_undo.removeFirst();
    }
    m_redo.clear();
    m_gesture = gesture;
    m_state = std::move(next);
    Settle();
}

// The change is shown where it was made.
void GraphEdit::Went(QList<Step>& from, QList<Step>& to)
{
    if (from.isEmpty()) return;
    Step step = from.takeLast();
    to.push_back({ m_state, step.view });
    m_state = std::move(step.state);
    m_gesture.clear();
    if (m_view != step.view) { m_view = step.view; m_selected.clear(); }
    Settle();
}

void GraphEdit::Undo() { Went(m_undo, m_redo); }
void GraphEdit::Redo() { Went(m_redo, m_undo); }

void GraphEdit::Settle()
{
    ++m_version;
    m_montages.clear();
    m_slots.clear();
    for (const QString& model : ModelsOf(m_state))
    {
        const Meta& meta = MetaOf(m_state, model);
        for (const QString& slot : meta.slotNames) if (!m_slots.contains(slot)) m_slots.push_back(slot);
        for (auto each = meta.montages.cbegin(); each != meta.montages.cend(); ++each) if (!m_montages.contains(each.key())) m_montages.insert(each.key(), each.value());
    }
    FindChanges();
    if (!Exists(m_view)) m_view = {};
    for (int i = int(m_selected.size()) - 1; i >= 0; --i)
        if (m_selected[i].kind != Item::Kind::Output && !ObjectOf(m_view, m_selected[i])) m_selected.removeAt(i);
    Send();
    Follow();
    emit Changed();
}

// ---------------------------------------------------------------------------------------------------------------------
// A child graph

QString GraphEdit::ParentPath() const
{
    if (!IsChild()) return QString();
    return QDir::cleanPath(m_state.parent.startsWith("GameData/") ? Workspace::GameOf(m_path) + '/' + m_state.parent : Folder() + m_state.parent);
}

bool GraphEdit::Refuses(const View& view)
{
    if (!IsFixed(view)) return false;
    emit Said(QString(view.function.isEmpty() ? "The nodes are those of %1. Open it to change them" : "The nodes are those of %1. Open it to change them, or override %2").arg(ParentName(), view.function));
    return true;
}

bool GraphEdit::Overrides(const QString& function) const { return IsChild() && !function.isEmpty() && ChildGraph::IsOverride(m_state.graph, S(function)); }

QStringList GraphEdit::Overridable() const
{
    QStringList names;
    if (IsChild()) for (const auto& [name, graph] : Named(m_state.graph, "functions").items()) if (!Overrides(QString::fromStdString(name))) names.push_back(QString::fromStdString(name));
    return names;
}

void GraphEdit::Override(const QString& function)
{
    if (!IsChild() || Overrides(function)) return;
    const auto isIn = [&](const Own& own) { return own.view.function == function && !own.path.isEmpty(); };
    const auto values = std::count_if(m_changes.begin(), m_changes.end(), isIn);
    State next = m_state;
    ChildGraph::Override(next.graph, S(function), m_state.from->graph["functions"][S(function)]);
    m_selected.clear();
    Apply(std::move(next));
    if (values) emit Said(QString("The override calls %1 as it is in %2, without the values that were changed here").arg(function, ParentName()));
}

void GraphEdit::DropOverride(const QString& function)
{
    if (!Overrides(function)) return;
    State next = m_state;
    next.graph["functions"][S(function)] = m_state.from->graph["functions"][S(function)];
    Apply(std::move(next));
}

bool GraphEdit::ComesFromParent(const View& file) const
{
    return IsChild() && file.IsSpace() && m_state.from->spaces.contains(file.space) && !ReplacesParents(file);
}

bool GraphEdit::ReplacesParents(const View& file) const
{
    return IsChild() && file.IsSpace() && m_state.from->spaces.contains(file.space) && m_state.spaces.value(file.space) != m_state.from->spaces.value(file.space);
}

bool GraphEdit::IsOwn(const View& view, const Item& item, const QString& path) const
{
    const Json* object = ObjectOf(view, item);
    const Json* value = object ? At(*object, path) : nullptr;
    if (!IsFixed(view) && !(IsChild() && item.kind == Item::Kind::Variable)) return value && !value->is_null();
    const Json* before = Object(const_cast<State&>(*m_state.from), view, item);
    const Json* theirs = before ? At(*before, path) : nullptr;
    return value && theirs ? *value != *theirs : value != theirs;
}

void GraphEdit::Reset(const View& view, const QList<Item>& items, const QString& path)
{
    if (!IsFixed(view) && !(IsChild() && items.size() == 1 && items.first().kind == Item::Kind::Variable)) { Set(view, items, path, Json()); return; }
    Together([&] {
        for (const Item& item : items)
        {
            const Json* before = Object(const_cast<State&>(*m_state.from), view, item);
            const Json* theirs = before ? At(*before, path) : nullptr;
            Set(view, { item }, path, theirs ? *theirs : Json());
        }
    });
}

void GraphEdit::Reset(const Own& own)
{
    if (own.lost >= 0)
    {
        State next = m_state;
        if (own.lost < int(next.lost.size())) next.lost.erase(size_t(own.lost));
        Apply(std::move(next));
    }
    else if (!own.root.isEmpty()) SetRoot(S(own.root).c_str(), m_state.from->graph.value(S(own.root), Json()));
    else if (own.view.IsFile()) RemoveFile(own.view);
    else if (own.path.isEmpty()) DropOverride(own.view.function);
    else Reset(own.view, { own.item }, own.path);
}

void GraphEdit::SetParent(const QString& path)
{
    if (!IsChild() || path == ParentPath()) return;
    State next = m_state;
    if (path.isEmpty())
    {
        next.from.reset();
        next.parent.clear();
        ChildGraph::Detach(next.graph);
        next.lost = Json::array();
        Apply(std::move(next));
        return;
    }
    Json file = FileOf(m_state);
    file["parent"] = S(QFileInfo(path).path() == QFileInfo(m_path).path() ? QFileInfo(path).fileName() : path.mid(Workspace::GameOf(path).size() + 1));
    for (auto each = m_state.from->spaces.begin(); each != m_state.from->spaces.end(); ++each) if (next.spaces.value(each.key()) == each.value()) next.spaces.remove(each.key());
    QString error;
    if (!ReadParent(m_path, file, &next, &error)) { emit Said(error); emit Changed(); return; }
    for (const QString& each : next.from->files) if (!m_disk.contains(each)) m_disk.insert(each, ReadAll(each));
    Apply(std::move(next));
}

// Everything that the file says, with where it is.
void GraphEdit::FindChanges()
{
    m_changes.clear();
    m_own.clear();
    if (!IsChild()) return;
    const Json file = FileOf(m_state);
    for (int i = 0; i < int(m_state.lost.size()); ++i)
    {
        const Json& lost = m_state.lost[size_t(i)];
        const QString node = Text(lost, "node"), field = Text(lost, "field");
        Own own;
        own.lost = i;
        own.title = node.isEmpty() ? (field.isEmpty() ? Text(lost, "function") : field) : node + (field.isEmpty() ? "" : ", " + field);
        own.detail = Text(lost, "message");
        m_changes.push_back(own);
    }
    for (const auto& [key, title] : { std::pair("model", "Made with"), std::pair("skeleton", "Masks"), std::pair("clipsFrom", "Clips from other models"), std::pair("ground", "Preview ground") })
        if (file.contains(key)) { Own own; own.root = key; own.title = title; m_changes.push_back(own); }

    // The label of a value, and which entry of a list it is in.
    const auto labelOf = [](const Json& all, const QString& path, const QString& named) {
        const Json* fields = &all;
        QString label;
        for (const QString& step : path.split('.'))
        {
            if (!step.isEmpty() && step[0].isDigit()) continue;
            const Json* found = nullptr;
            for (const Json& field : *fields) if (Text(field, "name") == step) found = &field;
            if (!found) return step;
            label = Text(*found, "label");
            const auto same = std::count_if(fields->begin(), fields->end(), [&](const Json& field) { return Text(field, "label") == label; });
            if (const QString group = Text(*found, "group"); same > 1 && !group.isEmpty()) label = group + ' ' + label.toLower();
            if (found->contains("fields")) fields = &(*found)["fields"];
        }
        const QString entry = path.count('.') > 1 ? named.section('.', 1, -2) : QString();
        return entry.isEmpty() || entry[0].isDigit() ? label : entry + ' ' + label.toLower();
    };
    const std::function<bool(const Json&, View, const QString&, View*, QString*)> look = [&look](const Json& graph, View view, const QString& path, View* where, QString* id) {
        for (const Json& node : graph.value("nodes", NoList)) if (Text(node, "id") == path) { *where = view; *id = path; return true; }
        for (const Json& node : graph.value("nodes", NoList))
        {
            const QString front = Text(node, "id") + '/';
            if (!path.startsWith(front)) continue;
            for (const Json& state : node.value("states", NoList))
            {
                const QString both = front + Text(state, "name") + '/';
                View inside = view;
                inside.steps << Text(node, "id") << Text(state, "name");
                if (path.startsWith(both) && look(state["pose"], inside, path.mid(both.size()), where, id)) return true;
            }
        }
        return false;
    };
    const auto mark = [this](View view, const QString& id) {
        m_own.insert(view.Key() + '|' + id);
        while (!view.steps.isEmpty())                         // and what it is in
        {
            const QString step = view.steps.takeLast();
            m_own.insert(view.Key() + '|' + step);
        }
    };
    const auto nodes = [&](const Json& all, const QString& function) {
        const Json* graph = GraphAt({ function, {}, {} });
        for (const auto& [path, fields] : all.items())
        {
            View view;
            QString id;
            if (!graph || !look(*graph, { function, {}, {} }, QString::fromStdString(path), &view, &id)) continue;    // it is among the lost
            const Json& node = *NodeAt(view, id);
            for (const auto& [field, value] : fields.items())
            {
                Own own{ view, { Item::Kind::Node, id }, QString::fromStdString(ChildGraph::IndexPath(node, field)) };
                if (own.path.isEmpty()) continue;
                const QString list = own.path.section('.', 0, 0), named = QString::fromStdString(field);
                own.title = TitleOf(node);
                if (const QString in = !view.steps.isEmpty() ? view.steps.last() : view.function; !in.isEmpty()) own.title.prepend(in + ", ");
                if ((list == "arrows" || list == "states") && own.path.count('.') > 1)
                {
                    const int index = own.path.section('.', 1, 1).toInt();
                    const Json& entry = node[S(list)][size_t(index)];
                    own.view.steps << id;
                    own.path = own.path.section('.', 2);
                    own.item = list == "states" ? Item{ Item::Kind::State, Text(entry, "name") } : Item{ Item::Kind::Arrow, QString(), index };
                    QStringList from;
                    for (const Json& each : entry.value("from", NoList)) from.push_back(Text(each) == "*" ? "Any state" : Text(each));
                    own.title = list == "states" ? own.item.id : from.join(", ") + ' ' + QChar(0x2192) + ' ' + Text(entry, "to");
                    own.detail = labelOf(FieldsOf(own.view, own.item), own.path, own.path);
                    mark(own.view, list == "states" ? own.item.id : '#' + QString::number(index));
                }
                else
                {
                    own.detail = labelOf(FieldsOf(view, own.item), own.path, named);
                    mark(view, id);
                }
                m_changes.push_back(own);
            }
        }
    };
    for (const auto& [name, value] : Named(file, "variables").items())
        if (Variable(QString::fromStdString(name))) m_changes.push_back({ {}, { Item::Kind::Variable, QString::fromStdString(name) }, "default", QString(), -1, QString::fromStdString(name), "Default" });
    nodes(Named(file, "nodes"), QString());
    for (const auto& [name, all] : Named(file, "functions").items())
    {
        const View view{ QString::fromStdString(name), {}, {} };
        if (Overrides(view.function)) m_changes.push_back({ view, {}, QString(), QString(), -1, view.function, "Overridden" });
        else nodes(all, view.function);
    }

    // A node that calls a function with changes in it.
    QSet<QString> functions;
    for (const auto& [name, all] : Named(file, "functions").items()) functions.insert(QString::fromStdString(name));
    const std::function<bool(const Json&, const View&)> calls = [&](const Json& graph, const View& view) {
        bool any = false;
        for (const Json& node : graph.value("nodes", NoList))
        {
            const QString id = Text(node, "id");
            if (Text(node, "type") == "Function" && functions.contains(Text(node, "function")) && !HasOwn(view, id)) { mark(view, id); any = true; }
            for (const Json& state : node.value("states", NoList))
            {
                View inside = view;
                inside.steps << id << Text(state, "name");
                any = calls(state["pose"], inside) || any;
            }
        }
        return any;
    };
    calls(Named(m_state.graph, "graph"), {});
    for (bool more = true; more;)
    {
        more = false;
        for (const auto& [name, graph] : Named(m_state.graph, "functions").items())
            if (calls(graph, { QString::fromStdString(name), {}, {} })) { functions.insert(QString::fromStdString(name)); more = true; }
        if (more) calls(Named(m_state.graph, "graph"), {});
    }
    for (const QString& name : m_state.from->spaces.keys()) if (const View view{ {}, {}, name }; ReplacesParents(view)) m_changes.push_back({ view, {}, QString(), QString(), -1, name, "Blend space" });
}

// ---------------------------------------------------------------------------------------------------------------------
// What the game knows

const Json* GraphEdit::TypeOf(const QString& node) const
{
    for (const Json& type : m_nodeTypes)
        if (Text(type, "type") == node) return &type;
    // These are of the file, and not nodes in the game.
    static const Json ours = Json::parse(R"([
        { "type": "Function", "title": "Function", "category": "Functions", "doc": "A graph with a name, used here", "fields": [] },
        { "type": "Input", "title": "Input", "category": "Functions", "doc": "What goes into the function where it is used: a pose or a value", "fields": [] },
        { "type": "Parent", "title": "Parent", "category": "Functions", "doc": "This function as the parent graph has it", "fields": [] } ])");
    for (const Json& type : ours)
        if (Text(type, "type") == node) return &type;
    return nullptr;
}

QStringList GraphEdit::InputsOf(const QString& function) const
{
    QStringList names;
    const Json& functions = Named(m_state.graph, "functions");
    if (const auto found = functions.find(S(function)); found != functions.end()) for (const std::string& name : ChildGraph::InputsOf(*found)) names.push_back(QString::fromStdString(name));
    return names;
}

std::vector<Json> GraphEdit::InputNodes(const QString& function) const
{
    const Json& functions = Named(m_state.graph, "functions");
    const auto found = functions.find(S(function));
    return found != functions.end() ? ChildGraph::InputNodesOf(*found) : std::vector<Json>();
}

const Json& GraphEdit::EntriesOf(const Json& input) const
{
    const Json* variable = Text(input, "valueType") == "enum" ? Variable(Text(input, "enum")) : nullptr;
    return variable && variable->contains("entries") ? (*variable)["entries"] : NoList;
}

const Json& GraphEdit::ValueInputs() const
{
    const QString are = QString("%1 %2").arg(m_view.function).arg(m_version);
    if (are == m_inputsAre) return m_inputs;
    m_inputsAre = are;
    m_inputs = Json::array();
    for (const Json& input : InputNodes(m_view.function))
    {
        if (!input.contains("valueType")) continue;
        Json each = { { "name", input["name"] }, { "type", input["valueType"] } };
        if (const Json& entries = EntriesOf(input); !entries.empty()) each["entries"] = entries;
        m_inputs.push_back(std::move(each));
    }
    return m_inputs;
}

const Json* GraphEdit::Known(const QString& name) const
{
    for (const Json& input : ValueInputs())
        if (Text(input, "name") == name) return &input;
    return Variable(name);
}

bool GraphEdit::GivesValue(const Json& node) const
{
    if (Text(node, "type") == "Input") return node.contains("valueType");
    const Json* type = TypeOf(Text(node, "type"));
    return type && type->value("value", false);
}

const Json& GraphEdit::Kept(const Json& fields) const
{
    std::shared_ptr<Json>& kept = m_kept[QString::fromStdString(fields.dump())];
    if (!kept) kept = std::make_shared<Json>(fields);
    return *kept;
}

const Json& GraphEdit::PinsOf(const Json& node) const { return PinsOf(node, m_view.function); }

const Json& GraphEdit::PinsOf(const Json& node, const QString& function) const
{
    const QString kind = Text(node, "type");
    if (kind != "Function" && kind != "Parent")
    {
        const Json* type = TypeOf(kind);
        return type ? (*type)["fields"] : NoList;
    }
    Json fields = Json::array();
    for (const Json& input : InputNodes(kind == "Parent" ? function : Text(node, "function")))
    {
        const QString type = Text(input, "valueType");
        Json field = { { "name", input["name"] }, { "label", input["name"] }, { "kind", type.isEmpty() ? "pose" : "pin" }, { "type", type.isEmpty() ? "pose" : S(type) }, { "doc", input.value("doc", Json("Goes into the function")) } };
        const bool said = input.contains("default") && (input["default"].is_array() || !type.startsWith("vec"));      // a vector has a field for each number
        if (!type.isEmpty()) field["default"] = said ? input["default"] : StartOf(type, EntriesOf(input));
        if (type == "enum") field["entries"] = EntriesOf(input);
        fields.push_back(std::move(field));
    }
    if (fields.empty()) return NoList;
    return Kept(Json::array({ { { "name", "inputs" }, { "label", "Inputs" }, { "kind", "setting" }, { "type", "struct" }, { "fields", fields } } }));
}

const Json& GraphEdit::Variables() const
{
    return m_state.graph.contains("variables") && m_state.graph["variables"].is_array() ? m_state.graph["variables"] : NoList;
}

QString GraphEdit::ClipDetail(const Json& clip)
{
    const QString from = Text(clip, "from"), length = (Text(clip, "additive").isEmpty() ? "" : "additive  ") + QString::number(Number(clip, "length"), 'f', 2);
    return from.isEmpty() ? length : QFileInfo(from).completeBaseName() + "  " + length;
}

const Json* GraphEdit::Variable(const QString& name) const
{
    for (const Json& variable : Variables())
        if (Text(variable, "name") == name) return &variable;
    return nullptr;
}

QString GraphEdit::TypeOfText(const QString& expression) const
{
    const Json* variable = Known(expression.trimmed());
    return variable ? Text(*variable, "type") : QString();
}

QStringList GraphEdit::NamesOf(const QString& type) const
{
    QStringList names;
    if (type == "clip") for (const Json& clip : m_clips) names.push_back(Text(clip, "name"));
    else if (type == "blendspace" || type == "blend space") names = m_state.spaces.keys();
    else if (type == "montage") names = m_montages.keys();
    else if (type == "mask") names = m_masks;
    else if (type == "bone") names = m_bones;
    else if (type == "slot") names = m_slots;
    else if (type == "cached pose")
    {
        for (const View& view : Around(m_view)) if (Json* graph = Graph(const_cast<State&>(m_state), view)) names += CachedIn(*graph);
        names.removeDuplicates();
    }
    else if (type == "variable") for (const Json& variable : Variables()) names.push_back(Text(variable, "name"));
    else if (type == "state")
    {
        if (const Json* machine = MachineAt(m_view))
            for (const Json& state : machine->value("states", NoList)) names.push_back(Text(state, "name"));
    }
    return names;
}

// ---------------------------------------------------------------------------------------------------------------------
// Cached poses and virtual bones

// A state sees what is cached outside of its machine, a function what is cached in itself and in the main graph.
QList<GraphEdit::View> GraphEdit::Around(const View& view) const
{
    QList<View> all;
    if (view.IsFile()) return all;
    for (qsizetype steps = view.steps.size() / 2 * 2; steps >= 0; steps -= 2) all.push_back({ view.function, view.steps.mid(0, steps) });
    if (!view.function.isEmpty()) all.push_back({});
    return all;
}

QStringList GraphEdit::CachedIn(Json& graph)
{
    QStringList names;
    for (const Json& node : *NodesOf(graph)) if (Text(node, "type") == "CachePose" && !Text(node, "name").isEmpty()) names.push_back(Text(node, "name"));
    return names;
}

GraphEdit::Place GraphEdit::CacheOf(const View& view, const QString& name) const
{
    if (!name.isEmpty())
        for (const View& each : Around(view))
            if (Json* graph = Graph(const_cast<State&>(m_state), each))
                for (const Json& node : *NodesOf(*graph))
                    if (Text(node, "type") == "CachePose" && Text(node, "name") == name) return { each, { Item::Kind::Node, Text(node, "id") } };
    return {};
}

void GraphEdit::RenameCached(State& state, const View& view, const QString& name, const QString& to) const
{
    const auto rename = [&](Json& graph) { for (Json& node : graph["nodes"]) if (Text(node, "type") == "UseCachedPose" && Text(node, "name") == name) node["name"] = S(to); };
    if (Json* graph = Graph(state, view)) ForGraph(*graph, rename);
    if (!view.function.isEmpty() || !view.steps.isEmpty() || !state.graph.contains("functions")) return;
    for (auto& [function, graph] : state.graph["functions"].items())
    {
        const std::function<void(Json&)> inside = [&](Json& each) {
            if (CachedIn(each).contains(name)) return;                       // one of its own
            rename(each);
        };
        ForGraph(graph, inside);
    }
}

void GraphEdit::RenameBone(State& state, const QString& name, const QString& to) const
{
    ForGraphs(state.graph, [&](Json& graph) {
        for (Json& node : graph["nodes"])
        {
            if (Text(node, "type") == "MakeVirtualBone" && Text(node, "name") == name) node["name"] = S(to);
            ForBones(node, PinsOf(node), [&](Json& bone) { if (Text(bone) == name) bone = S(to); });
        }
    });
}

QStringList GraphEdit::UsedSlots() const
{
    QStringList names;
    Json root = m_state.graph;
    ForGraphs(root, [&names](Json& graph) {
        for (const Json& node : graph["nodes"])
            if (Text(node, "type") == "Slot" && !Text(node, "name").isEmpty() && !names.contains(Text(node, "name"))) names.push_back(Text(node, "name"));
    });
    return names;
}

// ---------------------------------------------------------------------------------------------------------------------
// Where it is

bool GraphEdit::Exists(const View& view) const { return view.IsMontage() ? m_montages.contains(view.montage) : view.IsSpace() ? m_state.spaces.contains(view.space) : view.IsMachine() ? MachineAt(view) != nullptr : GraphAt(view) != nullptr; }

QList<GraphEdit::Place> GraphEdit::Places(const QString& variable) const
{
    const QString are = QString("%1 %2 %3").arg(variable).arg(m_version).arg(m_nodeTypes.size());
    if (are == m_placesAre) return m_places;
    m_placesAre = are;
    m_places.clear();

    QString in;                                             // the function that is looked through
    const auto reads = [&](const Json& node) {
        Json alone = { { "nodes", Json::array({ node }) } };
        return UsesIn(alone, in, variable, QString()) > 0;
    };
    const std::function<void(const View&, const QString&)> look = [&](const View& view, const QString& where) {
        const Json* graph = GraphAt(view);
        in = view.function;
        for (const Json& node : graph ? graph->value("nodes", NoList) : NoList)
        {
            const QString id = Text(node, "id"), title = TitleOf(node);
            const Json* type = TypeOf(Text(node, "type"));
            const QString kind = type ? Text(*type, "title") : Text(node, "type");
            Json own = node;                                // without what is inside of it
            own.erase("states");
            own.erase("arrows");
            if (variable.isEmpty() || reads(own)) m_places.push_back({ view, { Item::Kind::Node, id }, title, title == kind ? where : kind + QString::fromUtf8(" · ") + where, QString::fromStdString(own.dump()) });
            if (!node.contains("states")) continue;

            View machine = view;
            machine.steps << id;
            const Json arrows = node.value("arrows", Json::array());
            for (int i = 0; i < int(arrows.size()) && !variable.isEmpty(); ++i)
            {
                own["arrows"] = Json::array({ arrows[size_t(i)] });
                if (!reads(own)) continue;
                QStringList from;
                for (const Json& each : arrows[size_t(i)].value("from", NoList)) from.push_back(Text(each));
                m_places.push_back({ machine, { Item::Kind::Arrow, QString(), i }, (from.isEmpty() ? "Any state" : from.join(", ")) + QString::fromUtf8(" → ") + Text(arrows[size_t(i)], "to"), title, {} });
            }
            for (const Json& state : node.value("states", NoList))
            {
                const QString name = Text(state, "name");
                if (variable.isEmpty()) m_places.push_back({ machine, { Item::Kind::State, name }, name, QString::fromUtf8("State · ") + title, {} });
                View inside = machine;
                inside.steps << name;
                look(inside, name);
            }
        }
    };
    look({}, "Pose");
    for (const auto& [name, graph] : Named(m_state.graph, "functions").items()) look({ QString::fromStdString(name), {}, {} }, QString::fromStdString(name));
    return m_places;
}

void GraphEdit::Go(const Place& place)
{
    if (!Exists(place.view)) return;
    Show(place.view);
    Select({ place.item });
    emit Found();
}

void GraphEdit::Show(const View& view)
{
    if (view == m_view) return;
    m_view = view;
    m_selected.clear();
    m_gesture.clear();
    Follow();
    emit Changed();
}

void GraphEdit::Select(const QList<Item>& items)
{
    if (items == m_selected) return;
    m_selected = items;
    m_gesture.clear();
    emit Changed();
}

QString GraphEdit::TitleOf(const Json& node) const
{
    const QString own = Text(node, "title");
    if (!own.isEmpty()) return own;
    if (Text(node, "type") == "Function") return Text(node, "function");
    if (Text(node, "type") == "Input") return Text(node, "name");
    if (Text(node, "type") == "Parent" && !m_view.function.isEmpty()) return "Parent: " + m_view.function;
    const Json* type = TypeOf(Text(node, "type"));
    return type ? Text(*type, "title") : Text(node, "type");
}

void GraphEdit::Walk(const Json& graph, const View& view, int depth, QList<Row>& rows) const
{
    for (const Json& node : graph.value("nodes", NoList))
    {
        if (Text(node, "type") != "StateMachine") continue;
        View machine = view;
        machine.steps.push_back(Text(node, "id"));
        rows.push_back({ TitleOf(node), depth, machine });
        for (const Json& state : node.value("states", NoList))
        {
            View inside = machine;
            inside.steps.push_back(Text(state, "name"));
            rows.push_back({ Text(state, "name"), depth + 1, inside });
            if (state.contains("pose") && state["pose"].is_object()) Walk(state["pose"], inside, depth + 2, rows);
        }
    }
}

QList<GraphEdit::Row> GraphEdit::Tree() const
{
    QList<Row> rows;
    if (!IsOpen()) return rows;
    rows.push_back({ "Pose", 0, {} });
    if (const Json* graph = GraphAt({})) Walk(*graph, {}, 1, rows);
    for (const auto& [name, graph] : Named(m_state.graph, "functions").items())
    {
        const View view{ QString::fromStdString(name), {}, {} };
        if (IsChild() && !Overrides(view.function)) continue;                 // it is as in the parent, and opened from where it is used
        rows.push_back({ view.function, 0, view });
        Walk(graph, view, 1, rows);
    }
    for (const QString& name : m_state.spaces.keys()) rows.push_back({ name, 0, { {}, {}, name } });
    for (const QString& name : m_montages.keys()) rows.push_back({ name, 0, { {}, {}, {}, name } });
    return rows;
}

QList<QPair<QString, GraphEdit::View>> GraphEdit::Trail() const
{
    QList<QPair<QString, View>> trail;
    if (!IsOpen()) return trail;
    View at{ m_view.function, {}, {} };
    trail.push_back({ at.function.isEmpty() ? "Pose" : at.function, at });
    for (int i = 0; i < m_view.steps.size(); ++i)
    {
        const Json* node = i % 2 == 0 ? NodeAt(at, m_view.steps[i]) : nullptr;
        at.steps.push_back(m_view.steps[i]);
        trail.push_back({ node ? TitleOf(*node) : m_view.steps[i], at });
    }
    if (m_view.IsFile()) trail.push_back({ m_view.IsSpace() ? m_view.space : m_view.montage, m_view });
    return trail;
}

// ---------------------------------------------------------------------------------------------------------------------
// Reading

Json* GraphEdit::Graph(State& state, const View& view)
{
    if (!state.graph.is_object()) return nullptr;
    Json* graph = nullptr;
    if (view.function.isEmpty()) graph = state.graph.contains("graph") ? &state.graph["graph"] : nullptr;
    else if (state.graph.contains("functions") && state.graph["functions"].contains(S(view.function))) graph = &state.graph["functions"][S(view.function)];

    for (int i = 0; graph && i + 1 < view.steps.size(); i += 2)
    {
        Json* node = graph->contains("nodes") ? Find((*graph)["nodes"], "id", view.steps[i]) : nullptr;
        Json* inside = node && node->contains("states") ? Find((*node)["states"], "name", view.steps[i + 1]) : nullptr;
        if (inside && (!inside->contains("pose") || !(*inside)["pose"].is_object())) (*inside)["pose"] = { { "nodes", Json::array() }, { "output", "" } };
        graph = inside ? &(*inside)["pose"] : nullptr;
    }
    return graph && graph->is_object() ? graph : nullptr;
}

Json* GraphEdit::Holder(State& state, const View& view) const
{
    if (view.IsFile()) return nullptr;
    if (!view.IsMachine()) return Graph(state, view);
    View around = view;
    const QString id = around.steps.takeLast();
    return Object(state, around, { Item::Kind::Node, id });
}

Json* GraphEdit::Object(State& state, const View& view, const Item& item) const
{
    if (item.kind == Item::Kind::Variable) return state.graph.contains("variables") ? Find(state.graph["variables"], "name", item.id) : nullptr;
    if (item.kind == Item::Kind::Comment)
    {
        Json* holder = Holder(state, view);
        return holder && holder->contains("comments") ? Find((*holder)["comments"], "id", item.id) : nullptr;
    }
    if (view.IsSpace())
    {
        const auto space = state.spaces.find(view.space);
        if (space == state.spaces.end()) return nullptr;
        if (item.kind != Item::Kind::Point) return &*space;
        Json& points = (*space)["points"];
        return points.is_array() && item.index >= 0 && item.index < int(points.size()) ? &points[size_t(item.index)] : nullptr;
    }
    if (view.IsMontage())
    {
        Json* montage = Montage(state, view.montage);
        if (!montage) return nullptr;
        if (item.kind == Item::Kind::Output) return montage;
        const char* key = ListOf(item.kind);
        if (!key || !montage->contains(key)) return nullptr;
        Json& list = (*montage)[key];
        return list.is_array() && item.index >= 0 && item.index < int(list.size()) ? &list[size_t(item.index)] : nullptr;
    }
    View graphView = view;
    if (view.IsMachine()) graphView.steps.removeLast();
    Json* graph = Graph(state, graphView);
    if (!graph) return nullptr;
    if (item.kind == Item::Kind::Output) return graph;

    Json* nodes = NodesOf(*graph);
    if (item.kind == Item::Kind::Node) return nodes ? Find(*nodes, "id", item.id) : nullptr;
    Json* machine = nodes && view.IsMachine() ? Find(*nodes, "id", view.steps.last()) : nullptr;
    if (!machine) return nullptr;
    if (item.kind == Item::Kind::State) return machine->contains("states") ? Find((*machine)["states"], "name", item.id) : nullptr;
    if (item.kind == Item::Kind::Arrow)
        return machine->contains("arrows") && item.index >= 0 && item.index < int((*machine)["arrows"].size()) ? &(*machine)["arrows"][size_t(item.index)] : nullptr;
    return nullptr;
}

// Reading goes the same ways as changing. (A graph that is missing in a state is put there on the way; it means the same.)
const Json* GraphEdit::GraphAt(const View& view) const { return Graph(const_cast<State&>(m_state), view); }
const Json* GraphEdit::ObjectOf(const View& view, const Item& item) const
{
    if (!view.IsMontage() || item.kind == Item::Kind::Variable) return Object(const_cast<State&>(m_state), view, item);
    const Json* montage = MontageAt(view.montage);
    if (!montage || item.kind == Item::Kind::Output) return montage;
    const char* key = ListOf(item.kind);
    const auto list = key ? montage->find(key) : montage->end();
    return list != montage->end() && list->is_array() && item.index >= 0 && item.index < int(list->size()) ? &(*list)[size_t(item.index)] : nullptr;
}
const Json* GraphEdit::NodeAt(const View& view, const QString& id) const { return ObjectOf(view, { Item::Kind::Node, id }); }
const Json* GraphEdit::MachineAt(const View& view) const
{
    if (!view.IsMachine()) return nullptr;
    View around = view;
    const QString id = around.steps.takeLast();
    return NodeAt(around, id);
}
const Json* GraphEdit::SpaceAt(const QString& name) const
{
    const auto found = m_state.spaces.constFind(name);
    return found == m_state.spaces.constEnd() ? nullptr : &*found;
}

const Json* GraphEdit::MontageAt(const QString& name) const
{
    const auto found = m_montages.constFind(name);
    return found == m_montages.constEnd() ? nullptr : &*found;
}

const Json& GraphEdit::FieldsOf(const View& view, const Item& item) const
{
    // The files of blend spaces are read by the engine without nodes, so what they hold is written down here.
    static const auto axis = [](const char* name, const char* label) {
        Json fields = Json::parse(R"([
            { "name": "name", "label": "Name", "kind": "setting", "type": "name", "doc": "What the axis stands for. The node calls its input like this" },
            { "name": "unit", "label": "Unit", "kind": "setting", "type": "name", "doc": "Shown behind the name" },
            { "name": "min", "label": "From", "kind": "setting", "type": "float", "default": 0.0, "doc": "Where the axis begins. A lower value counts as this" },
            { "name": "max", "label": "To", "kind": "setting", "type": "float", "default": 1.0, "doc": "Where the axis ends. A higher value counts as this" },
            { "name": "smooth", "label": "Smooth", "kind": "setting", "type": "float", "unit": "s", "default": 0.0, "range": [0, 5], "doc": "How long it takes to follow what is asked for" },
            { "name": "wrap", "label": "Goes round", "kind": "setting", "type": "bool", "default": false, "doc": "The end is the beginning, like an angle from -180 to 180" } ])");
        return Json{ { "name", name }, { "label", label }, { "kind", "setting" }, { "type", "struct" }, { "fields", fields } };
    };
    static const Json clips = Json::parse(R"([
        { "name": "steps", "label": "Keep step", "group": "Playback", "kind": "setting", "type": "bool", "default": true, "doc": "Clips that walk put their feet down together. All others are at the same share of their length" },
        { "name": "past", "label": "Past the edge", "group": "Playback", "kind": "setting", "type": "enum", "entries": ["Hold", "Faster"], "default": "Hold", "doc": "Beyond the outermost clips: hold them as they are, or play them faster by as much as the place is farther out" },
        { "name": "fastest", "label": "Up to", "group": "Playback", "kind": "setting", "type": "float", "unit": "x", "default": 1.6, "range": [1, 10], "showIf": ["past", "Faster"], "doc": "Never plays faster than this" } ])");
    static const auto all = [](const Json& axes) { Json fields = axes; for (const Json& each : clips) fields.push_back(each); return fields; };
    static const Json line = all(Json::array({ axis("x", "Horizontal") })), field = all(Json::array({ axis("x", "Horizontal"), axis("y", "Vertical") }));
    static const Json point = Json::parse(R"([
        { "name": "clip", "label": "Clip", "group": "Point", "kind": "setting", "type": "clip", "doc": "Which clip" },
        { "name": "at", "label": "Place", "group": "Point", "kind": "setting", "type": "place", "doc": "Where it is on the axes" },
        { "name": "rate", "label": "Rate", "group": "Point", "kind": "setting", "type": "float", "unit": "x", "default": 1.0, "range": [0.05, 10], "doc": "How fast this clip plays against the others" } ])");

    static const Json comment = Json::parse(R"([ { "name": "color", "label": "Colour", "group": "Comment", "kind": "setting", "type": "color", "doc": "Of the box and its heading" } ])");

    if (item.kind == Item::Kind::Comment) return comment;
    if (const Json* node = item.kind == Item::Kind::Node ? ObjectOf(view, item) : nullptr; node && Text(*node, "type") == "Input")
    {
        // An override has those of its parent.
        if (IsFixed(view) || Overrides(view.function)) return NoList;
        const QString type = Text(*node, "valueType");
        const auto row = [](const char* name, const char* label, const char* of, const char* doc) {
            return Json{ { "name", name }, { "label", label }, { "group", "Input" }, { "kind", "setting" }, { "type", of }, { "doc", doc } };
        };
        Json kind = row("valueType", "Type", "name", "What goes in"), rows = Json::array();
        kind["entries"] = { "pose", "bool", "int", "float", "vec2", "vec3", "enum", "clip", "blend space" };
        kind["default"] = "pose";
        rows.push_back(kind);
        if (type == "enum")
        {
            rows.push_back(row("enum", "Entries of", "name", "The variable that has the same entries"));
            rows.back()["entries"] = Json::array();
            for (const Json& variable : Variables()) if (Text(variable, "type") == "enum") rows.back()["entries"].push_back(variable["name"]);
        }
        if (!type.isEmpty())
        {
            rows.push_back(row("default", "Default", S(type).c_str(), "What it is where nothing goes in"));
            rows.back()["default"] = StartOf(type, EntriesOf(*node));
            if (type == "enum") rows.back()["entries"] = EntriesOf(*node);
        }
        rows.push_back(row("doc", "Note", "name", "What it is for. Shown when the mouse is on its pin"));
        return Kept(rows);
    }
    if (item.kind == Item::Kind::Variable)
    {
        const Json* variable = ObjectOf(view, item);
        if (!variable) return NoList;
        const QString type = Text(*variable, "type");
        const Json entries = variable->value("entries", NoList);
        const auto row = [](const char* name, const char* label, const QString& of, const char* doc) {
            return Json{ { "name", name }, { "label", label }, { "group", "Variable" }, { "kind", "setting" }, { "type", S(of) }, { "doc", doc } };
        };
        Json kind = row("type", "Type", "name", "What it holds"), start = row("default", "Default", type, "What it is until code sets it");
        kind["entries"] = { "bool", "int", "float", "vec2", "vec3", "enum", "clip", "blend space" };
        start["default"] = StartOf(type, entries);
        if (type == "enum") start["entries"] = entries;
        if (variable->contains("unit")) start["unit"] = (*variable)["unit"];

        m_variableFields = Json::array({ kind });
        if (type == "enum") m_variableFields.push_back(row("entries", "Entries", "entries", "What it can be. A C++ enum with the same names can set it"));
        m_variableFields.push_back(start);
        if (type == "float" || type == "int")
        {
            m_variableFields.push_back(row("range", "Slider", "range", "From where to where its field on the left goes. Code may set more"));
            m_variableFields.back()["default"] = { 0, 1 };
            m_variableFields.push_back(row("unit", "Unit", "name", "Shown behind the number"));
        }
        m_variableFields.push_back(row("doc", "Note", "name", "What it is for. Shown when the mouse is on its name"));
        return m_variableFields;
    }
    if (view.IsMontage())
    {
        static const Json whole = Json::parse(R"([
            { "name": "slot", "label": "Slot", "group": "Montage", "kind": "setting", "type": "slot", "doc": "The slot it plays in, unless the game names another one" },
            { "name": "speed", "label": "Speed", "group": "Montage", "kind": "setting", "type": "float", "unit": "x", "default": 1.0, "range": [0.05, 10], "doc": "Of all of it. Every clip has a rate of its own as well" },
            { "name": "hold", "label": "Hold the end", "group": "Montage", "kind": "setting", "type": "bool", "default": false, "doc": "Stays on its last frame until the game stops it" },
            { "name": "rootMotion", "label": "Root motion", "group": "Montage", "kind": "setting", "type": "bool", "default": true, "doc": "What the bone root does in its clips moves the character. Off: it plays in place" },
            { "name": "blendIn", "label": "In", "group": "Blend", "kind": "setting", "type": "float", "unit": "s", "default": 0.2, "range": [0, 10], "doc": "How long it takes to cover the graph" },
            { "name": "blendOut", "label": "Out", "group": "Blend", "kind": "setting", "type": "float", "unit": "s", "default": 0.2, "range": [0, 10], "doc": "How long its end takes to give way to the graph. It ends with the montage, and takes half of it at most" },
            { "name": "change", "label": "Over cuts", "group": "Blend", "kind": "setting", "type": "float", "unit": "s", "default": 0.1, "range": [0, 2], "doc": "How long the motion takes from one clip into the next, and into another section" } ])");
        static const Json clip = Json::parse(R"([
            { "name": "clip", "label": "Clip", "group": "Clip", "kind": "setting", "type": "clip", "doc": "Which clip" },
            { "name": "from", "label": "From", "group": "Clip", "kind": "setting", "type": "float", "unit": "s", "default": 0.0, "range": [0, 10000], "doc": "Where it begins, in seconds of the clip" },
            { "name": "to", "label": "To", "group": "Clip", "kind": "setting", "type": "float", "unit": "s", "default": 0.0, "range": [0, 10000], "doc": "Where it ends, in seconds of the clip" },
            { "name": "rate", "label": "Rate", "group": "Clip", "kind": "setting", "type": "float", "unit": "x", "default": 1.0, "range": [0.05, 10], "doc": "How fast this clip plays" } ])");
        static const Json section = Json::parse(R"([
            { "name": "at", "label": "Begins", "group": "Section", "kind": "setting", "type": "float", "unit": "s", "default": 0.0, "range": [0, 10000], "doc": "Where it begins. It reaches up to the next one" },
            { "name": "next", "label": "Then", "group": "Section", "kind": "setting", "type": "next", "doc": "What plays when it is over, unless the game says otherwise. With itself it goes round until the game goes on" } ])");
        static const Json event = Json::parse(R"([
            { "name": "time", "label": "Time", "group": "Event", "kind": "setting", "type": "float", "unit": "s", "default": 0.0, "range": [0, 10000], "doc": "When it is told" },
            { "name": "userData1", "label": "Data", "group": "Event", "kind": "setting", "type": "name", "doc": "What the game gets with it" },
            { "name": "userData2", "label": "Data 2", "group": "Event", "kind": "setting", "type": "name", "doc": "What the game gets with it" },
            { "name": "userData3", "label": "Data 3", "group": "Event", "kind": "setting", "type": "name", "doc": "What the game gets with it" } ])");
        static const Json range = Json::parse(R"([
            { "name": "start", "label": "From", "group": "Range", "kind": "setting", "type": "float", "unit": "s", "default": 0.0, "range": [0, 10000], "doc": "When it begins" },
            { "name": "end", "label": "To", "group": "Range", "kind": "setting", "type": "float", "unit": "s", "default": 0.0, "range": [0, 10000], "doc": "When it ends" },
            { "name": "userData1", "label": "Data", "group": "Range", "kind": "setting", "type": "name", "doc": "What the game gets with it" },
            { "name": "userData2", "label": "Data 2", "group": "Range", "kind": "setting", "type": "name", "doc": "What the game gets with it" },
            { "name": "userData3", "label": "Data 3", "group": "Range", "kind": "setting", "type": "name", "doc": "What the game gets with it" } ])");
        if (item.kind == Item::Kind::Section) return section;
        if (item.kind == Item::Kind::Event) return event;
        if (item.kind == Item::Kind::Range) return range;

        // What is not said is as the slot or the clip has it.
        Json fields = item.kind == Item::Kind::Clip ? clip : whole;
        if (item.kind == Item::Kind::Clip)
        {
            const Json* own = ObjectOf(view, item);
            fields[2]["default"] = own ? ClipLengths()(Text(*own, "clip")) : 0.0;
        }
        else
        {
            const Json slot = SlotOf(MontageAt(view.montage));
            const Json* type = TypeOf("Slot");
            for (Json& field : fields)
                if (const std::string name = Text(field, "name").toStdString(); name == "blendIn" || name == "blendOut")
                {
                    if (type) for (const Json& each : (*type)["fields"]) if (each.value("name", std::string()) == name) field["default"] = each.value("default", Json(0.2));
                    if (slot.contains(name)) field["default"] = slot[name];
                }
        }
        if (fields != m_montageFields) m_montageFields = std::move(fields);
        return m_montageFields;
    }
    if (view.IsSpace())
    {
        const Json* space = SpaceAt(view.space);
        return item.kind == Item::Kind::Point ? point : space && space->contains("y") ? field : line;
    }
    const auto machine = [this](const char* list) -> const Json& {
        if (const Json* type = TypeOf("StateMachine"))
            for (const Json& field : (*type)["fields"])
                if (Text(field, "name") == list) return field["fields"];
        return NoList;
    };
    if (item.kind == Item::Kind::State) return machine("states");
    if (item.kind == Item::Kind::Arrow) return machine("arrows");
    const Json* node = item.kind == Item::Kind::Node ? ObjectOf(view, item) : nullptr;
    return node ? PinsOf(*node, view.function) : NoList;
}

// The names of the nodes in the game have the way to them in front: n_move/Stand/n_walk.
QString GraphEdit::EngineId(const View& view, const QString& id) const
{
    QString prefix = PrefixOf(view.function);
    for (const QString& step : view.steps) prefix += step + '/';
    return prefix + id;
}

// A function is in the graph wherever it is called. Its nodes show what the first call of them does.
QString GraphEdit::PrefixOf(const QString& function) const
{
    if (function.isEmpty()) return QString();
    const std::function<QString(const Json&, const QString&, int, const Json*)> look = [&](const Json& graph, const QString& prefix, int depth, const Json* body) -> QString {
        if (depth > 20) return QString();
        for (const Json& node : graph.value("nodes", NoList))
        {
            const QString id = prefix + Text(node, "id") + '/';
            if (Text(node, "type") == "Function")
            {
                const QString called = Text(node, "function");
                if (called == function) return id;
                const Json* inside = GraphAt({ called, {}, {} });
                if (const QString found = inside ? look(*inside, id, depth + 1, inside) : QString(); !found.isEmpty()) return found;
            }
            if (Text(node, "type") == "Parent" && body && body->contains("parent"))
                if (const QString found = look((*body)["parent"], id, depth + 1, &(*body)["parent"]); !found.isEmpty()) return found;
            for (const Json& state : node.value("states", NoList))
                if (state.contains("pose") && state["pose"].is_object())
                    if (const QString found = look(state["pose"], id + Text(state, "name") + '/', depth + 1, body); !found.isEmpty()) return found;
        }
        return QString();
    };
    const Json* graph = GraphAt({});
    const QString found = graph ? look(*graph, QString(), 0, nullptr) : QString();
    return found.isEmpty() ? function + '/' : found;
}

const Json* GraphEdit::At(const Json& object, const QString& path)
{
    const Json* at = &object;
    for (const QString& step : path.split('.'))
    {
        if (at->is_array())
        {
            const int index = step.toInt();
            if (index < 0 || index >= int(at->size())) return nullptr;
            at = &(*at)[size_t(index)];
        }
        else
        {
            const auto found = at->is_object() ? at->find(S(step)) : at->end();
            if (!at->is_object() || found == at->end()) return nullptr;
            at = &*found;
        }
    }
    return at;
}

void GraphEdit::SetAt(Json& object, const QString& path, Json value)
{
    const QStringList steps = path.split('.');
    Json* at = &object;
    for (int i = 0; i < steps.size(); ++i)
    {
        const bool last = i + 1 == steps.size();
        if (at->is_array())
        {
            const int index = steps[i].toInt();
            if (index < 0 || index > int(at->size())) return;
            if (last && value.is_null()) { if (index < int(at->size())) at->erase(size_t(index)); return; }
            if (index == int(at->size())) at->push_back(Json::object());
            at = &(*at)[size_t(index)];
        }
        else
        {
            if (!at->is_object()) *at = Json::object();
            if (value.is_null() && (last || !at->contains(S(steps[i])))) { at->erase(S(steps[i])); return; }
            const bool list = !last && steps[i + 1].size() > 0 && steps[i + 1][0].isDigit();
            if (list && !at->contains(S(steps[i]))) (*at)[S(steps[i])] = Json::array();
            at = &(*at)[S(steps[i])];
        }
    }
    *at = std::move(value);
}

// ---------------------------------------------------------------------------------------------------------------------
// Changing

void GraphEdit::Change(const std::function<void(Json&)>& how, const View& view, const Item& item, const QString& gesture)
{
    State next = m_state;
    if (Json* object = Object(next, view, item)) { how(*object); Apply(std::move(next), gesture); }
}

void GraphEdit::Set(const View& view, const QList<Item>& items, const QString& path, const Json& value, const QString& gesture)
{
    State next = m_state;
    QString tried;
    if (Json* montage = view.IsMontage() ? Montage(next, view.montage) : nullptr)
    {
        SetOnMontage(*montage, items, path, value);
        Apply(std::move(next), gesture);
        return;
    }
    for (const Item& item : items)
    {
        Json* object = Object(next, view, item);
        if (!object) continue;
        if (item.kind == Item::Kind::Node && Text(*object, "type") == "Input" && !view.function.isEmpty() && (path == "valueType" || path == "enum" || path == "default" || path == "doc"))
        {
            SetInput(next, view.function, Text(*object, "name"), path, value);
            continue;
        }
        // Whatever uses it goes along.
        if (const QString kind = Text(*object, "type"), was = Text(*object, "name"); item.kind == Item::Kind::Node && path == "name" && value.is_string() && !Text(value).isEmpty() && !was.isEmpty())
        {
            if (kind == "CachePose") RenameCached(next, view, was, Text(value));
            if (kind == "MakeVirtualBone" && IsVirtual(was)) RenameBone(next, was, Text(value));
        }
        SetAt(*object, path, value);

        // A default that is tried out, and what does not go with another type.
        if (item.kind == Item::Kind::Variable && path == "default" && !value.is_null()) { m_set.remove(item.id); tried = item.id; }
        if (item.kind == Item::Kind::Variable && path == "type")
        {
            for (const char* key : { "default", "range", "unit", "entries" }) object->erase(key);
            if (value == "enum") (*object)["entries"] = { "First", "Second" };
            m_set.remove(item.id);
            m_values.erase(S(item.id));
        }

        // A blend by an enum starts with an input for each of its values.
        if (Text(*object, "type") == "BlendByEnum" && path == "value" && value.is_string() && object->value("entries", NoList).empty())
            if (const Json* variable = Known(Text(value)); variable && variable->contains("entries"))
                for (const Json& entry : (*variable)["entries"]) (*object)["entries"].push_back({ { "value", entry } });
    }
    Apply(std::move(next), gesture);
    if (!tried.isEmpty()) SetVariable(tried, value);
}

// An input is one thing, wherever it stands in the function.
void GraphEdit::SetInput(State& next, const QString& function, const QString& name, const QString& path, const Json& value)
{
    Json& body = next.graph["functions"][S(function)];
    QStringList nodes;
    QString was;
    const auto each = [&](const std::function<void(Json&)>& how) {
        ForGraph(body, [&](Json& graph) { for (Json& node : graph["nodes"]) if (Text(node, "type") == "Input" && Text(node, "name") == name) how(node); });
    };
    each([&](Json& node) { nodes.push_back(Text(node, "id")); was = Text(node, "valueType"); });
    if (path == "default" || path == "doc") { each([&](Json& node) { SetAt(node, path, value); }); return; }

    // Another type: what went in before is of the old one.
    const QString type = path == "enum" ? was : value.is_string() && value != "pose" ? Text(value) : QString();
    if (path == "valueType" && type == was) return;
    Json from = path == "enum" ? value : Json();
    if (type == "enum" && path != "enum")
    {
        for (const Json& variable : Variables()) if (from.is_null() && Text(variable, "type") == "enum") from = variable["name"];
        if (from.is_null()) { emit Said("Add a variable of the type enum first. The input has the same entries"); return; }
    }
    each([&](Json& node) {
        for (const char* key : { "valueType", "enum", "default" }) node.erase(key);
        if (!type.isEmpty()) node["valueType"] = S(type);
        if (type == "enum") node["enum"] = from;
    });
    const QStringList numbers{ "bool", "int", "float" };
    if (!numbers.contains(was) || !numbers.contains(type)) CallInput(next, function, name, QString());
    if (was.isEmpty() != type.isEmpty())
        ForGraph(body, [&](Json& graph) {
            for (Json& node : graph["nodes"])
            {
                QList<QPair<Json*, std::string>> cut;
                ForWires(node, PinsOf(node, function), [&](Json& holder, const std::string& key, bool pose) { if (nodes.contains(pose ? Text(holder[key]) : Text(holder[key], "node"))) cut.push_back({ &holder, key }); });
                for (const auto& [holder, key] : cut) holder->erase(key);
            }
            if (nodes.contains(Text(graph, "output"))) graph["output"] = "";
        });

    // "Pose 2" is no name for a number, and "isOn" none for a clip.
    const auto isFirst = [&](const QString& of) { return QRegularExpression('^' + FirstNameOf(of) + " ?\\d*$").match(name).hasMatch(); };
    if ((isFirst(was) && !isFirst(type)) || (!type.isEmpty() && (!IsPlainName(name) || Variable(name))))
    {
        const QString to = FreshInput(function, type);
        each([&](Json& node) { node["name"] = S(to); });
        CallInput(next, function, name, to);
        if (!was.isEmpty()) ForGraph(body, [&](Json& graph) { UsesIn(graph, function, name, to); });
    }
}

// What the calls of a function give to an input goes to one with another name, or away.
void GraphEdit::CallInput(State& next, const QString& function, const QString& name, const QString& to) const
{
    ForGraphs(next.graph, [&](Json& graph) {
        for (Json& node : graph["nodes"])
        {
            if (Text(node, "type") != "Function" || Text(node, "function") != function || !node.contains("inputs") || !node["inputs"].contains(S(name))) continue;
            if (!to.isEmpty()) node["inputs"][S(to)] = node["inputs"][S(name)];
            node["inputs"].erase(S(name));
            if (node.contains("pins"))
                for (Json& pin : node["pins"]) if (!to.isEmpty() && Text(pin) == "inputs." + name) pin = S("inputs." + to);
        }
    });
}

QString GraphEdit::FreshInput(const QString& function, const QString& type, const QString& wanted) const
{
    QString first;
    for (const QChar& letter : wanted) if (letter.isLetterOrNumber() || letter == '_') first += letter;
    if (!first.isEmpty()) first[0] = first[0].toLower();
    if (type.isEmpty() || !IsPlainName(first)) first = FirstNameOf(type);
    const QStringList used = InputsOf(function) + (type.isEmpty() ? QStringList() : NamesOf("variable"));
    QString name = first;
    for (int i = 2; used.contains(name); ++i) name = QString(type.isEmpty() ? "%1 %2" : "%1%2").arg(first).arg(i);
    return name;
}

QString GraphEdit::FreshId(const Json& graph) const
{
    for (;;)
    {
        const QString id = QString("n_%1").arg(QRandomGenerator::global()->generate(), 8, 16, QChar('0'));
        const Json& nodes = graph.contains("nodes") ? graph["nodes"] : NoList;
        if (std::none_of(nodes.begin(), nodes.end(), [&](const Json& node) { return Text(node, "id") == id; })) return id;
    }
}

QString GraphEdit::AddNode(const QString& type, const QPointF& at, const Json& fields)
{
    if (Refuses(m_view)) return QString();
    State next = m_state;
    Json* graph = m_view.IsPose() ? Graph(next, m_view) : nullptr;
    if (!graph) return QString();
    Json node = fields;
    const QString id = FreshId(*graph);
    node["id"] = S(id);
    node["type"] = S(type);
    node["at"] = { qRound(at.x()), qRound(at.y()) };
    if (type == "StateMachine" && !node.contains("states"))
    {
        node["states"] = Json::array({ { { "name", "State" }, { "at", { 0, 0 } }, { "pose", { { "nodes", Json::array() }, { "output", "" } } } } });
        node["start"] = "State";
        node["arrows"] = Json::array();
    }
    if (type == "LayeredBlend" && !node.contains("layers")) node["layers"] = Json::array({ Json::object() });
    if (type == "BlendMulti" && !node.contains("poses")) node["poses"] = Json::array({ Json::object(), Json::object() });
    if (type == "BlendByInt" && !node.contains("entries")) node["entries"] = Json::array({ Json::object(), Json::object() });
    if (type == "TurnChain" && !node.contains("bones")) node["bones"] = Json::array();
    if (type == "Slot" && !node.contains("name"))
    {
        // One that the graph does not have yet, else a new one.
        const QStringList used = UsedSlots();
        const auto free = std::find_if(m_slots.begin(), m_slots.end(), [&used](const QString& slot) { return !used.contains(slot); });
        QString name = free != m_slots.end() ? *free : QString("Slot");
        for (int i = 2; free == m_slots.end() && (m_slots.contains(name) || used.contains(name)); ++i) name = QString("Slot%1").arg(i);
        if (free == m_slots.end()) OwnMeta(next, ModelsOf(next).value(0)).slotNames.push_back(name);
        node["name"] = S(name);
    }
    const auto fresh = [](const QString& name, const auto& taken) {
        QString own = name;
        for (int i = 2; taken(own); ++i) own = QString("%1%2").arg(name).arg(i);
        return own;
    };
    if (type == "CachePose" && !node.contains("name")) node["name"] = S(fresh("Pose", [&](const QString& name) { return !CacheOf(m_view, name).item.id.isEmpty(); }));
    if (type == "UseCachedPose" && !node.contains("name")) if (const QStringList names = NamesOf("cached pose"); !names.isEmpty()) node["name"] = S(names.first());
    if (type == "MakeVirtualBone" && !node.contains("name")) node["name"] = S(fresh("VirtualBone", [&](const QString& name) { return m_bones.contains(name); }));
    if (type == "Input" && !node.contains("name")) node["name"] = S(FreshInput(m_view.function, Text(node, "valueType")));
    if (type == "Input")
        for (const Json& known : InputNodes(m_view.function))          // one that is there already, put down once more
            if (known["name"] == node["name"]) for (const char* key : { "valueType", "enum", "default", "doc" }) if (known.contains(key)) node[key] = known[key];
    NodesOf(*graph)->push_back(std::move(node));
    m_selected = { { Item::Kind::Node, id } };
    Apply(std::move(next));
    return id;
}

void GraphEdit::Move(const QList<Item>& items, const QPointF& by, const QString& gesture)
{
    if (IsFixed(m_view)) return;
    State next = m_state;
    for (const Item& item : items)
    {
        Json* object = Object(next, m_view, item);
        if (!object || item.kind == Item::Kind::Arrow || item.kind == Item::Kind::Point || item.kind == Item::Kind::Variable) continue;
        Json& at = (*object)[item.kind == Item::Kind::Output ? "outputAt" : "at"];
        if (!at.is_array() || at.size() != 2) at = { 0, 0 };
        at = { qRound(at[0].get<double>() + by.x()), qRound(at[1].get<double>() + by.y()) };
    }
    Apply(std::move(next), gesture);
}

void GraphEdit::Remove(const QList<Item>& items)
{
    for (const Item& item : QList<Item>(items)) if (item.kind == Item::Kind::Variable) { RemoveVariable(item.id); return; }
    if (items.isEmpty() || Refuses(m_view)) return;
    State next = m_state;
    if (Json* holder = Holder(next, m_view); holder && holder->contains("comments"))
    {
        // What stands in a comment stays.
        Json left = Json::array();
        for (const Json& comment : (*holder)["comments"]) if (!items.contains({ Item::Kind::Comment, Text(comment, "id") })) left.push_back(comment);
        if (left.empty()) holder->erase("comments");
        else (*holder)["comments"] = left;
    }
    if (m_view.IsMontage())
    {
        Json& montage = *Montage(next, m_view.montage);
        QMap<Item::Kind, QList<int>> gone;
        for (const Item& item : items) gone[item.kind].push_back(item.index);
        for (QList<int>& each : gone) std::sort(each.rbegin(), each.rend());
        for (const int index : gone.value(Item::Kind::Section)) MontageData::RemoveSection(montage, index);
        for (const Item::Kind kind : { Item::Kind::Event, Item::Kind::Range })
            for (const int index : gone.value(kind)) if (Object(next, m_view, { kind, QString(), index })) montage[ListOf(kind)].erase(size_t(index));
        if (gone.contains(Item::Kind::Clip) && !m_clips.empty()) MontageData::RemoveClips(montage, gone.value(Item::Kind::Clip), ClipLengths());
        for (const char* list : { "animationEvents", "ranges" }) if (montage.contains(list) && montage[list].empty()) montage.erase(list);
        m_selected.clear();
    }
    else if (m_view.IsSpace())
    {
        QList<int> points;
        for (const Item& item : items) if (item.kind == Item::Kind::Point) points.push_back(item.index);
        std::sort(points.rbegin(), points.rend());
        for (const int index : points) next.spaces[m_view.space]["points"].erase(size_t(index));
        m_selected.clear();
    }
    else if (m_view.IsMachine())
    {
        View around = m_view;
        const QString id = around.steps.takeLast();
        Json* machine = Object(next, around, { Item::Kind::Node, id });
        if (!machine) return;
        QList<int> arrows;
        QStringList states;
        for (const Item& item : items)
        {
            if (item.kind == Item::Kind::Arrow) arrows.push_back(item.index);
            if (item.kind == Item::Kind::State) states.push_back(item.id);
        }
        std::sort(arrows.rbegin(), arrows.rend());
        for (const int index : arrows) (*machine)["arrows"].erase(size_t(index));

        Json left = Json::array(), ways = Json::array();
        for (const Json& state : machine->value("states", NoList)) if (!states.contains(Text(state, "name"))) left.push_back(state);
        for (Json arrow : machine->value("arrows", NoList))
        {
            Json from = Json::array();
            for (const Json& name : arrow.value("from", NoList)) if (!states.contains(Text(name))) from.push_back(name);
            if (from.empty() || states.contains(Text(arrow, "to"))) continue;
            arrow["from"] = from;
            ways.push_back(std::move(arrow));
        }
        (*machine)["states"] = left;
        (*machine)["arrows"] = ways;
        if (states.contains(Text(*machine, "start"))) (*machine)["start"] = left.empty() ? Json("") : left[0]["name"];
        m_selected.clear();
    }
    else
    {
        Json* graph = Graph(next, m_view);
        if (!graph) return;
        QStringList ids;
        for (const Item& item : items) if (item.kind == Item::Kind::Node) ids.push_back(item.id);
        const auto isLast = [&](const Json& input, const QString& self) {
            const Json& nodes = *NodesOf(*graph);
            return std::none_of(nodes.begin(), nodes.end(), [&](const Json& other) { return Text(other, "type") == "Input" && other["name"] == input["name"] && Text(other, "id") != self && !ids.contains(Text(other, "id")); });
        };
        for (const Json& node : *NodesOf(*graph))
            if (const QString id = Text(node, "id"); ids.contains(id) && KeepsInput(m_view, node) && isLast(node, id))
            {
                ids.removeAll(id);
                emit Said(QString("%1 has the inputs that it has in %2").arg(m_view.function, ParentName()));
            }
        if (ids.isEmpty()) { if (next.graph == m_state.graph) return; m_selected.clear(); Apply(std::move(next)); return; }

        // Without an input nothing can go in there any more. One that is still read by its name stays, like a variable.
        if (!m_view.function.isEmpty() && m_view.steps.isEmpty())
            for (const Json& node : *NodesOf(*graph))
            {
                const QString id = Text(node, "id"), name = Text(node, "name");
                if (!ids.contains(id) || Text(node, "type") != "Input" || !isLast(node, id)) continue;
                Json left = *graph;
                left["nodes"] = Json::array();
                for (const Json& each : *NodesOf(*graph)) if (!ids.contains(Text(each, "id"))) left["nodes"].push_back(each);
                int uses = 0;
                if (node.contains("valueType")) ForGraph(left, [&](Json& each) { uses += UsesIn(each, m_view.function, name, QString()); });
                if (uses > 0)
                {
                    emit Said(QString("\"%1\" is still used in %2 %3").arg(name).arg(uses).arg(uses == 1 ? "place" : "places"));
                    return;
                }
                CallInput(next, m_view.function, name, QString());
            }

        // Where a node had one pose going through it, the wire is closed again.
        QMap<QString, QString> through;
        for (Json& node : *NodesOf(*graph))
        {
            if (!ids.contains(Text(node, "id"))) continue;
            QStringList poses;
            for (const Json& field : PinsOf(node))
            {
                if (Text(field, "kind") == "pose") poses.push_back(Text(field, "name"));
                if (Text(field, "name") == "inputs") for (const Json& each : field["fields"]) if (Text(each, "kind") == "pose") poses.push_back("inputs." + Text(each, "name"));
            }
            const Json* from = poses.size() == 1 ? At(node, poses.first()) : nullptr;
            if (from && from->is_string()) through.insert(Text(node, "id"), Text(*from));
        }
        const auto behind = [&](QString id) {
            for (int i = 0; i < 100 && ids.contains(id); ++i) id = through.value(id);
            return id;
        };

        Json left = Json::array();
        for (Json& node : *NodesOf(*graph))
        {
            if (ids.contains(Text(node, "id"))) continue;
            {
                QList<QPair<Json*, std::string>> cut;
                ForWires(node, PinsOf(node), [&](Json& holder, const std::string& key, bool pose) {
                    const QString from = pose ? Text(holder[key]) : Text(holder[key], "node");
                    if (!ids.contains(from)) return;
                    const QString other = pose ? behind(from) : QString();
                    if (other.isEmpty()) cut.push_back({ &holder, key });
                    else holder[key] = S(other);
                });
                for (const auto& [holder, key] : cut) holder->erase(key);
            }
            left.push_back(std::move(node));
        }
        (*graph)["nodes"] = left;
        if (ids.contains(Text(*graph, "output"))) (*graph)["output"] = S(behind(Text(*graph, "output")));
        m_selected.clear();
    }
    Apply(std::move(next));
}

bool GraphEdit::WouldCircle(const QString& from, const QString& to) const
{
    if (to.isEmpty()) return false;
    if (from == to) return true;
    Json* graph = Graph(const_cast<State&>(m_state), m_view);
    Json* node = graph ? Find((*graph)["nodes"], "id", from) : nullptr;
    bool circle = false;
    if (node && Text(*node, "type") == "UseCachedPose")
        if (const Place cache = CacheOf(m_view, Text(*node, "name")); !cache.item.id.isEmpty() && cache.view == m_view) return WouldCircle(cache.item.id, to);
    if (node)
        ForWires(*node, PinsOf(*node), [&](Json& holder, const std::string& key, bool pose) {
            circle = circle || WouldCircle(pose ? Text(holder[key]) : Text(holder[key], "node"), to);
        });
    return circle;
}

bool GraphEdit::Connect(const QString& from, const QString& out, const End& to)
{
    if (Refuses(m_view)) return true;
    if (WouldCircle(from, to.node)) return false;
    State next = m_state;
    Json* graph = Graph(next, m_view);
    if (!graph) return false;
    if (to.node.isEmpty()) (*graph)["output"] = S(from);
    else if (Json* node = Find((*graph)["nodes"], "id", to.node))
    {
        const Json* source = Find((*graph)["nodes"], "id", from);
        if (source && GivesValue(*source))
        {
            Json wire = { { "node", S(from) } };
            if (!out.isEmpty()) wire["out"] = S(out);
            SetAt(*node, to.path, wire);
        }
        else SetAt(*node, to.path, S(from));
    }
    Apply(std::move(next));
    return true;
}

void GraphEdit::Disconnect(const End& to)
{
    if (Refuses(m_view)) return;
    State next = m_state;
    Json* graph = Graph(next, m_view);
    if (!graph) return;
    if (to.node.isEmpty()) (*graph)["output"] = "";
    else if (Json* node = Find((*graph)["nodes"], "id", to.node)) SetAt(*node, to.path, Json());
    Apply(std::move(next));
}

void GraphEdit::DisconnectOutput(const QString& from)
{
    if (Refuses(m_view)) return;
    State next = m_state;
    Json* graph = Graph(next, m_view);
    if (!graph) return;
    for (Json& node : (*graph)["nodes"])
        {
            QList<QPair<Json*, std::string>> cut;
            ForWires(node, PinsOf(node), [&](Json& holder, const std::string& key, bool pose) {
                if ((pose ? Text(holder[key]) : Text(holder[key], "node")) == from) cut.push_back({ &holder, key });
            });
            for (const auto& [holder, key] : cut) holder->erase(key);
        }
    if (Text(*graph, "output") == from) (*graph)["output"] = "";
    Apply(std::move(next));
}

void GraphEdit::AddState(const QPointF& at)
{
    if (Refuses(m_view)) return;
    if (!m_view.IsMachine()) return;
    const QStringList used = NamesOf("state");
    QString name = "State";
    for (int i = 2; used.contains(name); ++i) name = QString("State %1").arg(i);
    View around = m_view;
    const QString id = around.steps.takeLast();
    m_selected = { { Item::Kind::State, name } };
    Change([&](Json& machine) {
        machine["states"].push_back({ { "name", S(name) }, { "at", { qRound(at.x()), qRound(at.y()) } }, { "pose", { { "nodes", Json::array() }, { "output", "" } } } });
        if (Text(machine, "start").isEmpty()) machine["start"] = S(name);
    }, around, { Item::Kind::Node, id });
}

// Everywhere the state is meant: the start, the arrows, and the texts of the rules that ask for it.
void GraphEdit::RenameState(const View& view, const QString& name, const QString& to)
{
    if (Refuses(view)) return;
    const Json* before = MachineAt(view);
    if (!before || to.isEmpty() || to == name) return;
    for (const Json& state : before->value("states", NoList))
        if (Text(state, "name") == to) { emit Said(QString("there is a state \"%1\" already").arg(to)); emit Changed(); return; }

    View around = view;
    const QString id = around.steps.takeLast();
    State next = m_state;
    Json* machine = Object(next, around, { Item::Kind::Node, id });
    Find((*machine)["states"], "name", name)->operator[]("name") = S(to);
    if (Text(*machine, "start") == name) (*machine)["start"] = S(to);
    for (Json& arrow : (*machine)["arrows"])
    {
        if (Text(arrow, "to") == name) arrow["to"] = S(to);
        for (Json& from : arrow["from"]) if (Text(from) == name) from = S(to);
        for (const char* text : { "when", "time" })
            if (arrow.contains(text) && arrow[text].is_string())
                arrow[text] = S(Text(arrow, text).replace(QRegularExpression("\\b(TimeSince|StateWeight)\\(\"" + QRegularExpression::escape(name) + "\"\\)"), "\\1(\"" + to + "\")"));
    }
    for (Item& item : m_selected) if (item.kind == Item::Kind::State && item.id == name) item.id = to;
    const int depth = int(view.steps.size());
    if (m_view.function == view.function && m_view.steps.size() > depth && m_view.steps.mid(0, depth) == view.steps && m_view.steps[depth] == name) m_view.steps[depth] = to;
    Apply(std::move(next));
}

void GraphEdit::AddArrow(const QString& from, const QString& to)
{
    if (Refuses(m_view)) return;
    if (!m_view.IsMachine()) return;
    View around = m_view;
    const QString id = around.steps.takeLast();
    const Json* machine = NodeAt(around, id);
    if (!machine) return;
    m_selected = { { Item::Kind::Arrow, QString(), int(machine->value("arrows", NoList).size()) } };
    Change([&](Json& each) { each["arrows"].push_back({ { "from", { S(from) } }, { "to", S(to) }, { "when", "" }, { "time", 0.2 } }); }, around, { Item::Kind::Node, id });
}

void GraphEdit::AddPoint(const QString& clip, QPointF at)
{
    if (!m_view.IsSpace()) return;
    const Json* space = SpaceAt(m_view.space);
    const Json points = space->value("points", NoList);
    const Json& across = Named(*space, "x");
    const double low = Number(across, "min", 0), high = Number(across, "max", 1), step = (high - low) / 20;

    // Beside one that is there already.
    const auto taken = [&] { return std::any_of(points.begin(), points.end(), [&](const Json& other) { return other.contains("at") && std::abs(other["at"][0].get<double>() - at.x()) < step / 2 && (!space->contains("y") || std::abs(other["at"][1].get<double>() - at.y()) < step / 2); }); };
    for (int i = 0; i < 20 && taken(); ++i) at.rx() = at.x() + step > high ? low : at.x() + step;

    m_selected = { { Item::Kind::Point, QString(), int(points.size()) } };
    Change([&](Json& each) { each["points"].push_back({ { "clip", S(clip) }, { "at", { std::round(at.x() * 1000.0) / 1000.0, std::round(at.y() * 1000.0) / 1000.0 } } }); }, m_view, { Item::Kind::Output });
}

QStringList GraphEdit::SpacesOf(const Json& node) const
{
    const QString written = node.contains("space") ? GraphPaint::Written(node["space"]) : QString();
    QMap<int, QString> named;
    for (const QString& name : m_state.spaces.keys())
        if (const int at = int(written.indexOf(QRegularExpression("\\b" + QRegularExpression::escape(name) + "\\b"))); at >= 0) named[at] = name;
    return named.values();
}

QString GraphEdit::AxisOf(const Json& node, const QString& pin, const char* field) const
{
    if (Text(node, "type") != "BlendSpace" || (pin != "x" && pin != "y")) return QString();
    QStringList found;
    for (const QString& name : SpacesOf(node))
        if (const Json* space = SpaceAt(name); space && space->contains(S(pin)))
            if (const QString text = Text((*space)[S(pin)], field); !text.isEmpty() && !found.contains(text)) found.push_back(text);
    return found.join(" / ");
}

bool GraphEdit::HasPin(const Json& node, const QString& pin) const
{
    if (Text(node, "type") != "BlendSpace" || pin != "y" || node.contains("y")) return true;
    const QStringList spaces = SpacesOf(node);
    return spaces.isEmpty() || std::any_of(spaces.begin(), spaces.end(), [&](const QString& name) { const Json* space = SpaceAt(name); return space && space->contains("y"); });
}

QString GraphEdit::AddSpace(const QString& name)
{
    QString fresh = name;
    for (int i = 2; m_state.spaces.contains(fresh); ++i) fresh = QString("%1_%2").arg(name).arg(i);
    State next = m_state;
    next.spaces.insert(fresh, { { "x", { { "name", "X" }, { "min", -1 }, { "max", 1 } } }, { "y", { { "name", "Y" }, { "min", -1 }, { "max", 1 } } }, { "points", Json::array() } });
    Apply(std::move(next));
    return fresh;
}

void GraphEdit::RenameSpace(const QString& name, const QString& to)
{
    static const QRegularExpression fits("^[A-Za-z_][A-Za-z0-9_]*$");       // it is written in expressions
    if (to == name || !m_state.spaces.contains(name) || !IsNewSpace(name)) return;
    if (!fits.match(to).hasMatch()) { emit Said("a name has letters, digits and _"); return; }
    if (m_state.spaces.contains(to)) { emit Said(QString("there is a blend space \"%1\" already").arg(to)); return; }
    State next = m_state;
    next.spaces.insert(to, next.spaces.take(name));
    ForGraphs(next.graph, [&](Json& graph) {
        for (Json& node : graph["nodes"]) if (Text(node, "type") == "BlendSpace" && Text(node, "space") == name) node["space"] = S(to);
    });
    if (m_view.space == name) m_view.space = to;
    Apply(std::move(next));
}

void GraphEdit::RemoveFile(const View& view)
{
    State next = m_state;
    if (ReplacesParents(view))
    {
        next.spaces[view.space] = m_state.from->spaces[view.space];
        Apply(std::move(next));
        return;
    }
    if (ComesFromParent(view)) { emit Said(QString("It comes from %1").arg(ParentName())); return; }
    if (view.IsSpace()) next.spaces.remove(view.space);
    else if (const QString model = HomeOf(next, view.montage); !model.isEmpty()) OwnMeta(next, model).montages.remove(view.montage);
    if (m_view.IsFile() && m_view.space == view.space && m_view.montage == view.montage) { m_view = {}; m_selected.clear(); }
    Apply(std::move(next));
}

// ---------------------------------------------------------------------------------------------------------------------
// Montages

QStringList GraphEdit::ModelsOf(const State& state) const
{
    QStringList models;
    const auto note = [&models](const QString& model) { if (!model.isEmpty() && !models.contains(model)) models.push_back(model); };
    if (!IsOpen()) return models;
    note(Text(state.graph, "model"));
    if (models.isEmpty()) note(m_model.mid(m_workspace.GameFolder().size() + 1));
    for (const Json& each : state.graph.value("clipsFrom", NoList)) note(Text(each));
    if (state.from) for (const QString& each : state.from->models) note(each);
    return models;
}

QString GraphEdit::MetaPath(const QString& model) const { return Workspace::GameOf(m_path) + '/' + model + MetaEnd; }

const GraphEdit::Meta& GraphEdit::Read(const QString& model) const
{
    const auto found = m_read.constFind(model);
    return found != m_read.constEnd() ? *found : *m_read.insert(model, ReadMeta(MetaPath(model)));
}

const GraphEdit::Meta& GraphEdit::MetaOf(const State& state, const QString& model) const
{
    const auto found = state.metas.constFind(model);
    return found != state.metas.constEnd() ? *found : Read(model);
}

GraphEdit::Meta& GraphEdit::OwnMeta(State& state, const QString& model) const
{
    if (!state.metas.contains(model)) state.metas.insert(model, Read(model));
    return state.metas[model];
}

QString GraphEdit::HomeOf(const State& state, const QString& montage) const
{
    for (const QString& model : ModelsOf(state)) if (MetaOf(state, model).montages.contains(montage)) return model;
    return QString();
}

Json* GraphEdit::Montage(State& state, const QString& name) const
{
    const QString model = HomeOf(state, name);
    return model.isEmpty() ? nullptr : &OwnMeta(state, model).montages[name];
}

QString GraphEdit::ModelOfMontage(const QString& name) const { return QFileInfo(HomeOf(m_state, name)).completeBaseName(); }

// Only what changed is written into the file, and only slots and montages: the rest of it is the model's.
bool GraphEdit::SaveMetas(QString* error)
{
    for (const QString& model : QStringList(m_state.metas.keys() + m_saved.metas.keys()))
    {
        const Meta was = MetaOf(m_saved, model), now = MetaOf(m_state, model);
        if (was == now) continue;
        const auto change = [&was, &now](Json& root) {
            if (was.slotNames != now.slotNames)
            {
                root["slots"] = Json::array();
                for (const QString& slot : now.slotNames) root["slots"].push_back(S(slot));
                if (now.slotNames.isEmpty()) root.erase("slots");
            }
            if (was.montages == now.montages) return;
            Json list = Json::array();
            for (const Json& each : root.value("montages", NoList))
                if (const QString name = Text(each, "name"); !was.montages.contains(name) || now.montages.contains(name)) list.push_back(each);
            for (auto each = now.montages.cbegin(); each != now.montages.cend(); ++each)
            {
                if (was.montages.contains(each.key()) && was.montages.value(each.key()) == each.value()) continue;
                Json entry = each.value();
                entry["name"] = S(each.key());
                if (Json* before = Find(list, "name", each.key())) *before = std::move(entry);
                else list.push_back(std::move(entry));
            }
            root["montages"] = std::move(list);
            if (root["montages"].empty()) root.erase("montages");
        };
        const QString path = MetaPath(model);
        MetaFile own;
        const bool isOpen = m_workspace.File().Path().compare(path, Qt::CaseInsensitive) == 0;
        if (!isOpen && !own.Open(path, error)) return false;
        if (!(isOpen ? m_workspace.File() : own).ChangeFile(change, error)) return false;
        if (m_state.metas.contains(model)) m_saved.metas[model] = now;
        else m_saved.metas.remove(model);
    }
    return true;
}

QString GraphEdit::AddMontage(const QString& name, const QString& clip)
{
    QString fresh = name;
    for (int i = 2; m_montages.contains(fresh); ++i) fresh = QString("%1_%2").arg(name).arg(i);
    State next = m_state;
    Json montage = { { "clips", Json::array() } };
    if (!clip.isEmpty()) montage["clips"].push_back({ { "clip", S(clip) } });
    const QStringList used = UsedSlots();
    const auto here = std::find_if(m_slots.begin(), m_slots.end(), [&used](const QString& slot) { return used.contains(slot); });
    if (!m_slots.isEmpty()) montage["slot"] = S(here != m_slots.end() ? *here : m_slots.first());
    OwnMeta(next, ModelsOf(next).value(0)).montages.insert(fresh, montage);
    Apply(std::move(next));
    return fresh;
}

void GraphEdit::RenameMontage(const QString& name, const QString& to)
{
    if (to == name || !m_montages.contains(name)) return;
    if (!IsName(to)) { emit Said("a name has letters, digits, _ and -"); emit Changed(); return; }
    if (m_montages.contains(to)) { emit Said(QString("there is a montage \"%1\" already").arg(to)); emit Changed(); return; }
    State next = m_state;
    Meta& meta = OwnMeta(next, HomeOf(next, name));
    meta.montages.insert(to, meta.montages.take(name));
    if (m_view.montage == name) m_view.montage = to;
    Apply(std::move(next));
}

// ---------------------------------------------------------------------------------------------------------------------
// Slots

QString GraphEdit::AddSlot(const QString& name)
{
    if (!IsOpen()) return QString();
    QString fresh = name;
    for (int i = 2; m_slots.contains(fresh); ++i) fresh = QString("%1%2").arg(name).arg(i);
    State next = m_state;
    OwnMeta(next, ModelsOf(next).value(0)).slotNames.push_back(fresh);
    Apply(std::move(next));
    return fresh;
}

int GraphEdit::SlotUses(Json& json, const QString& slot, const QString& to)
{
    int uses = 0;
    if (json.is_string())
    {
        const QString text = Text(json);
        static const QRegularExpression call("\\b(?:Playing|SlotWeight)\\(\\s*([\"'])(.*?)\\1");
        QString now;
        qsizetype at = 0;
        for (auto each = call.globalMatch(text); each.hasNext();)
        {
            const QRegularExpressionMatch match = each.next();
            if (match.captured(2) != slot) continue;
            ++uses;
            now += text.mid(at, match.capturedStart(2) - at) + to;
            at = match.capturedEnd(2);
        }
        if (uses && !to.isEmpty()) json = S(now + text.mid(at));
        return uses;
    }
    if (json.is_object() && Text(json, "type") == "Slot" && Text(json, "name") == slot)
    {
        ++uses;
        if (!to.isEmpty()) json["name"] = S(to);
    }
    if (json.is_structured()) for (Json& each : json) uses += SlotUses(each, slot, to);
    return uses;
}

QStringList GraphEdit::OthersWith(const QString& slot) const
{
    QStringList names, home;
    for (const QString& model : ModelsOf(m_state)) if (MetaOf(m_state, model).slotNames.contains(slot)) home.push_back(model);
    const QString game = Workspace::GameOf(m_path);
    for (const File& file : FindFiles())
    {
        if (file.path.compare(m_path, Qt::CaseInsensitive) == 0 || Workspace::GameOf(file.path) != game) continue;
        State other;
        QString error;
        if (!Read(file.path, &other, &error)) continue;
        const QStringList models = ModelsOf(other);
        if (std::none_of(home.begin(), home.end(), [&models](const QString& model) { return models.contains(model); })) continue;
        Json own = FileOf(other);                                             // without what is its parent's
        if (SlotUses(own, slot) > 0) names.push_back(file.name);
    }
    return names;
}

void GraphEdit::RenameSlot(const QString& name, const QString& to)
{
    if (to == name || !m_slots.contains(name)) return;
    if (!IsName(to)) { emit Said("a name has letters, digits, _ and -"); emit Changed(); return; }
    if (m_slots.contains(to)) { emit Said(QString("there is a slot \"%1\" already").arg(to)); emit Changed(); return; }
    if (Json theirs = IsChild() ? m_state.from->graph : Json(); SlotUses(theirs, name) > 0) { emit Said(QString("%1 uses it. Open that to rename it").arg(ParentName())); emit Changed(); return; }
    const QStringList others = OthersWith(name);

    State next = m_state;
    for (const QString& model : ModelsOf(next))
    {
        const Meta was = MetaOf(next, model);
        if (was.slotNames.contains(name)) OwnMeta(next, model).slotNames.replace(was.slotNames.indexOf(name), to);
        for (auto each = was.montages.cbegin(); each != was.montages.cend(); ++each) if (Text(each.value(), "slot") == name) OwnMeta(next, model).montages[each.key()]["slot"] = S(to);
    }
    SlotUses(next.graph, name, to);
    Apply(std::move(next));
    if (!others.isEmpty()) emit Said(QString("\"%1\" is still used in %2").arg(name, others.join(", ")));
}

void GraphEdit::RemoveSlot(const QString& name)
{
    if (!m_slots.contains(name)) return;
    QStringList users;
    if (Json graph = m_state.graph; SlotUses(graph, name) > 0) users.push_back("this graph");
    for (auto each = m_montages.cbegin(); each != m_montages.cend(); ++each) if (Text(each.value(), "slot") == name) users.push_back(each.key());
    users += OthersWith(name);
    if (!users.isEmpty()) { emit Said(QString("\"%1\" is still used by %2").arg(name, users.join(", "))); return; }
    State next = m_state;
    for (const QString& model : ModelsOf(next)) if (MetaOf(next, model).slotNames.contains(name)) OwnMeta(next, model).slotNames.removeAll(name);
    Apply(std::move(next));
}

MontageData::LengthOf GraphEdit::ClipLengths() const
{
    return [this](const QString& name) {
        for (const Json& clip : m_clips) if (Text(clip, "name") == name) return Number(clip, "length");
        return 0.0;
    };
}

double GraphEdit::MontageLength() const
{
    const Json* montage = MontageAt(m_view.montage);
    return montage ? MontageData::Length(*montage, ClipLengths()) : 0.0;
}

void GraphEdit::SetMontage(const Json& montage, const QString& gesture)
{
    if (!m_view.IsMontage() || m_clips.empty()) return;                       // without the clips nobody knows how long it is
    State next = m_state;
    if (Json* own = Montage(next, m_view.montage)) *own = montage;
    Apply(std::move(next), gesture);
}

void GraphEdit::SetNext(int section, const Json& next)
{
    Change([&](Json& each) {
        if (next.is_discarded()) each.erase("next");
        else each["next"] = next;
    }, m_view, { Item::Kind::Section, QString(), section });
}

// The node of the graph a montage plays in.
Json GraphEdit::SlotOf(const Json* montage) const
{
    Json found;
    if (!montage) return found;
    const QStringList known = UsedSlots();
    const QString name = Text(*montage, "slot").isEmpty() && !known.isEmpty() ? known.first() : Text(*montage, "slot");
    Json root = m_state.graph;
    ForGraphs(root, [&](Json& graph) {
        for (const Json& node : graph["nodes"]) if (found.is_null() && Text(node, "type") == "Slot" && Text(node, "name") == name) found = node;
    });
    return found;
}

bool GraphEdit::HasSlot() const { return !m_view.IsMontage() || !SlotOf(MontageAt(m_view.montage)).is_null(); }

double GraphEdit::BlendTime(bool out) const
{
    const Json* montage = MontageAt(m_view.montage);
    const char* key = out ? "blendOut" : "blendIn";
    if (montage && montage->contains(key)) return Number(*montage, key);
    for (const Json& field : FieldsOf(m_view, { Item::Kind::Output })) if (Text(field, "name") == key) return Number(field, "default");
    return 0.0;
}

QStringList GraphEdit::NotifyNames(Item::Kind kind) const
{
    QStringList names;
    const char* key = kind == Item::Kind::Event ? "eventName" : "name";
    const auto note = [&names](const QString& name) { if (!name.isEmpty() && !names.contains(name)) names.push_back(name); };
    for (const Json& montage : m_montages) for (const Json& each : MontageData::List(montage, ListOf(kind))) note(Text(each, key));
    for (const Json& clip : m_workspace.File().Root().value("animations", NoList)) for (const Json& each : clip.value(ListOf(kind), NoList)) note(Text(each, key));
    names.sort(Qt::CaseInsensitive);
    return names;
}

// One value of what is selected on a montage. What lies on a clip goes along with it.
void GraphEdit::SetOnMontage(Json& montage, const QList<Item>& items, const QString& path, const Json& value) const
{
    const MontageData::LengthOf lengths = ClipLengths();
    const double length = MontageData::Length(montage, lengths);
    for (const Item& item : items)
    {
        if (item.kind == Item::Kind::Output) { SetAt(montage, path, value); continue; }
        const char* key = ListOf(item.kind);
        if (!key || !montage.contains(key) || item.index < 0 || item.index >= int(montage[key].size())) continue;
        Json one = montage[key][size_t(item.index)];
        if (item.kind == Item::Kind::Section && path == "name") { MontageData::RenameSection(montage, item.index, Text(value)); continue; }
        SetAt(one, path, value);

        if (item.kind == Item::Kind::Clip)
        {
            if (path == "clip") { one.erase("from"); one.erase("to"); }
            const double whole = lengths(Text(one, "clip"));
            const double to = one.contains("to") ? Number(one, "to") : whole;
            if (path == "from" && whole > 0.0) one["from"] = qBound(0.0, Number(one, "from"), qMax(0.0, to - MontageData::Shortest));
            if (path == "to" && whole > 0.0 && one.contains("to")) one["to"] = qBound(qMin(whole, Number(one, "from") + MontageData::Shortest), Number(one, "to"), whole);
            if (one.contains("from") && Number(one, "from") <= 0.0) one.erase("from");
            if (whole > 0.0 && one.contains("to") && Number(one, "to") >= whole - 0.0005) one.erase("to");
            if (one.contains("rate") && Number(one, "rate") == 1.0) one.erase("rate");
            if (m_clips.empty()) montage[key][size_t(item.index)] = one;
            else MontageData::SetClip(montage, item.index, one, lengths);
            continue;
        }
        if (length > 0.0)
        {
            if (path == "at" || path == "time") one[S(path)] = qBound(0.0, Number(one, S(path).c_str()), length);
            if (path == "start") one["start"] = qBound(0.0, Number(one, "start"), qMax(0.0, Number(one, "end") - 0.01));
            if (path == "end") one["end"] = qBound(qMin(length, Number(one, "start") + 0.01), Number(one, "end"), length);
        }
        montage[key][size_t(item.index)] = one;
    }
}

QString GraphEdit::AddFunction(const QString& name)
{
    if (Refuses({})) return QString();
    const Json functions = m_state.graph.value("functions", Json::object());
    QString fresh = name;
    for (int i = 2; functions.contains(S(fresh)); ++i) fresh = QString("%1 %2").arg(name).arg(i);
    State next = m_state;
    next.graph["functions"][S(fresh)] = { { "nodes", Json::array() }, { "output", "" }, { "outputAt", { 0, 0 } } };
    Apply(std::move(next));
    return fresh;
}

void GraphEdit::RenameFunction(const QString& name, const QString& to)
{
    if (Refuses({})) return;
    if (to.isEmpty() || to == name || !m_state.graph.value("functions", Json::object()).contains(S(name))) return;
    if (m_state.graph["functions"].contains(S(to))) { emit Said(QString("there is a function \"%1\" already").arg(to)); return; }
    State next = m_state;
    next.graph["functions"][S(to)] = next.graph["functions"][S(name)];
    next.graph["functions"].erase(S(name));
    ForGraphs(next.graph, [&](Json& graph) {
        for (Json& node : graph["nodes"]) if (Text(node, "type") == "Function" && Text(node, "function") == name) node["function"] = S(to);
    });
    if (m_view.function == name) m_view.function = to;
    Apply(std::move(next));
}

bool GraphEdit::KeepsInput(const View& view, const Json& node) const
{
    return Text(node, "type") == "Input" && view.steps.isEmpty() && Overrides(view.function) && InputsOf(view.function).contains(Text(node, "name"));
}

// In the function, also inside of its states, and at every call of it.
void GraphEdit::RenameInput(const QString& function, const QString& name, const QString& to)
{
    static const QRegularExpression fits("^[A-Za-z_][^.]*$");
    if (Refuses({ function, {}, {} }) || to.isEmpty() || to == name) return;
    if (!fits.match(to).hasMatch()) { emit Said("A name starts with a letter and has no point in it"); return; }
    if (Overrides(function)) { emit Said(QString("%1 has the inputs that it has in %2").arg(function, ParentName())); return; }
    if (InputsOf(function).contains(to)) { emit Said(QString("there is an input \"%1\" already").arg(to)); return; }
    const std::vector<Json> inputs = InputNodes(function);
    if (std::any_of(inputs.begin(), inputs.end(), [&](const Json& input) { return Text(input, "name") == name && input.contains("valueType"); }) && !IsFree(to, false)) return;
    State next = m_state;
    ForGraph(next.graph["functions"][S(function)], [&](Json& graph) {
        for (Json& node : graph["nodes"]) if (Text(node, "type") == "Input" && Text(node, "name") == name) node["name"] = S(to);
        UsesIn(graph, function, name, to);
    });
    CallInput(next, function, name, to);
    Apply(std::move(next));
}

void GraphEdit::RemoveFunction(const QString& name)
{
    if (Refuses({})) return;
    State next = m_state;
    bool used = false;
    ForGraphs(next.graph, [&](Json& graph) {
        for (const Json& node : graph["nodes"]) used = used || (Text(node, "type") == "Function" && Text(node, "function") == name);
    });
    if (used) { emit Said(QString("\"%1\" is still used in the graph").arg(name)); return; }
    next.graph["functions"].erase(S(name));
    Apply(std::move(next));
}

// Every graph there is: of the file, of its functions, of all states.
void GraphEdit::ForGraphs(Json& root, const std::function<void(Json&)>& visit) const { ForGraphs(root, [&](Json& graph, const QString&) { visit(graph); }); }

void GraphEdit::ForGraphs(Json& root, const std::function<void(Json&, const QString& function)>& visit) const
{
    if (root.contains("graph")) ForGraph(root["graph"], [&](Json& graph) { visit(graph, QString()); });
    if (root.contains("functions") && root["functions"].is_object())
        for (auto& [name, graph] : root["functions"].items()) ForGraph(graph, [&, function = QString::fromStdString(name)](Json& each) { visit(each, function); });
}

void GraphEdit::ForGraph(Json& graph, const std::function<void(Json&)>& visit)
{
    if (!graph.is_object()) return;
    NodesOf(graph);
    visit(graph);
    for (Json& node : graph["nodes"])
        if (node.contains("states") && node["states"].is_array())
            for (Json& state : node["states"]) if (state.contains("pose")) ForGraph(state["pose"], visit);
}

// ---------------------------------------------------------------------------------------------------------------------
// Variables and comments

bool GraphEdit::IsPlainName(const QString& name)
{
    static const QRegularExpression fits("^[A-Za-z_][A-Za-z0-9_]*$");
    return fits.match(name).hasMatch() && !QStringList{ "and", "or", "not", "true", "false", "null" }.contains(name);
}

// The value inputs of all functions.
QStringList GraphEdit::InputNames() const
{
    QStringList names;
    for (const auto& [function, graph] : Named(m_state.graph, "functions").items())
        for (const Json& input : ChildGraph::InputNodesOf(graph)) if (input.contains("valueType")) names.push_back(Text(input, "name"));
    return names;
}

bool GraphEdit::IsFree(const QString& name, bool variable)
{
    const bool function = std::any_of(m_functions.begin(), m_functions.end(), [&](const Json& each) { return Text(each, "name") == name; });
    const QString wrong = !IsPlainName(name) ? "a name has letters, digits and _" : function ? QString("\"%1\" is a function of expressions").arg(name) : Variable(name) ? QString("there is a variable \"%1\" already").arg(name)
        : variable && InputNames().contains(name) ? QString("a function has an input \"%1\" already").arg(name) : QString();
    if (wrong.isEmpty()) return true;
    emit Said(wrong);
    emit Changed();
    return false;
}

QString GraphEdit::AddVariable(const QString& type)
{
    if (!IsOpen() || Refuses({})) return QString();
    const QStringList used = NamesOf("variable") + InputNames();
    const QString first = FirstNameOf(type);
    QString name = first;
    for (int i = 2; used.contains(name); ++i) name = QString("%1%2").arg(first).arg(i);

    Json variable = { { "name", S(name) }, { "type", S(type) } };
    if (type == "enum") variable["entries"] = { "First", "Second" };
    State next = m_state;
    if (!next.graph.contains("variables") || !next.graph["variables"].is_array()) next.graph["variables"] = Json::array();
    next.graph["variables"].push_back(variable);
    m_selected = { { Item::Kind::Variable, name } };
    Apply(std::move(next));
    return name;
}

int GraphEdit::UsesOf(Json& root, const QString& variable, const QString& to) const
{
    int uses = 0;
    ForGraphs(root, [&](Json& graph, const QString& function) { uses += UsesIn(graph, function, variable, to); });
    return uses;
}

int GraphEdit::UsesIn(Json& graph, const QString& function, const QString& name, const QString& to) const
{
    int uses = 0;
    for (Json& node : graph["nodes"])
    {
        const auto held = [&](const char* key) { if (Text(node, key) == name) { ++uses; if (!to.isEmpty()) node[key] = S(to); } };
        if (Text(node, "type") == "Variable") held("name");
        if (Text(node, "type") == "Input") held("enum");
        ForTexts(node, PinsOf(node, function), [&](Json& text, const QString& of) {
            const QString was = Text(text);
            if ((of == "clip" || of == "mask" || of == "blend space") && NamesOf(of).contains(was)) return;      // the name of a clip, not of the variable
            const QString now = Replaced(was, name, to);
            if (now == was) return;
            ++uses;
            if (!to.isEmpty()) text = S(now);
        });
    }
    return uses;
}

void GraphEdit::RenameVariable(const QString& name, const QString& to)
{
    if (to == name || !Variable(name) || Refuses({})) return;
    if (!IsFree(to, true)) return;
    State next = m_state;
    Find(next.graph["variables"], "name", name)->operator[]("name") = S(to);
    UsesOf(next.graph, name, to);
    if (next.graph.contains("ground")) for (Json& each : next.graph["ground"]) if (Text(each) == name) each = S(to);
    for (Item& item : m_selected) if (item.kind == Item::Kind::Variable && item.id == name) item.id = to;
    if (m_set.contains(name)) m_set.insert(to, m_set.take(name));
    Apply(std::move(next));
    if (m_set.contains(to)) SetVariable(to, m_set.value(to));
}

void GraphEdit::RemoveVariable(const QString& name)
{
    if (Refuses({})) return;
    State next = m_state;
    if (const int uses = UsesOf(next.graph, name); uses > 0)
    {
        emit Said(QString("\"%1\" is still used in %2 %3").arg(name).arg(uses).arg(uses == 1 ? "place" : "places"));
        return;
    }
    Json left = Json::array();
    for (const Json& variable : Variables()) if (Text(variable, "name") != name) left.push_back(variable);
    next.graph["variables"] = left;
    for (const char* way : { "forward", "right" }) if (Text(Named(next.graph, "ground"), way) == name) next.graph["ground"].erase(way);
    m_set.remove(name);
    m_selected.clear();
    Apply(std::move(next));
}

void GraphEdit::MoveVariable(const QString& name, int by)
{
    if (Refuses({})) return;
    const int from = int(NamesOf("variable").indexOf(name)), to = from + by;
    if (from < 0 || to < 0 || to >= int(Variables().size())) return;
    State next = m_state;
    std::swap(next.graph["variables"][size_t(from)], next.graph["variables"][size_t(to)]);
    Apply(std::move(next));
}

// Also where the variable is compared with it, and where a blend has a pose for it.
void GraphEdit::RenameEntry(const QString& variable, int index, const QString& to)
{
    if (Refuses({})) return;
    const Json* before = Variable(variable);
    if (!before || !before->contains("entries") || index < 0 || index >= int((*before)["entries"].size())) return;
    const QString was = Text((*before)["entries"][size_t(index)]);
    if (to == was) return;
    const Json& entries = (*before)["entries"];
    if (!IsPlainName(to) || std::find(entries.begin(), entries.end(), Json(S(to))) != entries.end())
    {
        emit Said(IsPlainName(to) ? QString("\"%1\" is there already").arg(to) : "a name has letters, digits and _");
        emit Changed();
        return;
    }

    State next = m_state;
    Json& own = *Find(next.graph["variables"], "name", variable);
    own["entries"][size_t(index)] = S(to);
    if (Text(own, "default") == was) own["default"] = S(to);
    const QString entry = QRegularExpression::escape(was);
    ForGraphs(next.graph, [&](Json& graph, const QString& function) {
        // The inputs of a function that take the same entries are compared with them as well.
        QStringList names{ variable };
        for (const Json& input : InputNodes(function)) if (Text(input, "valueType") == "enum" && Text(input, "enum") == variable) names.push_back(Text(input, "name"));
        const auto readsIt = [&](const Json& node) { return (Text(node, "type") == "Variable" || Text(node, "type") == "Input") && names.contains(Text(node, "name")); };
        const QString any = "(?:" + names.join('|') + ')';
        const QRegularExpression after("\\b(" + any + "\\s*(?:==|!=)\\s*)" + entry + "\\b"), front("\\b" + entry + "(\\s*(?:==|!=)\\s*" + any + ")\\b");
        for (Json& node : graph["nodes"])
        {
            const QString kind = Text(node, "type");
            ForTexts(node, PinsOf(node, function), [&](Json& text, const QString&) { text = S(Text(text).replace(after, "\\1" + to).replace(front, to + "\\1")); });
            if (kind == "Input" && Text(node, "enum") == variable && Text(node, "default") == was) node["default"] = S(to);
            if ((kind == "Function" || kind == "Parent") && node.contains("inputs"))
                for (const Json& input : InputNodes(kind == "Parent" ? function : Text(node, "function")))
                    if (Text(input, "enum") == variable && Text(node["inputs"], Text(input, "name").toStdString().c_str()) == was) node["inputs"][Text(input, "name").toStdString()] = S(to);
            const auto reads = [&](const char* pin) {
                if (!node.contains(pin)) return false;
                const Json* source = node[pin].is_object() ? Find(graph["nodes"], "id", Text(node[pin], "node")) : nullptr;
                return names.contains(Text(node, pin)) || (source && readsIt(*source));
            };
            if (kind == "BlendByEnum" && reads("value"))
            {
                if (Text(node, "others") == was) node["others"] = S(to);
                if (node.contains("entries")) for (Json& each : node["entries"]) if (Text(each, "value") == was) each["value"] = S(to);
            }
            if (kind == "Equal" || kind == "NotEqual")
                for (const auto& [pin, other] : { std::pair("a", "b"), std::pair("b", "a") }) if (reads(pin) && Text(node, other) == was) node[other] = S(to);
        }
    });
    if (Text(m_set.value(variable)) == was) m_set.insert(variable, S(to));
    Apply(std::move(next));
    if (m_set.contains(variable)) SetVariable(variable, m_set.value(variable));
}

const Json& GraphEdit::Comments(const View& view) const
{
    const Json* holder = Holder(const_cast<State&>(m_state), view);
    return holder && holder->contains("comments") && (*holder)["comments"].is_array() ? (*holder)["comments"] : NoList;
}

QString GraphEdit::AddComment(const QRectF& around)
{
    if (Refuses(m_view)) return QString();
    State next = m_state;
    Json* holder = Holder(next, m_view);
    if (!holder) return QString();
    const QString id = "c" + FreshId(Json::object()).mid(1);
    if (!holder->contains("comments")) (*holder)["comments"] = Json::array();
    (*holder)["comments"].push_back({ { "id", S(id) }, { "text", "Comment" }, { "at", { qRound(around.left()), qRound(around.top()) } }, { "size", { qRound(around.width()), qRound(around.height()) } } });
    m_selected = { { Item::Kind::Comment, id } };
    Apply(std::move(next));
    return id;
}

namespace { Json g_copied, g_copiedComments, g_copiedOnMontage; }

void GraphEdit::Copy()
{
    if (m_view.IsMontage())
    {
        Json copied = Json::object();
        for (const Item& item : m_selected)
            if (const char* key = item.kind == Item::Kind::Section ? nullptr : ListOf(item.kind))
                if (const Json* object = ObjectOf(m_view, item)) copied[key].push_back(*object);
        if (!copied.empty()) g_copiedOnMontage = copied;
        return;
    }
    if (!m_view.IsPose()) return;
    Json nodes = Json::array(), comments = Json::array();
    for (const Item& item : m_selected)
        if (const Json* object = item.kind == Item::Kind::Node || item.kind == Item::Kind::Comment ? ObjectOf(m_view, item) : nullptr) (item.kind == Item::Kind::Node ? nodes : comments).push_back(*object);
    if (nodes.empty() && comments.empty()) return;
    g_copied = nodes;
    g_copiedComments = comments;
}

void GraphEdit::Paste(const QPointF& at)
{
    if (Refuses(m_view)) return;
    State next = m_state;
    if (m_view.IsMontage())
    {
        // The first of them comes to the time; clips behind the one that plays there.
        if (!g_copiedOnMontage.is_object() || m_clips.empty()) return;
        Json& montage = *Montage(next, m_view.montage);
        const MontageData::LengthOf lengths = ClipLengths();
        QList<Item> pasted;
        const QList<MontageData::Piece> pieces = MontageData::Pieces(montage, lengths);
        int before = 0;
        while (before < pieces.size() && pieces[before].start <= at.x() + 0.0005) ++before;
        for (const Json& clip : MontageData::List(g_copiedOnMontage, "clips"))
        {
            MontageData::InsertClip(montage, before, clip, lengths);
            pasted.push_back({ Item::Kind::Clip, QString(), before++ });
        }
        double first = 1e9;
        for (const Json& event : MontageData::List(g_copiedOnMontage, "animationEvents")) first = std::min(first, Number(event, "time"));
        for (const Json& range : MontageData::List(g_copiedOnMontage, "ranges")) first = std::min(first, Number(range, "start"));
        const double length = MontageData::Length(montage, lengths);
        for (const Item::Kind kind : { Item::Kind::Event, Item::Kind::Range })
            for (const Json& each : MontageData::List(g_copiedOnMontage, ListOf(kind)))
            {
                Json& list = montage[ListOf(kind)];
                list.push_back(each);
                pasted.push_back({ kind, QString(), int(list.size()) - 1 });
                MontageData::Shift(montage, ListOf(kind), int(list.size()) - 1, at.x() - first, length);
            }
        m_selected = pasted;
        Apply(std::move(next));
        return;
    }
    Json* graph = m_view.IsPose() ? Graph(next, m_view) : nullptr;
    if (!graph || (g_copied.empty() && g_copiedComments.empty())) return;

    // What has no place here stays away: an input outside of a function, a call to the parent's where nothing is overridden.
    Json nodes = Json::array();
    QStringList inputs = InputsOf(m_view.function);
    const auto isThere = [&](const Json& node) {
        const Json* same = Known(Text(node, "name"));
        return same && inputs.contains(Text(node, "name")) && (*same)["type"] == node["valueType"];
    };
    for (Json node : g_copied)
    {
        const QString type = Text(node, "type"), name = Text(node, "name");
        if (type == "Parent" && !Overrides(m_view.function)) continue;
        if (type == "Function" && Text(node, "function") == m_view.function) continue;
        if (type == "Input" && !m_view.steps.isEmpty() && !inputs.contains(name)) continue;
        if (type == "Input" && m_view.steps.isEmpty())
        {
            if (m_view.function.isEmpty()) continue;
            if (node.contains("valueType") && isThere(node)) { nodes.push_back(std::move(node)); continue; }      // the same value, once more
            if (Overrides(m_view.function)) continue;
            const QString of = Text(node, "valueType");
            QString own = name;
            for (int i = 2; inputs.contains(own) || (!of.isEmpty() && Variable(own)); ++i) own = QString(of.isEmpty() ? "%1 %2" : "%1%2").arg(name).arg(i);
            node["name"] = S(own);
            inputs.push_back(own);
        }
        nodes.push_back(std::move(node));
    }

    // A second one of a cached pose has a name of its own, and what was copied along uses that one.
    QMap<QString, QString> caches;
    for (Json& node : nodes)
    {
        const QString name = Text(node, "name");
        if (Text(node, "type") != "CachePose" || CacheOf(m_view, name).item.id.isEmpty()) continue;
        QString own = name;
        for (int i = 2; !CacheOf(m_view, own).item.id.isEmpty() || caches.values().contains(own); ++i) own = QString("%1%2").arg(name).arg(i);
        caches.insert(name, own);
        node["name"] = S(own);
    }
    for (Json& node : nodes) if (Text(node, "type") == "UseCachedPose" && caches.contains(Text(node, "name"))) node["name"] = S(caches.value(Text(node, "name")));

    double left = 1e9, top = 1e9;
    for (const Json* list : { &std::as_const(nodes), &std::as_const(g_copiedComments) }) for (const Json& node : *list)
        if (node.contains("at")) { left = std::min(left, node["at"][0].get<double>()); top = std::min(top, node["at"][1].get<double>()); }

    QMap<QString, QString> fresh;
    m_selected.clear();
    for (const Json& node : nodes)
    {
        const QString id = FreshId(*graph);
        fresh.insert(Text(node, "id"), id);
        m_selected.push_back({ Item::Kind::Node, id });
    }
    for (Json node : nodes)
    {
        node["id"] = S(fresh.value(Text(node, "id")));
        node["at"] = { qRound(node["at"][0].get<double>() - left + at.x()), qRound(node["at"][1].get<double>() - top + at.y()) };
        {
            QList<QPair<Json*, std::string>> cut;
            ForWires(node, PinsOf(node), [&](Json& holder, const std::string& key, bool pose) {
                const QString from = pose ? Text(holder[key]) : Text(holder[key], "node");
                if (!fresh.contains(from)) cut.push_back({ &holder, key });
                else if (pose) holder[key] = S(fresh.value(from));
                else holder[key]["node"] = S(fresh.value(from));
            });
            for (const auto& [holder, key] : cut) holder->erase(key);
        }
        NodesOf(*graph)->push_back(std::move(node));
    }
    for (Json comment : g_copiedComments)
    {
        const QString id = "c" + FreshId(Json::object()).mid(1);
        comment["id"] = S(id);
        comment["at"] = { qRound(comment["at"][0].get<double>() - left + at.x()), qRound(comment["at"][1].get<double>() - top + at.y()) };
        if (!graph->contains("comments")) (*graph)["comments"] = Json::array();
        (*graph)["comments"].push_back(std::move(comment));
        m_selected.push_back({ Item::Kind::Comment, id });
    }
    Apply(std::move(next));
}

void GraphEdit::Duplicate()
{
    if (Refuses(m_view)) return;
    if (m_view.IsMontage())
    {
        const Json kept = std::exchange(g_copiedOnMontage, Json());
        Copy();
        double at = 0.0;
        const QList<MontageData::Piece> pieces = MontageData::Pieces(*MontageAt(m_view.montage), ClipLengths());
        for (const Item& item : m_selected)
            if (const Json* object = ObjectOf(m_view, item))
                at = qMax(at, item.kind == Item::Kind::Clip ? (item.index < pieces.size() ? pieces[item.index].start : 0.0) : Number(*object, object->contains("time") ? "time" : "start") + 0.1);
        Paste({ at, 0.0 });
        g_copiedOnMontage = kept;
        return;
    }
    const Json kept = g_copied, keptComments = g_copiedComments;
    g_copied = g_copiedComments = Json();
    Copy();
    double left = 1e9, top = 1e9;
    for (const Json* list : { &g_copied, &g_copiedComments }) for (const Json& node : *list)
        if (node.contains("at")) { left = std::min(left, node["at"][0].get<double>()); top = std::min(top, node["at"][1].get<double>()); }
    if (left < 1e9) Paste({ left + 40, top + 40 });
    g_copied = kept;
    g_copiedComments = keptComments;
}

void GraphEdit::SetRoot(const char* key, const Json& value)
{
    State next = m_state;
    if (value.is_null()) next.graph.erase(key);
    else next.graph[key] = value;
    Apply(std::move(next));
}

QStringList GraphEdit::SkeletonFiles() const
{
    QStringList names;
    const QString end = ".skeleton.json";
    QStringList folders{ Folder() };
    if (IsChild()) for (const QString& file : m_state.from->files) folders.push_back(QFileInfo(file).path());
    folders.removeDuplicates();
    for (const QString& folder : folders)
        for (const QString& file : QDir(folder).entryList({ "*" + end }, QDir::Files)) if (!names.contains(file.chopped(end.size()))) names.push_back(file.chopped(end.size()));
    return names;
}

QStringList GraphEdit::ModelFiles() const
{
    QStringList names;
    QDirIterator files(m_workspace.GameFolder() + "/GameData", { "*.glb", "*.gltf", "*.fbx" }, QDir::Files, QDirIterator::Subdirectories);
    while (files.hasNext())
        if (const QString name = files.nextFileInfo().filePath().mid(m_workspace.GameFolder().size() + 1); !m_model.endsWith('/' + name)) names.push_back(name);
    names.sort(Qt::CaseInsensitive);
    return names;
}

void GraphEdit::Swap(const QString& path, int from, int to)
{
    if (m_selected.size() != 1) return;
    Change([&](Json& object) {
        Json* list = const_cast<Json*>(At(object, path));
        if (list && list->is_array() && std::min(from, to) >= 0 && std::max(from, to) < int(list->size())) std::swap((*list)[size_t(from)], (*list)[size_t(to)]);
    }, m_view, m_selected.first());
}

void GraphEdit::SetMuted(const View& view, const QString& id, bool muted)
{
    if (muted) m_muted.insert(view.Key() + id);
    else m_muted.remove(view.Key() + id);
    Send();
    emit Changed();
}

// ---------------------------------------------------------------------------------------------------------------------
// The preview

void GraphEdit::SetActive(bool active)
{
    if (m_active == active) return;
    m_active = active;
    active ? m_tick.start() : m_tick.stop();
    if (active) { Send(); return; }
    m_running = false;
    m_watched.clear();
    m_now = Json::object();
    if (PreviewProcess* preview = m_workspace.Preview()) { preview->Forget("graph"); preview->Call("graph", { { "on", false } }); }
}

// The preview gets the whole graph after every change. What a character remembers goes on by the ids of its nodes.
void GraphEdit::Send()
{
    PreviewProcess* preview = m_workspace.Preview();
    if (!m_active || !preview || !m_workspace.IsShown()) return;

    if (m_told != preview)
    {
        m_told = preview;
        preview->Call("api", Json::object(), [this](const Json& answer) {
            const Json& api = Named(answer, "api");
            m_nodeTypes = api.value("nodes", Json::array());
            for (Json& type : m_nodeTypes) if (Text(type, "type") == "Slot") if (Json* name = Find(type["fields"], "name", "name")) (*name)["type"] = "slot", (*name)["label"] = "Slot";   // one of the list
            for (Json& type : m_nodeTypes) if (Text(type, "type") == "UseCachedPose") if (Json* name = Find(type["fields"], "name", "name")) (*name)["type"] = "cached pose";
            m_functions = api.value("functions", Json::array());
            FindChanges();                                    // now with the names of the values
            emit Changed();
        });
    }
    if (!IsOpen()) { if (m_running) preview->Call("graph", { { "on", false } }); m_running = false; return; }

    State sent = m_state;
    const std::function<void(const View&)> mute = [&](const View& view) {
        Json* graph = Graph(sent, view);
        if (!graph) return;
        for (Json& node : *NodesOf(*graph))
        {
            if (IsMuted(view, Text(node, "id"))) node["muted"] = true;
            for (const Json& state : node.value("states", NoList))
            {
                View inside = view;
                inside.steps << Text(node, "id") << Text(state, "name");
                mute(inside);
            }
        }
    };
    if (!m_muted.isEmpty())
    {
        mute({});
        for (const auto& [name, graph] : Named(m_state.graph, "functions").items()) mute({ QString::fromStdString(name), {}, {} });
    }

    // Those whose files are still there but not wanted any more are null. Of slots and montages the game gets all that there are.
    Json spaces = Json::object(), montages = Json::object(), slotNames = Json::array();
    for (const QString& name : m_saved.spaces.keys()) if (!sent.spaces.contains(name)) spaces[S(name)] = nullptr;
    for (auto each = sent.spaces.cbegin(); each != sent.spaces.cend(); ++each) spaces[S(each.key())] = each.value();
    for (auto each = m_montages.cbegin(); each != m_montages.cend(); ++each) montages[S(each.key())] = each.value();
    for (const QString& slot : m_slots) slotNames.push_back(S(slot));
    const QString folder = Folder().mid(m_workspace.GameFolder().size() + 1);
    const QString path = m_path;
    preview->CallLatest("graph", "graph", { { "content", FileOf(sent) }, { "folder", S(folder) }, { "name", S(Name()) }, { "blendSpaces", spaces }, { "montages", montages }, { "slots", slotNames }, { "model", S(m_model.mid(m_workspace.GameFolder().size() + 1)) } }, [this, path](const Json& answer) {
        if (path != m_path || !m_active) return;
        const bool first = !m_running;
        m_running = answer.value("ok", false);
        m_trouble = m_running ? QString() : Text(answer, "error");
        m_mistakes.clear();
        if (m_running)
        {
            // What is wrong in the files beside the graph comes with them, with its place.
            for (const Json& each : answer.value("mistakes", NoList))
                if (Text(each, "field") != "blendSpaces" && Text(each, "field") != "montages" && Text(each, "field") != "changes") m_mistakes.push_back({ Text(each, "node"), Text(each, "field"), Text(each, "message"), int(Number(each, "from")), int(Number(each, "length")) });
            for (const Own& own : m_changes) if (own.lost >= 0) m_mistakes.push_back({ QString(), "changes", own.title + ": " + own.detail });
            m_spacesNow = answer.value("blendSpaces", Json::array());
            m_montagesNow = answer.value("montages", Json::array());
            for (const Json& space : m_spacesNow)
                for (const Json& mistake : space.value("mistakes", NoList)) m_mistakes.push_back({ '#' + Text(space, "name"), QString(), Text(mistake) });
            for (const Json& montage : m_montagesNow)
                for (const Json& mistake : montage.value("mistakes", NoList)) m_mistakes.push_back({ '@' + Text(montage, "name"), Text(mistake, "where"), Text(mistake, "message") });
            m_masks.clear();
            for (const Json& mask : answer.value("masks", NoList)) m_masks.push_back(Text(mask));
            ReadBones(answer.value("bones", NoList), answer.value("parents", NoList));
            m_virtual.clear();
            for (const Json& bone : answer.value("virtualBones", NoList)) m_virtual.push_back(Text(bone));
            m_clips = answer.value("clips", Json::array());
            m_additive = answer.value("additive", Json::object());
            m_values = answer.value("variables", Json::object());
            m_rival = answer.value("rival", false);
            if (first)
            {
                Json set = Json::object();
                for (auto value = m_set.begin(); value != m_set.end(); ++value) set[S(value.key())] = value.value();
                if (!set.empty()) m_workspace.Preview()->Call("graphSet", { { "values", set } });
                for (auto& [name, value] : set.items()) m_values[name] = value;
                if (m_compares) m_workspace.Preview()->Call("beside", { { "on", true } });
                m_workspace.SetPlaying(true);
            }
        }
        else m_mistakes.push_back({ QString(), QString(), m_trouble });
        if (first) m_watched.clear();
        Follow();
        emit Changed();
    });
}

// ---------------------------------------------------------------------------------------------------------------------
// The montage that is open, in the preview

void GraphEdit::Follow(const Json& more)
{
    PreviewProcess* preview = m_workspace.Preview();
    if (!preview || !m_running || !m_active) return;
    const QString wanted = m_view.IsMontage() ? m_view.montage : QString();
    if (wanted == m_watched && more.empty()) return;

    Json in = { { "montage", S(wanted) } };
    if (!wanted.isEmpty()) { in["alone"] = IsAlone(); in["loop"] = m_loops; }
    if (wanted != m_watched)
    {
        m_held = !wanted.isEmpty() && !m_workspace.IsPlaying();
        m_montageTime = 0.0;
        if (!wanted.isEmpty()) { in["time"] = 0.0; in["held"] = m_held; }
        if (m_now.contains("montage")) m_now.erase("montage");
        m_watched = wanted;
    }
    in.update(more);
    const auto done = [this, wanted](const Json& answer) { if (!answer.value("ok", false) && wanted == m_watched) m_watched.clear(); };
    if (more.value("held", false)) preview->CallLatest("montage", "graphMontage", in, done);
    else { preview->Forget("montage"); preview->Call("graphMontage", in, done); }
}

double GraphEdit::MontageTime() const { return m_held || !m_now.contains("montage") ? m_montageTime : Number(m_now["montage"], "time"); }
QString GraphEdit::MontageSection() const { return m_now.contains("montage") && m_now["montage"].value("playing", false) ? Text(m_now["montage"], "section") : QString(); }
bool GraphEdit::IsMontageSeen() const { return !m_now.contains("montage") || m_now["montage"].value("seen", true); }

void GraphEdit::HoldMontage(double time)
{
    if (!m_view.IsMontage()) return;
    if (m_workspace.IsPlaying()) m_workspace.SetPlaying(false);
    m_held = true;
    m_montageTime = qBound(0.0, time, MontageLength());
    Follow({ { "time", m_montageTime }, { "held", true } });
    emit Ticked();
}

void GraphEdit::ReleaseMontage()
{
    if (!m_view.IsMontage()) return;
    const bool ended = m_now.contains("montage") && m_now["montage"].value("ended", false);
    if (!m_held && !ended) return;
    const double from = ended || m_montageTime >= MontageLength() - 0.01 ? 0.0 : m_montageTime;
    m_held = false;
    if (m_now.contains("montage")) { m_now["montage"]["time"] = from; m_now["montage"]["ended"] = false; }
    Follow({ { "time", from }, { "held", false } });
}

void GraphEdit::JumpTo(const QString& section)
{
    for (const MontageData::Section& each : MontageData::Sections(*MontageAt(m_view.montage), MontageLength()))
        if (each.name == section) m_montageTime = each.start;
    m_held = false;
    Follow({ { "time", m_montageTime }, { "held", false } });
    if (!m_workspace.IsPlaying()) m_workspace.SetPlaying(true);
}

void GraphEdit::GoOnWith(const QString& section) { Follow({ { "goOn", S(section) } }); }

void GraphEdit::SetMontageLoops(bool loops)
{
    m_loops = loops;
    Follow({ { "loop", loops } });
    emit Changed();
}

void GraphEdit::SetAlone(bool alone)
{
    m_montageTime = MontageTime();
    m_alone = alone;
    Follow({ { "time", m_montageTime }, { "held", m_held } });
    emit Changed();
}

const Json* GraphEdit::MontageNow(const QString& name) const
{
    for (const Json& montage : m_montagesNow)
        if (Text(montage, "name") == name) return &montage;
    return nullptr;
}

void GraphEdit::ReadBones(const Json& names, const Json& parents)
{
    m_bones.clear();
    m_depths.clear();
    if (names.size() != parents.size()) return;
    const std::function<void(int, int)> below = [&](int parent, int depth) {
        for (int i = 0; i < int(names.size()); ++i)
        {
            if (parents[size_t(i)].get<int>() != parent) continue;
            m_bones.push_back(Text(names[size_t(i)]));
            m_depths.insert(m_bones.last(), depth);
            below(i, depth + 1);
        }
    };
    below(-1, 0);
}

void GraphEdit::Tick()
{
    PreviewProcess* preview = m_workspace.Preview();
    if (!preview || !m_running || !m_active) return;
    preview->CallLatest("graphNow", "graphNow", m_asked, [this](const Json& now) {
        if (!now.value("ok", false)) return;
        m_now = now;
        if (m_now.contains("montage") && m_now["montage"].value("ended", false) && m_workspace.IsPlaying()) m_workspace.SetPlaying(false);
        emit Ticked();
    });
}

const GraphEdit::Mistake* GraphEdit::MistakeOf(const QString& engineId, const QString& field) const
{
    for (const Mistake& mistake : m_mistakes)
        if (mistake.node == engineId && (field.isNull() || mistake.field == field)) return &mistake;

    // Another graph may have the slot: this is no mistake of the montage.
    if (static Mistake noSlot; field == "slot" && engineId == '@' + m_view.montage && !HasSlot())
    {
        noSlot = { engineId, field, QString("This graph has no slot \"%1\"").arg(Text(*MontageAt(m_view.montage), "slot")) };
        return &noSlot;
    }
    return nullptr;
}

QString GraphEdit::PlaceOf(const Mistake& mistake) const
{
    const std::function<QString(const View&)> look = [&](const View& view) -> QString {
        const Json* graph = GraphAt(view);
        for (const Json& node : graph ? graph->value("nodes", NoList) : NoList)
        {
            if (EngineId(view, Text(node, "id")) == mistake.node) return TitleOf(node);
            for (const Json& state : node.value("states", NoList))
            {
                View inside = view;
                inside.steps << Text(node, "id") << Text(state, "name");
                if (const QString found = look(inside); !found.isEmpty()) return found;
            }
        }
        return {};
    };
    if (mistake.node.isEmpty() && mistake.field.startsWith("variables."))
        if (const int index = mistake.field.section('.', 1, 1).toInt(); index < int(Variables().size())) return Text(Variables()[size_t(index)], "name");
    if (mistake.node.startsWith('@') || mistake.node.startsWith('#')) return mistake.node.mid(1);
    QString found = look({});
    for (const auto& [name, graph] : Named(m_state.graph, "functions").items())
        if (found.isEmpty()) found = look({ QString::fromStdString(name), {}, {} });
    return found.isEmpty() ? "Graph" : found;
}

// Opens the graph the node is in and selects it.
void GraphEdit::ShowMistake(const Mistake& mistake)
{
    if (mistake.node.isEmpty() && mistake.field.startsWith("variables."))
    {
        if (const int index = mistake.field.section('.', 1, 1).toInt(); index < int(Variables().size())) Select({ { Item::Kind::Variable, Text(Variables()[size_t(index)], "name") } });
        return;
    }
    if (mistake.node.startsWith('#')) { Show({ {}, {}, mistake.node.mid(1) }); return; }
    if (mistake.node.startsWith('@'))
    {
        Show({ {}, {}, {}, mistake.node.mid(1) });
        const QString list = mistake.field.section('.', 0, 0);
        const int index = mistake.field.section('.', 1, 1).toInt();
        for (const Item::Kind kind : { Item::Kind::Clip, Item::Kind::Section })
            if (list == ListOf(kind) && ObjectOf(m_view, { kind, QString(), index })) Select({ { kind, QString(), index } });
        return;
    }
    const std::function<bool(const View&)> look = [&](const View& view) {
        const Json* graph = GraphAt(view);
        if (!graph) return false;
        for (const Json& node : graph->value("nodes", NoList))
        {
            const QString id = Text(node, "id");
            if (EngineId(view, id) == mistake.node)
            {
                static const QRegularExpression list("^(arrows|states)\\.(\\d+)");
                const QRegularExpressionMatch match = list.match(mistake.field);
                View inside = view;
                if (match.hasMatch()) inside.steps.push_back(id);
                Show(inside);
                const int index = match.captured(2).toInt();
                if (!match.hasMatch()) Select({ { Item::Kind::Node, id } });
                else if (match.captured(1) == "arrows") Select({ { Item::Kind::Arrow, QString(), index } });
                else if (index < int(node["states"].size())) Select({ { Item::Kind::State, Text(node["states"][size_t(index)], "name") } });
                emit Found();
                return true;
            }
            for (const Json& state : node.value("states", NoList))
            {
                View inside = view;
                inside.steps << id << Text(state, "name");
                if (look(inside)) return true;
            }
        }
        return false;
    };
    if (look({})) return;
    for (const auto& [name, graph] : Named(m_state.graph, "functions").items())
        if (look({ QString::fromStdString(name), {}, {} })) return;
    Show({});
    Select({});
}

const Json* GraphEdit::Now(const QString& engineId) const
{
    const auto nodes = m_now.find("nodes");
    if (!m_running || nodes == m_now.end()) return nullptr;
    const auto found = nodes->find(S(engineId));
    return found == nodes->end() || !found->contains("weight") ? nullptr : &*found;
}

void GraphEdit::Ask(const QString& engineId, const QString& field)
{
    m_asked = engineId.isEmpty() ? Json::object() : Json{ { "select", S(engineId) }, { "field", S(field) } };
}

const Json* GraphEdit::SpaceNow(const QString& name) const
{
    for (const Json& space : m_spacesNow)
        if (Text(space, "name") == name) return &space;
    return nullptr;
}

Json GraphEdit::ValueOf(const QString& variable) const { return m_values.value(S(variable), Json()); }

void GraphEdit::SetVariable(const QString& name, const Json& value)
{
    m_set.insert(name, value);
    m_values[S(name)] = value;
    if (m_running && m_workspace.Preview()) m_workspace.Preview()->CallLatest("set " + name, "graphSet", { { "values", { { S(name), value } } } });
    emit Changed();
}

void GraphEdit::Play(const QString& slot, const QString& clip)
{
    if (!m_running || !m_workspace.Preview()) return;
    if (!m_workspace.IsPlaying()) m_workspace.SetPlaying(true);
    m_workspace.Preview()->Call("graphPlay", { { "slot", S(slot) }, { "clip", S(clip) } }, [this](const Json& answer) {
        if (!answer.value("ok", false)) emit Said(Text(answer, "error"));
    });
}

void GraphEdit::PlayMontage(const QString& slot, const QString& montage)
{
    if (!m_running || !m_workspace.Preview()) return;
    if (!m_workspace.IsPlaying()) m_workspace.SetPlaying(true);
    m_workspace.Preview()->Call("graphPlay", { { "slot", S(slot) }, { "montage", S(montage) } }, [this](const Json& answer) {
        if (!answer.value("ok", false)) emit Said(Text(answer, "error"));
    });
}

void GraphEdit::Stop(const QString& slot)
{
    if (m_running && m_workspace.Preview()) m_workspace.Preview()->Call("graphStop", { { "slot", S(slot) } });
}

void GraphEdit::SetCompares(bool compares)
{
    m_compares = compares;
    if (m_running && m_workspace.Preview())
    {
        m_workspace.Preview()->Call("beside", { { "on", compares } });
        m_workspace.Preview()->Call("frame", { { "part", "" }, { "keep", true } });
    }
    emit Changed();
}
