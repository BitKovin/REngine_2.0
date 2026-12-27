#pragma once

#include "MetaFile.h"

#include <QHash>
#include <QObject>
#include <QStringList>
#include <optional>

class Workspace;

// The clip that is open and what is done to it: its events, ranges, foot contacts and curves, and which of them are
// selected. The timeline and the panel show this and call it.
class ClipEdit : public QObject
{
    Q_OBJECT
public:
    enum class Kind { Event, Range, Contact, Key };
    enum class Edge { None, Start, End };
    struct Item
    {
        Kind kind = Kind::Event;
        int index = -1;                                     // in its list; of a key, in its curve
        int curve = -1;
        bool operator==(const Item&) const = default;
    };

    explicit ClipEdit(Workspace& workspace, QObject* parent = nullptr);

    QString Name() const;
    double Length() const;

    // The clip as the file has it. Foot contacts that nobody corrected are the ones the preview found.
    Json Data() const;
    static Json List(const Json& data, Kind kind);
    static Json Curves(const Json& data);
    static const Json* Find(const Json& data, const Item& item);
    static double SampleCurve(const Json& curve, double time);

    QStringList Feet() const;                               // the bones, left before right
    static QString FootName(const QString& bone, const QStringList& feet);
    double FootSpeed() const;                               // metres a second, 0 when it is not known
    bool HasOwnContacts() const;                            // corrected by hand
    void FindContactsAgain();

    Json Additive() const;                                  // "space", "base", "clip", "time"; empty: a whole pose
    void SetAdditive(const Json& additive, const QString& gesture = QString());

    QStringList Names(Kind kind) const;                     // in use in this file; of a key: of its curve

    // --- selection
    const QList<Item>& Selected() const { return m_selected; }
    bool IsSelected(const Item& item) const { return m_selected.contains(item); }
    std::optional<Item> One() const;                        // the selected one, when it is the only one
    void Select(const QList<Item>& items);

    // --- changes; every one is one step to undo, and those that share a gesture are one together
    void Add(Kind kind, const QString& name, double time);  // an event, a range, or a contact of the foot `name`
    void AddKey(int curve, double time, double value);
    void AddCurve(const QString& name);
    void RenameCurve(int curve, const QString& name);
    void RemoveCurve(int curve);
    void Set(const Item& item, const Json& values, const QString& gesture = QString());
    void SetSelected(const Json& values);                   // the same values for all that are selected
    void RemoveSelected();
    void Copy();
    void Paste(double time);
    bool CanPaste() const { return !m_copied.empty(); }

    // A drag: everything goes from where it was when it began. An edge is of the one item that is held.
    void BeginMove();
    void Move(double byTime, double byValue, Edge edge, const QString& gesture);

signals:
    void Changed();                                         // the clip, or what is selected in it

private:
    struct Found { QStringList feet; Json contacts; double speed = 0.0; };

    static const char* KeyOf(Kind kind);
    static Json* At(Json& data, const Item& item);
    void Write(Json data, const QString& gesture = QString());
    void Sort(Json& data);                                  // the keys by time, with the selection
    void AskContacts();
    void Refresh();

    Workspace& m_workspace;
    QString m_shown;                                        // the model and the clip that the selection is of
    QList<Item> m_selected, m_moved;
    Json m_start, m_copied = Json::array();
    QHash<QString, Found> m_found;                          // by the clip, of the model that is open
    QString m_foundOf;
};
