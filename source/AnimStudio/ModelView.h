#pragma once

#include "GameView.h"
#include "MetaFile.h"

class Workspace;

// The picture of the model: the mouse in it. Left: the handles, the parts, or in a test the tool. Right or on nothing:
// turn the camera. Middle: move it. Wheel: nearer and farther. In Clips mode there is only the camera.
// There is one picture, and the screen that is open has it.
class ModelView : public GameView
{
    Q_OBJECT
public:
    explicit ModelView(Workspace& workspace, QWidget* parent = nullptr);

signals:
    void MenuAsked(const QPoint& globalPoint);              // on the part that is selected now, or on nothing

protected:
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void mouseDoubleClickEvent(QMouseEvent*) override;
    void wheelEvent(QWheelEvent*) override;
    void leaveEvent(QEvent*) override;

private:
    enum class Doing { Nothing, Asking, Handle, Orbit, Pan, Hold };

    bool OnlyCamera() const;
    void Press(const Json& under);                          // what is under a press of the left button is known now
    void SendCamera(const QString& command, const QPointF& by);
    void DragTo(const QPointF& pixel);
    void EndDrag();

    Workspace& m_workspace;
    Doing m_doing = Doing::Nothing;
    Qt::MouseButton m_button = Qt::NoButton;
    QPointF m_press, m_last, m_owed;                        // in pixels of the picture; what the camera has yet to move
    bool m_moved = false, m_cameraMoves = false;
    int m_serial = 0;                                       // an answer that comes after its button was let go is old
    QString m_handle, m_under;
};
