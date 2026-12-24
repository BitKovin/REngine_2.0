#include "MetaFile.h"

#include <QFile>
#include <QSaveFile>

namespace
{
    constexpr int MostSteps = 500;

    QByteArray ReadAll(const QString& path)
    {
        QFile file(path);
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    }
}

QString Text(const Json& value)
{
    return value.is_string() ? QString::fromStdString(value.get<std::string>()) : QString();
}

QString Text(const Json& object, const char* key)
{
    const auto found = object.is_object() ? object.find(key) : object.end();
    return found == object.end() ? QString() : Text(*found);
}

double Number(const Json& object, const char* key, double otherwise)
{
    const auto found = object.is_object() ? object.find(key) : object.end();
    return found == object.end() || !found->is_number() ? otherwise : found->get<double>();
}

bool MetaFile::Open(const QString& path, QString* error)
{
    const QByteArray text = ReadAll(path);
    Json root = Json::object();
    if (!text.isEmpty())
    {
        root = Json::parse(text.constBegin(), text.constEnd(), nullptr, false);
        if (root.is_discarded() || !root.is_object())
        {
            if (error) *error = QString("%1 is not a valid .skmm file.").arg(path);
            return false;
        }
    }
    else if (QFile::exists(path) && QFile(path).size() > 0)
    {
        if (error) *error = QString("%1 cannot be read.").arg(path);
        return false;
    }

    m_path = path;
    m_disk = text;
    m_root = m_saved = root;
    m_undo.clear();
    m_redo.clear();
    m_gesture.clear();
    m_windowsLineEnds = text.isEmpty() || text.contains("\r\n");
    m_lineEndAtEnd = text.endsWith('\n');
    return true;
}

QByteArray MetaFile::ToText() const
{
    QByteArray text = QByteArray::fromStdString(m_root.dump(4, ' ', false, Json::error_handler_t::replace));
    if (m_lineEndAtEnd) text += '\n';
    // Line ends inside strings are escaped by the dump, so every one here ends a line of the file.
    if (m_windowsLineEnds) text.replace("\n", "\r\n");
    return text;
}

bool MetaFile::Save(QString* error)
{
    const QByteArray text = ToText();
    QSaveFile file(m_path);
    if (!file.open(QIODevice::WriteOnly) || file.write(text) != text.size() || !file.commit())
    {
        if (error) *error = QString("%1 cannot be written: %2").arg(m_path, file.errorString());
        return false;
    }
    m_disk = text;
    m_saved = m_root;
    m_gesture.clear();
    return true;
}

bool MetaFile::ChangeFile(const std::function<void(Json&)>& change, QString* error)
{
    MetaFile there;
    if (!there.Open(m_path, error)) return false;
    const bool known = there.m_disk == m_disk;                 // else somebody else has changed it, and that is still to be told
    change(there.m_root);
    if (!there.Save(error)) return false;
    if (known) m_disk = there.m_disk;
    change(m_root);
    change(m_saved);
    for (QList<Json>* steps : { &m_undo, &m_redo }) for (Json& each : *steps) change(each);
    return true;
}

bool MetaFile::ChangedOnDisk() const
{
    return !m_path.isEmpty() && ReadAll(m_path) != m_disk;
}

Json MetaFile::Parts() const
{
    const auto found = m_root.find("hitboxes");
    return found != m_root.end() && found->is_array() ? *found : Json::array();
}

const Json* MetaFile::Part(const QString& bone) const
{
    const auto found = m_root.find("hitboxes");
    if (found == m_root.end() || !found->is_array()) return nullptr;
    for (const Json& part : *found)
        if (Text(part, "boneName") == bone) return &part;
    return nullptr;
}

void MetaFile::SetParts(const Json& parts, const QString& gesture)
{
    if (Parts() == parts) return;
    Remember(gesture);
    m_root["hitboxes"] = parts;
}

const Json* MetaFile::Clip(const QString& name) const
{
    const auto found = m_root.find("animations");
    if (found == m_root.end() || !found->is_array()) return nullptr;
    for (const Json& clip : *found)
        if (Text(clip, "animationName") == name) return &clip;
    return nullptr;
}

void MetaFile::SetClip(const QString& name, Json clip, const QString& gesture)
{
    const Json* before = Clip(name);

    // Lists that hold nothing are not added to a file that did not have them.
    for (const char* list : { "ranges", "curves" })
        if (clip.contains(list) && clip[list].empty() && (!before || !before->contains(list))) clip.erase(list);
    clip["animationName"] = name.toStdString();
    if (!clip.contains("animationEvents")) clip["animationEvents"] = Json::array();
    if (before && *before == clip) return;

    Remember(gesture);
    if (!m_root.contains("animations") || !m_root["animations"].is_array()) m_root["animations"] = Json::array();
    for (Json& old : m_root["animations"])
        if (Text(old, "animationName") == name) { old = std::move(clip); return; }
    m_root["animations"].push_back(std::move(clip));
}

// Before a change: a step to undo, unless it goes on with the same gesture.
void MetaFile::Remember(const QString& gesture)
{
    if (gesture.isEmpty() || gesture != m_gesture)
    {
        m_undo.push_back(m_root);
        if (m_undo.size() > MostSteps) m_undo.removeFirst();
    }
    m_redo.clear();
    m_gesture = gesture;
}

void MetaFile::Undo()
{
    if (m_undo.isEmpty()) return;
    m_redo.push_back(m_root);
    m_root = m_undo.takeLast();
    m_gesture.clear();
}

void MetaFile::Redo()
{
    if (m_redo.isEmpty()) return;
    m_undo.push_back(m_root);
    m_root = m_redo.takeLast();
    m_gesture.clear();
}
