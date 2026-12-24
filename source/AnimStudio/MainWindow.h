#pragma once

#include "GraphEdit.h"
#include "Workspace.h"

#include <QElapsedTimer>
#include <QWidget>

class QLabel;

class BodyScreen;
class ClipsScreen;
class GraphScreen;
class IconButton;
class ModelView;
class PickButton;
class QStackedWidget;
class Segment;

class MainWindow : public QWidget
{
    Q_OBJECT
public:
    explicit MainWindow(QWidget* parent = nullptr);

    void OpenFromArguments(const QStringList& arguments);   // a file, else what was open last
    bool Open(const QString& path);                         // a model, which the open graph then runs on, or a graph with the model it was made for
    bool NewGraph(const QString& path, const QString& parent = QString());   // for the open model
    Workspace& Work() { return m_workspace; }
    GraphEdit& Graph() { return m_graph; }
    GraphScreen* GraphPage() const { return m_graphs; }
    void ShowScreen(Workspace::Screen screen);
    void Travel(bool back);                                 // through the places that were open, as in a browser

protected:
    bool eventFilter(QObject*, QEvent*) override;           // the two buttons at the side of the mouse
    void closeEvent(QCloseEvent*) override;
    void changeEvent(QEvent*) override;
    void dragEnterEvent(QDragEnterEvent*) override;
    void dropEvent(QDropEvent*) override;

private:
    struct Place
    {
        Workspace::Screen screen = Workspace::Screen::Body;
        QString model;
        QString clip;                                       // on the Clips screen
        QString graph;                                      // on the Graph screen: its file, and what is open of it
        GraphEdit::View view;
        QList<GraphEdit::Item> selected;                    // comes back with it, but is no other place
        // The model a graph runs on is no place.
        bool IsSame(const Place& other) const { return screen == other.screen && clip == other.clip && graph == other.graph && view == other.view && (model == other.model || !graph.isEmpty()); }
    };

    QWidget* MakeTop();
    void Refresh();
    Place Here() const;
    bool IsThere(const Place& place) const;
    void Note();                                            // after any change: is it another place?
    bool Save(bool model = true, bool graph = true);
    bool MayLeave(bool model, bool graph);                  // asks about what is not saved of them
    bool OpenModel(const QString& path);
    bool OpenGraph(const QString& path, const QString& model);
    void Remember(const char* list, const QString& path);   // as the last one, and in the list of recent ones
    void Undo();
    void Redo();
    bool IsGraph() const { return m_workspace.Shown() == Workspace::Screen::Graph; }
    void PickFile();                                        // of the open screen: a model or a graph
    void PickModel();
    void PickGraph(QWidget* at);
    void AskNewGraph(bool child = false);                   // a child of the open one
    void Browse();
    void ShowMistakes();
    void Search();
    void Say(const QString& message);

    Workspace m_workspace;
    GraphEdit m_graph{ m_workspace };
    ModelView* m_view = nullptr;                            // the screen that is open has it
    QStackedWidget* m_screens = nullptr;
    ClipsScreen* m_clips = nullptr;
    BodyScreen* m_body = nullptr;
    GraphScreen* m_graphs = nullptr;
    IconButton *m_back = nullptr, *m_forward = nullptr;
    PickButton* m_file = nullptr;
    QWidget* m_unsaved = nullptr;
    QLabel* m_game = nullptr;                               // that the file belongs to
    IconButton* m_mistakes = nullptr;
    IconButton* m_undo = nullptr;
    IconButton* m_redo = nullptr;
    IconButton* m_search = nullptr;
    Segment* m_mode = nullptr;

    QList<Place> m_behind, m_ahead;
    Place m_here;
    QElapsedTimer m_since;                                  // the last step from clip to clip
    bool m_travels = false;
};
