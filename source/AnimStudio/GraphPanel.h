#pragma once

#include "GraphEdit.h"

#include <QHash>
#include <QWidget>

class ExpressionLine;
class IconButton;
class QLabel;
class QLineEdit;
class QScrollArea;
class QVBoxLayout;

// Everything about what is selected in the graph. The rows come from the fields the game describes, so a node that is
// written tomorrow has its panel at once. With nothing selected it is about what is open.
class GraphPanel : public QWidget
{
    Q_OBJECT
public:
    explicit GraphPanel(GraphEdit& graph, QWidget* parent = nullptr);

    void Rename();                                          // types in the title

signals:
    void GraphAsked(const QString& path);                   // to be opened: the parent, a child
    void ChildAsked();                                      // a new child of this graph
    void SlotAdded(const QString& name);                    // its name is still to be given

private:
    // One value of the selected thing, and how it is set.
    struct Row
    {
        QString path, label, doc, unit, group, control, type;
        const Json* field = nullptr;
        const Json* value = nullptr;                        // null = not set
        bool pin = false, onNode = false, own = false, several = false;
        int list = -1, entry = -1;                          // in a table: which one, and the row in it
    };
    struct Table { QString path, label, group; const Json* field = nullptr; int count = 0; QList<const Json*> columns; int from = 1; };
    struct Shown { std::function<void(const Row&)> show; };

    void Refresh();
    void Tick();
    void Collect();
    void Add(const Json& fields, const Json& object, const QString& path, const QString& group, int list = -1, int entry = -1);
    QString ControlOf(const Json& field, const Json* value, const QString& path) const;
    void Build();
    void BuildHead(QVBoxLayout* column);
    void BuildRow(QVBoxLayout* column, int index);
    void BuildTable(QVBoxLayout* column, const Table& table, int index, bool among);
    QVBoxLayout* BuildGroup(QVBoxLayout* column, const QString& name, std::function<void()> add = nullptr);
    void BuildNow(QVBoxLayout* column);
    void BuildClipSources(QVBoxLayout* column);
    void BuildParent(QVBoxLayout* column);                  // of a child graph: whose it is
    void BuildChanges(QVBoxLayout* column);                 // and what it has another way
    void BuildChildren(QVBoxLayout* column);
    void BuildUses(QVBoxLayout* column);
    QWidget* MakeControl(int index);
    void Menu(int index, const QPoint& at);
    void Write(int index);                                  // turns the row into a line for an expression
    void Put(const QString& path, const Json& value, const QString& gesture = QString());
    QStringList ChoicesOf(const QString& path, const QString& type) const;
    void AddTo(const Table& table);
    bool IsFixed(const Table& table) const;
    QString ValueOf(const GraphEdit::Own& own) const;
    const Json* One() const;
    QString EngineIdOfItem(QString* prefix = nullptr) const;
    void TakeTitle(const QString& text);

    GraphEdit& m_graph;
    GraphEdit::View m_view;                                 // what the panel is about: a node there, a state, an arrow...
    QList<GraphEdit::Item> m_items;
    QString m_title, m_kind;
    bool m_canRename = false, m_canMute = false;
    bool m_fixed = false;                                   // only the values can be changed: in a child graph

    QList<Row> m_rows;
    QList<Table> m_tables;
    QSet<QString> m_written;                                // constants that are shown as a line of text now
    QString m_signature;
    QHash<QString, Shown> m_shown;                          // by path

    QScrollArea* m_scroll = nullptr;
    QLineEdit* m_name = nullptr;
    QLabel* m_small = nullptr;
    IconButton* m_eye = nullptr;
    QWidget* m_now = nullptr;                               // paints itself from what runs
    QWidget* m_parts = nullptr;
    QString m_try;                                          // the clip to play in the slot
};
