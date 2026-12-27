#include "ClipEdit.h"

#include "Workspace.h"

#include <algorithm>
#include <cmath>

namespace
{
    constexpr double Shortest = 0.01;   // of a range or a contact, in seconds

    double Round(double value) { return std::round(value * 1000.0) / 1000.0; }

    bool HasTime(ClipEdit::Kind kind) { return kind == ClipEdit::Kind::Event || kind == ClipEdit::Kind::Key; }
}

ClipEdit::ClipEdit(Workspace& workspace, QObject* parent) : QObject(parent), m_workspace(workspace)
{
    connect(&workspace, &Workspace::Changed, this, &ClipEdit::Refresh);
}

QString ClipEdit::Name() const { return m_workspace.ClipName(); }
double ClipEdit::Length() const { return m_workspace.Length(); }

const char* ClipEdit::KeyOf(Kind kind)
{
    return kind == Kind::Event ? "animationEvents" : kind == Kind::Range ? "ranges" : "contacts";
}

// ---------------------------------------------------------------------------------------------------------------------
// What the clip has

Json ClipEdit::Data() const
{
    const Json* saved = m_workspace.File().Clip(Name());
    Json data = saved ? *saved : Json::object();
    if (!data.contains("contacts"))
        if (const auto found = m_found.constFind(Name()); found != m_found.constEnd()) data["contacts"] = found->contacts;
    return data;
}

Json ClipEdit::List(const Json& data, Kind kind)
{
    const auto list = data.find(KeyOf(kind));
    return list != data.end() && list->is_array() ? *list : Json::array();
}

Json ClipEdit::Curves(const Json& data)
{
    const auto curves = data.find("curves");
    return curves != data.end() && curves->is_array() ? *curves : Json::array();
}

Json* ClipEdit::At(Json& data, const Item& item)
{
    const auto inside = [](Json& object, const char* key, int index) -> Json* {
        const auto list = object.find(key);
        return list != object.end() && list->is_array() && index >= 0 && index < int(list->size()) ? &(*list)[size_t(index)] : nullptr;
    };
    if (item.kind != Kind::Key) return inside(data, KeyOf(item.kind), item.index);
    Json* curve = inside(data, "curves", item.curve);
    return curve ? inside(*curve, "keys", item.index) : nullptr;
}

const Json* ClipEdit::Find(const Json& data, const Item& item)
{
    return At(const_cast<Json&>(data), item);
}

// The same as SampleCurve of the engine (ClipData.h).
double ClipEdit::SampleCurve(const Json& curve, double time)
{
    const Json keys = curve.value("keys", Json::array());
    if (keys.empty()) return 0.0;
    if (time <= Number(keys.front(), "time")) return Number(keys.front(), "value");
    for (size_t i = 1; i < keys.size(); ++i)
    {
        const double start = Number(keys[i - 1], "time"), end = Number(keys[i], "time");
        if (time >= end) continue;
        const double from = Number(keys[i - 1], "value"), to = Number(keys[i], "value");
        const QString mode = Text(keys[i - 1], "mode");
        if (mode == "step" || end <= start) return from;
        const double share = (time - start) / (end - start);
        return from + (to - from) * (mode == "smooth" ? share * share * (3.0 - 2.0 * share) : share);
    }
    return Number(keys.back(), "value");
}

QStringList ClipEdit::Feet() const
{
    const auto found = m_found.constFind(Name());
    QStringList feet = found == m_found.constEnd() ? QStringList() : found->feet;
    for (const Json& contact : List(Data(), Kind::Contact))
        if (!feet.contains(Text(contact, "foot"))) feet.push_back(Text(contact, "foot"));
    return feet;
}

QString ClipEdit::FootName(const QString& bone, const QStringList& feet)
{
    if (feet.size() != 2) return bone;
    const QString other = Workspace::OtherSide(bone);
    if (other.isEmpty() || !feet.contains(other)) return bone;
    // Of a pair the one that sorts first is the left one: _l, Left, .L
    return bone < other ? "Left foot" : "Right foot";
}

double ClipEdit::FootSpeed() const
{
    return m_found.value(Name()).speed;
}

bool ClipEdit::HasOwnContacts() const
{
    const Json* saved = m_workspace.File().Clip(Name());
    return saved && saved->contains("contacts");
}

void ClipEdit::FindContactsAgain()
{
    Json data = Data();
    data.erase("contacts");
    m_selected.clear();
    m_workspace.SetClipData(Name(), data);
}

Json ClipEdit::Additive() const { return Data().value("additive", Json::object()); }

void ClipEdit::SetAdditive(const Json& additive, const QString& gesture)
{
    Json data = Data();
    if (additive.empty()) data.erase("additive");
    else data["additive"] = additive;
    Write(data, gesture);
}

QStringList ClipEdit::Names(Kind kind) const
{
    QStringList names;
    const char* list = kind == Kind::Key ? "curves" : KeyOf(kind);
    for (const Json& clip : m_workspace.File().Root().value("animations", Json::array()))
        for (const Json& item : clip.value(list, Json::array()))
        {
            const QString name = Text(item, kind == Kind::Event ? "eventName" : "name");
            if (!name.isEmpty() && !names.contains(name)) names.push_back(name);
        }
    names.sort(Qt::CaseInsensitive);
    return names;
}

// ---------------------------------------------------------------------------------------------------------------------
// The preview finds when the feet are down

void ClipEdit::AskContacts()
{
    if (m_workspace.Shown() != Workspace::Screen::Clips || !m_workspace.IsShown() || !m_workspace.Preview() || Name().isEmpty()) return;
    if (m_foundOf != m_workspace.ModelPath()) { m_found.clear(); m_foundOf = m_workspace.ModelPath(); }
    if (m_found.contains(Name())) return;

    const QString clip = Name(), model = m_foundOf;
    m_found.insert(clip, { {}, Json::array() });
    m_workspace.Preview()->Call("contacts", { { "clip", clip.toStdString() } }, [this, clip, model](const Json& answer) {
        if (model != m_foundOf || !answer.value("ok", false)) return;
        Found found;
        for (const Json& foot : answer["feet"]) found.feet.push_back(Text(foot));
        found.feet.sort();
        found.contacts = answer["contacts"];
        found.speed = Number(answer, "ownSpeed");
        m_found.insert(clip, found);
        emit Changed();
    });
}

void ClipEdit::Refresh()
{
    const QString shown = m_workspace.ModelPath() + '|' + Name();
    if (shown != m_shown)
    {
        m_shown = shown;
        m_selected.clear();
    }
    AskContacts();

    // After an undo what was selected may be gone.
    const Json data = Data();
    m_selected.removeIf([&](const Item& item) { return Find(data, item) == nullptr; });
    emit Changed();
}

// ---------------------------------------------------------------------------------------------------------------------
// Selection

std::optional<ClipEdit::Item> ClipEdit::One() const
{
    return m_selected.size() == 1 ? std::optional(m_selected.first()) : std::nullopt;
}

void ClipEdit::Select(const QList<Item>& items)
{
    if (m_selected == items) return;
    m_selected = items;
    emit Changed();
}

// ---------------------------------------------------------------------------------------------------------------------
// Changes

void ClipEdit::Write(Json data, const QString& gesture)
{
    if (Name().isEmpty()) return;
    // Contacts that were found are written only once somebody corrects them.
    if (!HasOwnContacts() && data.contains("contacts") && data["contacts"] == m_found.value(Name()).contacts) data.erase("contacts");
    m_workspace.SetClipData(Name(), data, gesture);
}

void ClipEdit::Sort(Json& data)
{
    if (!data.contains("curves")) return;
    for (size_t c = 0; c < data["curves"].size(); ++c)
    {
        Json& curve = data["curves"][c];
        if (!curve.contains("keys")) continue;
        const Json keys = curve["keys"];
        std::vector<int> order(keys.size());
        for (size_t i = 0; i < order.size(); ++i) order[i] = int(i);
        std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return Number(keys[size_t(a)], "time") < Number(keys[size_t(b)], "time"); });
        for (size_t i = 0; i < order.size(); ++i) curve["keys"][i] = keys[size_t(order[i])];
        for (Item& item : m_selected)
            if (item.kind == Kind::Key && item.curve == int(c))
                item.index = int(std::find(order.begin(), order.end(), item.index) - order.begin());
    }
}

void ClipEdit::Add(Kind kind, const QString& name, double time)
{
    const double length = Length();
    if (Name().isEmpty() || length <= 0.0) return;
    time = Round(qBound(0.0, time, length));

    Json data = Data(), item;
    if (kind == Kind::Event)
        item = { { "eventName", name.toStdString() }, { "time", time }, { "userData1", "" }, { "userData2", "" }, { "userData3", "" } };
    else
    {
        const double lasts = qMin(length, qBound(0.05, length * 0.1, 0.5));
        const double start = Round(qMin(time, length - lasts));
        item = { { "start", start }, { "end", Round(start + lasts) } };
        if (kind == Kind::Contact) item["foot"] = name.toStdString();
        else item.update({ { "name", name.toStdString() }, { "userData1", "" }, { "userData2", "" }, { "userData3", "" } });
    }
    const char* key = KeyOf(kind);
    if (!data.contains(key)) data[key] = Json::array();
    data[key].push_back(item);
    m_selected = { Item{ kind, int(data[key].size()) - 1 } };
    Write(data);
}

void ClipEdit::AddCurve(const QString& name)
{
    if (Name().isEmpty()) return;
    Json data = Data();
    const Json curves = Curves(data);
    for (const Json& curve : curves)
        if (Text(curve, "name") == name) return;   // a clip has a curve once
    data["curves"] = curves;
    data["curves"].push_back({ { "name", name.toStdString() }, { "keys", Json::array({ { { "time", 0.0 }, { "value", 0.0 }, { "mode", "smooth" } } }) } });
    m_selected = { Item{ Kind::Key, 0, int(curves.size()) } };
    Write(data);
}

void ClipEdit::RenameCurve(int curve, const QString& name)
{
    Json data = Data();
    for (const Json& other : Curves(data))
        if (Text(other, "name") == name) return;
    if (curve < 0 || curve >= int(Curves(data).size())) return;
    data["curves"][size_t(curve)]["name"] = name.toStdString();
    Write(data);
}

void ClipEdit::RemoveCurve(int curve)
{
    Json data = Data();
    if (curve < 0 || curve >= int(Curves(data).size())) return;
    data["curves"].erase(size_t(curve));
    m_selected.clear();
    Write(data);
}

void ClipEdit::AddKey(int curve, double time, double value)
{
    Json data = Data();
    if (curve < 0 || curve >= int(Curves(data).size())) return;
    Json& keys = data["curves"][size_t(curve)]["keys"];
    if (!keys.is_array()) keys = Json::array();

    // It goes on as the key before it does.
    std::string mode = "smooth";
    for (const Json& key : keys)
        if (Number(key, "time") <= time) mode = key.value("mode", std::string("linear"));
    keys.push_back({ { "time", Round(qBound(0.0, time, Length())) }, { "value", Round(value) }, { "mode", mode } });
    m_selected = { Item{ Kind::Key, int(keys.size()) - 1, curve } };
    Sort(data);
    Write(data);
}

void ClipEdit::Set(const Item& item, const Json& values, const QString& gesture)
{
    Json data = Data();
    Json* target = At(data, item);
    if (!target) return;
    target->update(values);

    // The ends never pass each other. A contact may go over the end of the clip and on from its beginning.
    if (!HasTime(item.kind) && (values.contains("start") || values.contains("end")))
    {
        const double start = Number(*target, "start"), end = Number(*target, "end");
        const Json before = Data();
        const Json* old = Find(before, item);
        const bool over = item.kind == Kind::Contact && Number(*old, "end") < Number(*old, "start");
        if (!over && end < start + Shortest)
        {
            if (values.contains("start")) (*target)["start"] = Round(end - Shortest);
            else (*target)["end"] = Round(start + Shortest);
        }
        if (over && end > start - Shortest)
        {
            if (values.contains("start")) (*target)["start"] = Round(end + Shortest);
            else (*target)["end"] = Round(start - Shortest);
        }
    }
    Sort(data);
    Write(data, gesture);
}

void ClipEdit::SetSelected(const Json& values)
{
    Json data = Data();
    for (const Item& item : m_selected)
        if (Json* target = At(data, item)) target->update(values);
    Write(data);
}

void ClipEdit::RemoveSelected()
{
    if (m_selected.isEmpty()) return;
    Json data = Data();
    QList<Item> items = m_selected;
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.index > b.index; });
    for (const Item& item : items)
    {
        if (!At(data, item)) continue;
        Json& list = item.kind == Kind::Key ? data["curves"][size_t(item.curve)]["keys"] : data[KeyOf(item.kind)];
        list.erase(size_t(item.index));
    }
    m_selected.clear();
    Write(data);
}

void ClipEdit::Copy()
{
    const Json data = Data(), curves = Curves(data);
    Json copied = Json::array();
    for (const Item& item : m_selected)
        if (const Json* from = Find(data, item))
            copied.push_back({ { "kind", int(item.kind) }, { "item", *from }, { "curve", item.kind == Kind::Key ? curves[size_t(item.curve)]["name"] : Json("") } });
    if (!copied.empty()) m_copied = copied;
}

// The first of what was copied comes to `time`, the rest keeps its distance. Keys go into the curve of the same name.
void ClipEdit::Paste(double time)
{
    if (m_copied.empty() || Name().isEmpty()) return;
    const auto timeKey = [](const Json& copied) { return HasTime(Kind(copied["kind"].get<int>())) ? "time" : "start"; };
    double first = 1.0e9;
    for (const Json& copied : m_copied) first = std::min(first, Number(copied["item"], timeKey(copied)));

    Json data = Data();
    QList<Item> pasted;
    for (const Json& copied : m_copied)
    {
        const Kind kind = Kind(copied["kind"].get<int>());
        Json item = copied["item"];
        const double by = time - first, start = Number(item, timeKey(copied)) + by;
        if (start > Length() + 0.0005) continue;
        item[timeKey(copied)] = Round(start);
        if (!HasTime(kind))
        {
            const double from = Number(copied["item"], "start"), end = Number(item, "end");
            if (end < from) continue;               // a contact over the end of its clip belongs there
            item["end"] = Round(qMin(end + by, Length()));
            if (Number(item, "end") < Number(item, "start") + Shortest) continue;
        }

        if (kind == Kind::Key)
        {
            int curve = -1;
            const Json curves = Curves(data);
            for (size_t i = 0; i < curves.size(); ++i)
                if (curves[i]["name"] == copied["curve"]) curve = int(i);
            if (curve < 0)
            {
                data["curves"] = curves;
                data["curves"].push_back({ { "name", copied["curve"] }, { "keys", Json::array() } });
                curve = int(curves.size());
            }
            Json& keys = data["curves"][size_t(curve)]["keys"];
            keys.push_back(item);
            pasted.push_back({ kind, int(keys.size()) - 1, curve });
        }
        else
        {
            const char* key = KeyOf(kind);
            if (!data.contains(key)) data[key] = Json::array();
            data[key].push_back(item);
            pasted.push_back({ kind, int(data[key].size()) - 1 });
        }
    }
    if (pasted.isEmpty()) return;
    m_selected = pasted;
    Sort(data);
    Write(data);
}

void ClipEdit::BeginMove()
{
    m_start = Data();
    m_moved = m_selected;
}

void ClipEdit::Move(double byTime, double byValue, Edge edge, const QString& gesture)
{
    const double length = Length();
    Json data = m_start;
    m_selected = m_moved;

    if (edge != Edge::None)
    {
        Json* target = m_moved.size() == 1 ? At(data, m_moved.first()) : nullptr;
        if (!target) return;
        const double start = Number(*target, "start"), end = Number(*target, "end");
        const bool over = end < start;
        if (edge == Edge::Start) (*target)["start"] = Round(qBound(over ? end + Shortest : 0.0, start + byTime, over ? length : end - Shortest));
        else (*target)["end"] = Round(qBound(over ? 0.0 : start + Shortest, end + byTime, over ? start - Shortest : length));
        Write(data, gesture);
        return;
    }

    // All of them stay in the clip, and keep their distances.
    double low = -length, high = length;
    for (const Item& item : m_moved)
    {
        const Json* from = At(data, item);
        if (!from) continue;
        const double start = Number(*from, HasTime(item.kind) ? "time" : "start"), end = HasTime(item.kind) ? start : Number(*from, "end");
        if (end < start) continue;                  // goes round
        low = qMax(low, -start);
        high = qMin(high, qMax(length - end, low));
    }
    byTime = qBound(low, byTime, qMax(low, high));

    const auto round = [length](double time) { return time < 0.0 ? time + length : time > length ? time - length : time; };
    for (const Item& item : m_moved)
    {
        Json* target = At(data, item);
        if (!target) continue;
        if (HasTime(item.kind)) (*target)["time"] = Round(Number(*target, "time") + byTime);
        else
        {
            const bool over = Number(*target, "end") < Number(*target, "start");
            for (const char* key : { "start", "end" })
                (*target)[key] = Round(over ? round(Number(*target, key) + byTime) : Number(*target, key) + byTime);
        }
        if (item.kind == Kind::Key && byValue != 0.0) (*target)["value"] = Round(Number(*target, "value") + byValue);
    }
    Sort(data);
    Write(data, gesture);
}
