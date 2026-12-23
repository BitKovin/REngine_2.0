#pragma once

#include "ClipEdit.h"

#include <QWidget>

class FoldButton;
class IconButton;
class NumberField;
class PickButton;
class QLabel;
class Segment;
class TextField;
class Timeline;
class Workspace;

// What is selected in the clip and nothing else: an event, a range, a contact or a key. Without a selection: the clip, and
// whether it is additive.
class ClipPanel : public QWidget
{
    Q_OBJECT
public:
    ClipPanel(Workspace& workspace, ClipEdit& clip, Timeline& timeline, QWidget* parent = nullptr);

    void Rename(const QPoint& at);                          // the selected one

private:
    void Refresh();
    void Change(const char* key, const Json& value, const QString& gesture = QString());
    void ChangeAdditive(const char* key, const Json& value, const QString& gesture = QString());
    double LengthOf(const QString& clip) const;

    Workspace& m_workspace;
    ClipEdit& m_clip;
    Timeline& m_timeline;

    PickButton* m_title;
    NumberField* m_time;
    NumberField* m_start;
    NumberField* m_end;
    NumberField* m_value;
    Segment* m_shape;
    TextField* m_data[3];
    FoldButton* m_fold;
    QWidget* m_advanced;
    QLabel* m_length;
    QLabel* m_speed;
    Segment* m_space;                                       // off, local, mesh
    PickButton *m_base, *m_baseClip;                        // what it is compared with
    NumberField* m_frame;
    IconButton* m_take;
    QWidget *m_additive, *m_baseRow, *m_baseClipRow, *m_frameRow;
    QWidget *m_timeRow, *m_startRow, *m_endRow, *m_valueRow, *m_shapeRow, *m_dataRow, *m_lengthRow, *m_speedRow;
};
