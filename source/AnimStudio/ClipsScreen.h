#pragma once

#include "ClipEdit.h"
#include "ListPopup.h"

#include <QWidget>

class ClipPanel;
class ModelView;
class QHBoxLayout;
class QLineEdit;
class QListWidget;
class QSplitter;
class Timeline;
class Workspace;

// Clips mode: the clips on the left, the picture, what is selected on the right, and the timeline below.
class ClipsScreen : public QWidget
{
    Q_OBJECT
public:
    ClipsScreen(Workspace& workspace, ModelView* view, QWidget* parent = nullptr);

    void TakeView();                                        // the picture comes here; the other screen has it no more
    QList<ListEntry> Commands();                            // everything this screen can do, for the search
    ClipEdit& Clip() { return m_clip; }

    QByteArray Sizes() const;                               // where the user put the line above the timeline
    void SetSizes(const QByteArray& sizes);

private:
    QWidget* MakeList();
    void Refresh();
    void Fill();
    void Show(const QString& clip);
    void ShowNext(int by);
    void Go(double time);
    void Rename();

    Workspace& m_workspace;
    ClipEdit m_clip;
    ModelView* m_view;
    QHBoxLayout* m_upper;
    QSplitter* m_split;
    QLineEdit* m_search;
    QListWidget* m_list;
    Timeline* m_timeline;
    ClipPanel* m_panel;
    QStringList m_listed;                                   // what the list was made of, to leave it alone when it is the same
};
