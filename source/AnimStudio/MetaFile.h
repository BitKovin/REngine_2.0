#pragma once

#include <QByteArray>
#include <QList>
#include <QString>

#include "json.hpp"

#include <functional>

using Json = nlohmann::json;

QString Text(const Json& value);                            // of a JSON string, else empty
QString Text(const Json& object, const char* key);
double Number(const Json& object, const char* key, double otherwise = 0.0);

// A group in it, or an empty one. Loop over this and not over value(key, {}).items(): that is a copy which is gone at once.
inline const Json& Named(const Json& object, const char* key)
{
    static const Json none = Json::object();
    const auto found = object.is_object() ? object.find(key) : object.end();
    return object.is_object() && found != object.end() && found->is_object() ? *found : none;
}
// A .skmm open in the app, with undo. It is kept as JSON: what the app does not know stays in it, and a file that is
// changed and saved keeps its order, its line ends and the text of every value that did not change.
class MetaFile
{
public:
    // A model without a .skmm opens as an empty file that is made when it is saved.
    bool Open(const QString& path, QString* error);
    bool Save(QString* error);

    // Changes a part of the file at once, on the disk as well, and leaves everything else there and here as it is: what is
    // not saved yet stays so, and undoing does not bring the part back. `change` is run on every version of it.
    bool ChangeFile(const std::function<void(Json&)>& change, QString* error);

    const QString& Path() const { return m_path; }
    const Json& Root() const { return m_root; }
    Json Parts() const;
    const Json* Part(const QString& bone) const;

    // One step to undo. Changes that share a gesture (a drag) are one step.
    void SetParts(const Json& parts, const QString& gesture = QString());

    // What the file has for a clip, or nothing.
    const Json* Clip(const QString& name) const;
    void SetClip(const QString& name, Json clip, const QString& gesture = QString());

    bool CanUndo() const { return !m_undo.isEmpty(); }
    bool CanRedo() const { return !m_redo.isEmpty(); }
    void Undo();
    void Redo();

    bool IsChanged() const { return m_root != m_saved; }
    bool ChangedOnDisk() const;                             // by someone else, since it was read or written here

private:
    void Remember(const QString& gesture);
    QByteArray ToText() const;

    QString m_path;
    QByteArray m_disk;
    Json m_root = Json::object(), m_saved = Json::object();
    QList<Json> m_undo, m_redo;
    QString m_gesture;
    bool m_windowsLineEnds = true, m_lineEndAtEnd = false;
};
