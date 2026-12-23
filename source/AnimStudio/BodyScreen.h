#pragma once

#include "ListPopup.h"

#include <QWidget>

class ModelView;
class IconButton;
class PickButton;
class QHBoxLayout;
class QLabel;
class Segment;
class SlideBar;
class Workspace;

// Body mode: the tools on the left, the picture, the selected part on the right, and below what plays and what the
// physics does with it.
class BodyScreen : public QWidget
{
    Q_OBJECT
public:
    BodyScreen(Workspace& workspace, ModelView* view, QWidget* parent = nullptr);

    void TakeView();                                        // the picture comes here; the other screen has it no more

    QList<ListEntry> Commands();                            // everything this screen can do, for the search

private:
    QWidget* MakeTools();
    QWidget* MakeBar();
    void Refresh();
    void RefreshTime();
    void PickTool(int index);
    void SetUpTool(const QString& tool, QWidget* at);
    void PickClip();
    void PickPlace();
    void OpenMenu(const QPoint& globalPoint);
    void CopyBodyFrom();
    void TurnMode(int by);

    Workspace& m_workspace;
    ModelView* m_view;
    QHBoxLayout* m_upper;
    QList<IconButton*> m_editTools, m_testTools;
    IconButton* m_play;
    PickButton* m_clip;
    SlideBar* m_time;
    QLabel* m_seconds;
    Segment* m_mode;
    SlideBar* m_strength;
    IconButton* m_repeat;
    PickButton* m_place;
};
