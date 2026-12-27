#pragma once

#include "GraphEdit.h"
#include "ListPopup.h"

#include <QWidget>

class GraphCanvas;
class GraphPanel;
class IconButton;
class ModelView;
class MontageTimeline;
class PickButton;
class QLabel;
class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QScrollArea;
class QSplitter;
class QVBoxLayout;
class Segment;
class Workspace;

// Graph mode: what is in the graph and its variables on the left, the graph, and on the right the character that
// runs it over the details of what is selected. A montage has its timeline there, with the character large above it.
class GraphScreen : public QWidget
{
    Q_OBJECT
public:
    GraphScreen(Workspace& workspace, GraphEdit& graph, ModelView* view, QWidget* parent = nullptr);

    void TakeView();                                        // the picture comes here; the other screens have it no more
    QList<ListEntry> Commands();                            // everything this screen can do, for the search
    GraphCanvas* Canvas() const { return m_canvas; }
    MontageTimeline* Montage() const { return m_montage; }

    QByteArray Sizes() const;                               // where the user put the lines between the parts
    void SetSizes(const QByteArray& sizes);

signals:
    void ClipAsked(const QString& clip);                    // to be opened on the Clips screen
    void NewAsked();                                        // a new graph
    void OpenAsked(QWidget* at);                            // the list of all graphs
    void GraphAsked(const QString& path, const QString& function = QString());   // this one: the parent of a child graph, or a child
    void ChildAsked();                                      // a new child of this graph
    void ModelPicked(const QString& path);                  // another model is to run this graph

private:
    struct Shown { QString name; std::function<void()> refresh; };

    QWidget* MakeSide();
    QWidget* MakeBar();
    void Refresh();
    void Arrange();                                         // the picture is where what is open has it
    void Tick();
    void NameNew(const GraphEdit::View& view);              // opened, with its name ready to be typed
    void AddClip(const QString& clip);                      // from the list on the left
    void FillTree();
    void FillVariables();
    void FillClips();
    void TreeMenu(const QPoint& at);
    void AddPart();
    void AddVariable();
    void VariableMenu(const QString& name, const QPoint& globalPoint);
    void FillSlots();
    void SlotMenu(const QPoint& at);
    void NameSlot(const QString& name);
    void PickModel();

    Workspace& m_workspace;
    GraphEdit& m_graph;
    ModelView* m_view;
    GraphCanvas* m_canvas;
    GraphPanel* m_panel;
    MontageTimeline* m_montage;
    QSplitter *m_across, *m_right, *m_film;                 // the last one: the picture over the timeline of a montage
    QWidget* m_frame;                                       // the picture and what is below it
    QByteArray m_filmSizes;
    Segment* m_around;                                      // a montage in the graph, or alone
    QLabel* m_unseen;
    QVBoxLayout* m_picture;

    Segment* m_segment;
    IconButton *m_add, *m_addVariable, *m_addSlot;
    PickButton* m_override;                                 // in a child: what it can have another way than its parent
    QWidget *m_parts, *m_clips;                             // the two pages on the left
    QListWidget *m_tree, *m_slots, *m_clipList;
    QLineEdit* m_search;
    QScrollArea* m_scroll;
    QString m_treeIs, m_variablesAre, m_slotsAre, m_clipsAre;           // what they were made of, to leave them alone when it is the same
    QList<GraphEdit::Row> m_rows;
    QList<Shown> m_variables;

    PickButton *m_new, *m_other;
    IconButton *m_play, *m_beside;
    PickButton *m_speed, *m_model, *m_place;
};
