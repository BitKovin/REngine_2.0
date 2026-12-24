#pragma once

#include "MetaFile.h"
#include "MontageData.h"
#include "AnimGraph/ChildGraph.h"

#include <QHash>
#include <QMap>
#include <QObject>
#include <QPointF>
#include <QRectF>
#include <QSet>
#include <QStringList>
#include <QTimer>

#include <functional>
#include <memory>
#include <optional>

class PreviewProcess;
class Workspace;

// The open anim graph: its file and the blend spaces beside it, the slots and montages of its models, with undo; what the game knows
// of nodes; and the preview, where the open model runs it. The graph is a document of its own: it stays open while the model is changed.
//
// Slots and montages are in the .skmm of a model, so that all graphs for it have the same ones. New ones go to the model that the
// graph was made for; the others stay where they are.
//
// A child graph (AnimGraph/ChildGraph.h) is held as a whole, with what comes from its parent, so everything here reads it like any
// other. Its values can be changed; its nodes and wires are the parent's, but for functions that it overrides. Only what differs
// is written.
class GraphEdit : public QObject
{
    Q_OBJECT
public:
    // What is open in the middle: the pose graph, a function, or something inside of them. The steps go from a state
    // machine to one of its states and on: { "n_move", "Stand" }.
    struct View
    {
        QString function;                      // empty: the graph itself
        QStringList steps;
        QString space;                         // a blend space, opened from there
        QString montage;                       // or a montage

        bool IsSpace() const { return !space.isEmpty(); }
        bool IsMontage() const { return !montage.isEmpty(); }
        bool IsFile() const { return IsSpace() || IsMontage(); }
        bool IsMachine() const { return !IsFile() && steps.size() % 2 == 1; }
        bool IsPose() const { return !IsFile() && steps.size() % 2 == 0; }
        bool operator==(const View&) const = default;
        QString Key() const { return function + '|' + steps.join('/') + '|' + space + '|' + montage; }
    };

    struct Item
    {
        enum class Kind { Node, Output, State, Arrow, Point, Comment, Variable, Clip, Section, Event, Range };   // the last four are on a montage
        Kind kind = Kind::Node;
        QString id;                            // of a node or a comment; the name of a state or a variable
        int index = -1;                        // of an arrow, a point, or what is on a montage
        bool operator==(const Item&) const = default;
    };

    struct Mistake { QString node, field, message; int from = 0, length = 0; };   // node: "@parry" is a montage, "#walk" a blend space
    struct Row { QString name; int depth = 0; View view; };
    struct Place { View view; Item item; QString title, detail, words; };       // detail: what it is, and where
    struct End { QString node, path; };        // where a wire ends: an input of a node; no node = the output of the graph

    explicit GraphEdit(Workspace& workspace, QObject* parent = nullptr);

    // --- the files
    struct File { QString path, name, game, model, parent; };                 // model: the path of the one it was made for
    static QList<File> FindFiles();                                           // of all games in this source tree
    static QString NameOf(const QString& path);
    static QString ParentOf(const QString& path);                             // the path of it; empty: it has none
    static QString ModelOf(const QString& path);                              // the one it was made for; empty: it is not there
    bool IsOpen() const { return !m_path.isEmpty(); }
    QString Path() const { return m_path; }
    QString Name() const;
    bool Open(const QString& path);
    bool Create(const QString& path, const QString& parent = QString());      // an empty one for the open model, or a child; the file is there at once
    void Close();
    bool Save(QString* error);
    bool IsChanged() const { return m_state != m_saved; }
    bool ChangedOnDisk() const;
    bool Reload(QString* error);
    bool CanUndo() const { return !m_undo.isEmpty(); }
    bool CanRedo() const { return !m_redo.isEmpty(); }
    void Undo();
    void Redo();

    // --- a child graph
    struct Own                                                                // something that a child has another way than its parent
    {
        View view;
        Item item;
        QString path;                                                         // of the value in the item
        QString root;                                                         // or a value of the graph itself: "skeleton"
                                                                              // no path, only a view: a function or file of its own
        int lost = -1;                                                        // or one that fits nothing in the parent any more
        QString title, detail;
    };
    bool IsChild() const { return m_state.from != nullptr; }
    QString ParentPath() const;
    QString ParentName() const { return NameOf(ParentPath()); }
    const QStringList& Children() const { return m_children; }                // the paths of those that have this one as their parent
    bool IsFixed(const View& view) const { return IsChild() && !view.IsFile() && !Overrides(view.function); }     // the nodes there are the parent's
    bool Overrides(const QString& function) const;                            // the child has one of its own instead of the parent's
    QStringList Overridable() const;                                          // the parent's functions that it does not override
    void Override(const QString& function);                                   // it starts with a call to the parent's
    void DropOverride(const QString& function);
    bool Refuses(const View& view);                                           // the same, and says why
    const QList<Own>& Changes() const { return m_changes; }
    bool HasOwn(const View& view, const QString& id) const { return m_own.contains(view.Key() + '|' + id); }   // the node or state, or something in it. An arrow: "#2"
    bool IsOwn(const View& view, const Item& item, const QString& path) const;       // this value
    void Reset(const View& view, const QList<Item>& items, const QString& path);     // as in the parent; in any other graph the default
    void Reset(const Own& own);
    bool ComesFromParent(const View& file) const;                             // a blend space from the parent's folder
    bool ReplacesParents(const View& file) const;                             // the child has one of its own instead
    void SetParent(const QString& path);                                      // empty: a graph of its own, with all that is in it now

    // --- what the game knows
    const Json& NodeTypes() const { return m_nodeTypes; }
    const Json* TypeOf(const QString& node) const;                            // "PlayClip": its title and fields
    const Json& Variables() const;                                            // of the graph: name, type, unit...
    const Json* Variable(const QString& name) const;
    const Json& Functions() const { return m_functions; }                     // of expressions
    const Json& Clips() const { return m_clips; }                             // name, length, from which other model
    static QString ClipDetail(const Json& clip);                              // for lists: its length, and where it is from
    int BoneDepth(const QString& bone) const { return m_depths.value(bone); } // in the skeleton's tree; NamesOf("bone") has it in order
    QStringList NamesOf(const QString& type) const;                           // clip, blendspace, mask, slot, bone, state, cached pose
    QList<View> Around(const View& view) const;                               // the graphs whose cached poses can be used in one: itself first
    Place CacheOf(const View& view, const QString& name) const;               // the node that caches a pose, for one that uses it there
    bool IsVirtual(const QString& bone) const { return m_virtual.contains(bone); }   // made by a node of the graph
    QStringList UsedSlots() const;                                            // those that the graph has a node for
    QString TypeOfText(const QString& expression) const;                      // of a single variable; else empty

    // --- where it is
    const View& Shown() const { return m_view; }
    void Show(const View& view);
    QList<Row> Tree() const;
    QList<QPair<QString, View>> Trail() const;                                // from the graph down to what is open
    bool Exists(const View& view) const;
    QList<Place> Places(const QString& variable = QString()) const;           // every node and state, or whatever reads the variable
    void Go(const Place& place);
    const QList<Item>& Selected() const { return m_selected; }
    bool IsSelected(const Item& item) const { return m_selected.contains(item); }
    void Select(const QList<Item>& items);

    // --- reading
    const Json& Root() const { return m_state.graph; }
    const Json* GraphAt(const View& view) const;                              // of a pose view: "nodes", "output"
    const Json* NodeAt(const View& view, const QString& id) const;
    const Json* MachineAt(const View& view) const;                            // the node of a machine view
    const Json* SpaceAt(const QString& name) const;
    const Json* MontageAt(const QString& name) const;
    const Json* ObjectOf(const View& view, const Item& item) const;
    const Json& FieldsOf(const View& view, const Item& item) const;           // what can be set on it
    const Json& PinsOf(const Json& node) const;                               // of a node in the open view: its fields; for a call of a function what goes into it
    const Json& PinsOf(const Json& node, const QString& function) const;     // the same where another function is meant than the open one
    QStringList InputsOf(const QString& function) const;
    const Json& ValueInputs() const;                                          // of the open function, written like variables: name, type, entries...
    const Json* Known(const QString& name) const;                             // what an expression in the open view calls so: a value input, else a variable
    bool GivesValue(const Json& node) const;                                  // and not a pose
    QString TitleOf(const Json& node) const;
    QStringList SpacesOf(const Json& node) const;                             // of a blend space node: all that it chooses from
    QString AxisOf(const Json& node, const QString& pin, const char* field = "name") const;  // what its "x" or "y" stands for in them
    bool HasPin(const Json& node, const QString& pin) const;                  // no "y" when they have only one axis
    QString EngineId(const View& view, const QString& id) const;              // as the game names the node

    static const Json* At(const Json& object, const QString& path);           // "layers.0.mask"
    static void SetAt(Json& object, const QString& path, Json value);         // null takes it out

    // --- changing: one step to undo each, or one for all with the same gesture, or for all in here
    void Together(const std::function<void()>& changes);
    void Change(const std::function<void(Json&)>& how, const View& view, const Item& item, const QString& gesture = QString());
    void Set(const View& view, const QList<Item>& items, const QString& path, const Json& value, const QString& gesture = QString());
    QString AddNode(const QString& type, const QPointF& at, const Json& fields = Json::object());
    void Move(const QList<Item>& items, const QPointF& by, const QString& gesture);
    void Remove(const QList<Item>& items);
    bool Connect(const QString& from, const QString& out, const End& to);     // false when that would be a circle
    void Disconnect(const End& to);
    void DisconnectOutput(const QString& from);
    bool WouldCircle(const QString& from, const QString& to) const;
    void AddState(const QPointF& at);
    void RenameState(const View& machine, const QString& name, const QString& to);
    void AddArrow(const QString& from, const QString& to);
    void AddPoint(const QString& clip, QPointF at);
    QString AddSpace(const QString& name);
    bool IsNewSpace(const QString& name) const { return !m_saved.spaces.contains(name); }
    void RenameSpace(const QString& name, const QString& to);                 // only one that has no file yet
    void RemoveFile(const View& view);                                        // a blend space, its file goes to the bin when the graph is saved; or a montage
    QString AddMontage(const QString& name, const QString& clip = QString());
    void RenameMontage(const QString& name, const QString& to);               // the game plays it by its name
    QString ModelOfMontage(const QString& name) const;                        // that has it in its file: "base"
    QString AddSlot(const QString& name = "Slot");
    void RenameSlot(const QString& name, const QString& to);                  // and what is played in it, and the nodes and expressions of this graph
    void RemoveSlot(const QString& name);                                     // only when nothing uses it
    QString AddFunction(const QString& name);
    void RenameFunction(const QString& name, const QString& to);
    void RemoveFunction(const QString& name);
    void RenameInput(const QString& function, const QString& name, const QString& to);
    QString FreshInput(const QString& function, const QString& type, const QString& wanted = QString()) const;   // a name for a new one; no type: a pose
    bool KeepsInput(const View& view, const Json& node) const;                // an input that an override has from the parent's function
    QString AddVariable(const QString& type);                                 // its name; it is selected
    void RenameVariable(const QString& name, const QString& to);              // and everything that reads it
    void RemoveVariable(const QString& name);                                 // only when nothing reads it
    void MoveVariable(const QString& name, int by);
    void RenameEntry(const QString& variable, int index, const QString& to);  // of an enum
    static bool IsPlainName(const QString& name);                             // expressions can use it
    bool IsFree(const QString& name, bool variable);                          // for a new variable, or else a value input; says why not
    const Json& Comments(const View& view) const;
    QString AddComment(const QRectF& around);                                 // its id
    void Copy();
    void Paste(const QPointF& at);
    void Duplicate();
    void SetRoot(const char* key, const Json& value);                         // of the file: clipsFrom, skeleton
    QStringList SkeletonFiles() const;
    QStringList ModelFiles() const;                                           // of the game, as the graph names them
    void Swap(const QString& path, int from, int to);                         // of a list of the selected node

    bool IsMuted(const View& view, const QString& id) const { return m_muted.contains(view.Key() + id); }
    void SetMuted(const View& view, const QString& id, bool muted);           // while trying things out; never in the file

    // --- the montage that is open
    MontageData::LengthOf ClipLengths() const;
    double MontageLength() const;
    void SetMontage(const Json& montage, const QString& gesture = QString());
    void SetNext(int section, const Json& next);                              // a name; null: the montage ends; discarded: what follows
    QStringList NotifyNames(Item::Kind kind) const;                           // in use: of events or of ranges
    double BlendTime(bool out) const;                                         // its own, else that of the slot

    // --- the preview
    void SetActive(bool active);                                              // the Graph screen is open
    bool IsRunning() const { return m_running; }
    const QString& Trouble() const { return m_trouble; }
    const QList<Mistake>& Mistakes() const { return m_mistakes; }
    const Mistake* MistakeOf(const QString& engineId, const QString& field = QString()) const;
    void ShowMistake(const Mistake& mistake);
    QString PlaceOf(const Mistake& mistake) const;                            // the node it is in, as the user knows it
    const Json* Now(const QString& engineId) const;                           // what a node does; null = it does not run
    const Json& NowAll() const { return m_now; }
    void Ask(const QString& engineId, const QString& field);                  // the parts of this expression, in NowAll()
    QString AdditiveOf(const QString& engineId) const { return Text(m_additive, engineId.toStdString().c_str()); }   // "Local", "Mesh"; empty: it gives a whole pose
    const Json* SpaceNow(const QString& name) const;                          // places and lengths of a blend space's clips
    Json ValueOf(const QString& variable) const;
    void SetVariable(const QString& name, const Json& value);
    void Play(const QString& slot, const QString& clip);
    void PlayMontage(const QString& slot, const QString& montage);
    void Stop(const QString& slot);
    const Json* MontageNow(const QString& name) const;                        // as the game reads it: what its clips tell, what is wrong
    double MontageTime() const;
    QString MontageSection() const;                                           // the one that plays
    bool IsMontageSeen() const;                                               // the graph shows its slot
    void HoldMontage(double time);                                            // stays at this moment
    void ReleaseMontage();                                                    // plays on from there
    void JumpTo(const QString& section);
    void GoOnWith(const QString& section);                                    // when the one that plays is over
    bool MontageLoops() const { return m_loops; }
    void SetMontageLoops(bool loops);
    bool HasSlot() const;                                                     // the graph has the one of the open montage
    bool IsAlone() const { return m_alone || !HasSlot(); }
    void SetAlone(bool alone);                                                // without the graph around it
    bool CanCompare() const { return m_rival; }                               // the game has an older way to animate it
    bool Compares() const { return m_compares; }
    void SetCompares(bool compares);

signals:
    void Changed();
    void Ticked();
    void Found();                                                             // what is selected now was looked for: show it
    void Said(const QString& message);

private:
    struct Meta                                                               // what a .skmm has for graphs
    {
        QStringList slotNames;
        QMap<QString, Json> montages;
        bool operator==(const Meta&) const = default;
    };
    struct State
    {
        Json graph;
        QMap<QString, Json> spaces;                                           // with those from the folders of the parents
        QMap<QString, Meta> metas;                                            // by model, only those that are not as they were read
        QString parent;                                                       // as the file names it
        std::shared_ptr<const State> from;                                    // what comes from there
        Json lost = Json::array();                                            // changes that fit nothing in it
        QStringList files, models;                                            // of `from`: where it was read, and what its parents were made for
        bool operator==(const State& other) const { return graph == other.graph && spaces == other.spaces && metas == other.metas && from == other.from && lost == other.lost; }
        bool operator!=(const State& other) const { return !(*this == other); }
    };
    struct Step { State state; View view; };

    void OtherModel();
    bool Read(const QString& path, State* into, QString* error) const;
    bool ReadParent(const QString& path, const Json& file, State* into, QString* error) const;   // `into` has the files of its own folder
    static Json FileOf(const State& state);                                   // as it is written
    void FindChanges();
    void FindChildren();
    QString Folder() const;
    static Json* Graph(State& state, const View& view);
    Json* Object(State& state, const View& view, const Item& item) const;
    QStringList ModelsOf(const State& state) const;                           // as the game names them, the nearest first
    static Meta ReadMeta(const QString& path);
    const Meta& Read(const QString& model) const;                             // its .skmm as it was when the graph was opened
    const Meta& MetaOf(const State& state, const QString& model) const;
    Meta& OwnMeta(State& state, const QString& model) const;                  // to be changed
    QString HomeOf(const State& state, const QString& montage) const;         // the model that has it; empty: none has
    Json* Montage(State& state, const QString& name) const;                   // to be changed
    QString MetaPath(const QString& model) const;
    bool SaveMetas(QString* error);
    static int SlotUses(Json& json, const QString& slot, const QString& to = QString());   // anywhere in it; renames them when `to` is something
    QStringList OthersWith(const QString& slot) const;                        // graphs that use it from the same model
    Json* Holder(State& state, const View& view) const;                      // of the comments: a graph, or a machine
    int UsesOf(Json& root, const QString& variable, const QString& to = QString()) const;   // renames them when `to` is something
    int UsesIn(Json& graph, const QString& function, const QString& name, const QString& to) const;   // in this graph, without those inside of it
    std::vector<Json> InputNodes(const QString& function) const;
    QStringList InputNames() const;
    const Json& Kept(const Json& fields) const;                               // stays where it is, for those who hold on to a field
    const Json& EntriesOf(const Json& input) const;                           // of the enum that it is
    void SetInput(State& next, const QString& function, const QString& name, const QString& path, const Json& value);
    void CallInput(State& next, const QString& function, const QString& name, const QString& to) const;
    static void ForGraph(Json& graph, const std::function<void(Json&)>& visit);   // and those of its states
    void Apply(State next, const QString& gesture = QString());
    void Went(QList<Step>& from, QList<Step>& to);
    void ReadBeside();                                                        // keeps the files as they are on the disk
    void Follow(const Json& more = Json::object());                           // the preview plays the montage that is open
    void Settle();                                                            // after any change: drops what is gone, tells the preview
    void Send();
    void Tick();
    void ReadBones(const Json& names, const Json& parents);
    QString PrefixOf(const QString& function) const;
    QString FreshId(const Json& graph) const;
    void Walk(const Json& graph, const View& view, int depth, QList<Row>& rows) const;
    Json SlotOf(const Json* montage) const;                                   // the node it plays in, as it is in the graph
    void SetOnMontage(Json& montage, const QList<Item>& items, const QString& path, const Json& value) const;
    static QStringList CachedIn(Json& graph);                                 // the names its Cache Pose nodes give
    void RenameCached(State& state, const View& view, const QString& name, const QString& to) const;     // for all that can use it
    void RenameBone(State& state, const QString& name, const QString& to) const;                         // a virtual one
    void ForGraphs(Json& root, const std::function<void(Json&)>& visit) const;
    void ForGraphs(Json& root, const std::function<void(Json&, const QString& function)>& visit) const;

    Workspace& m_workspace;
    QString m_model;                                                          // that runs it
    bool m_ready = false;                                                     // the preview has it
    QString m_path;
    State m_state, m_saved;
    QMap<QString, QByteArray> m_disk;                                         // the files as they were read or written
    mutable QMap<QString, Meta> m_read;
    QMap<QString, Json> m_montages;                                           // of all its models; the nearest counts
    QStringList m_slots;
    QList<Step> m_undo, m_redo;
    QString m_gesture, m_together;

    View m_view;
    QList<Item> m_selected;
    QSet<QString> m_muted;
    QList<Own> m_changes;
    QSet<QString> m_own;
    QStringList m_children;

    Json m_nodeTypes = Json::array(), m_functions = Json::array(), m_clips = Json::array();
    int m_version = 0;                                                        // of the file: counts its changes
    mutable QString m_placesAre;
    mutable QList<Place> m_places;                                            // the last ones that were asked for
    mutable Json m_montageFields;
    mutable QHash<QString, std::shared_ptr<Json>> m_kept;                     // the fields of calls and inputs, by what they are
    mutable QString m_inputsAre;
    mutable Json m_inputs;                                                    // what ValueInputs() gave
    mutable Json m_variableFields;                                            // what FieldsOf() gave for a variable
    QStringList m_masks, m_virtual, m_bones;                                             // a bone right after the one it hangs on, as a tree
    QHash<QString, int> m_depths;
    Json m_montagesNow = Json::array(), m_notifies = Json::array();
    QString m_watched;                                                        // the montage the preview plays
    double m_montageTime = 0.0;                                               // while it is held
    bool m_held = false, m_loops = true, m_alone = false, m_played = false;
    Json m_spacesNow = Json::array(), m_now = Json::object(), m_values = Json::object(), m_asked = Json::object(), m_additive = Json::object();
    QMap<QString, Json> m_set;                                                // variables as the user left them
    QList<Mistake> m_mistakes;
    QString m_trouble;
    PreviewProcess* m_told = nullptr;                                         // the game that has been asked for its nodes
    bool m_active = false, m_running = false, m_rival = false, m_compares = false;
    QTimer m_tick;
};
