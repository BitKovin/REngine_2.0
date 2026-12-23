#include "ModelView.h"

#include "Workspace.h"

#include <QMouseEvent>

#include <utility>

namespace
{
    constexpr double DragStart = 4.0;   // pixels before a press becomes a drag

    Json Pixel(const QPointF& point) { return { point.x(), point.y() }; }
}

ModelView::ModelView(Workspace& workspace, QWidget* parent) : GameView(parent), m_workspace(workspace)
{
}

void ModelView::mousePressEvent(QMouseEvent* e)
{
    PreviewProcess* preview = m_workspace.Preview();
    if (!preview || !m_workspace.IsShown() || m_doing != Doing::Nothing) return;

    m_press = m_last = ToPixels(e->position());
    m_owed = QPointF();
    m_cameraMoves = false;
    m_moved = false;
    m_button = e->button();
    m_under.clear();
    const int serial = ++m_serial;

    if (e->button() == Qt::MiddleButton) { m_doing = Doing::Pan; return; }
    if (e->button() != Qt::LeftButton && e->button() != Qt::RightButton) return;
    if (OnlyCamera() || (e->button() == Qt::LeftButton && e->modifiers() & Qt::AltModifier)) { m_doing = Doing::Orbit; return; }

    m_doing = e->button() == Qt::RightButton ? Doing::Orbit : Doing::Asking;
    preview->Forget("hover");
    preview->Call("pick", { { "screen", Pixel(m_press) } }, [this, serial](const Json& under) {
        if (serial != m_serial) return;
        m_under = Text(under, "part");
        if (m_doing == Doing::Asking) Press(under);
    });
}

bool ModelView::OnlyCamera() const
{
    return m_workspace.Shown() != Workspace::Screen::Body;
}

void ModelView::Press(const Json& under)
{
    PreviewProcess* preview = m_workspace.Preview();
    const QString part = Text(under, "part"), tool = m_workspace.Tool();
    m_handle = Text(under, "handle");

    if (m_workspace.IsTesting())
    {
        m_doing = part.isEmpty() ? Doing::Orbit : Doing::Nothing;
        if (part.isEmpty()) return;
        if (tool == "grab")
        {
            m_doing = Doing::Hold;
            m_workspace.Select(part);
            if (preview) preview->Call("grab", { { "screen", Pixel(m_press) } });
        }
        else m_workspace.Hit(tool, m_press);
        return;
    }

    if (!m_handle.isEmpty())
    {
        m_doing = Doing::Handle;
        if (m_moved) DragTo(m_last);
        return;
    }
    if (!part.isEmpty()) m_workspace.Select(part);
    m_doing = Doing::Orbit;
}

void ModelView::DragTo(const QPointF& pixel)
{
    if (PreviewProcess* preview = m_workspace.Preview())
        preview->CallLatest("drag", "drag", { { "handle", m_handle.toStdString() }, { "from", Pixel(m_press) }, { "to", Pixel(pixel) } });
}

void ModelView::mouseMoveEvent(QMouseEvent* e)
{
    PreviewProcess* preview = m_workspace.Preview();
    if (!preview || !m_workspace.IsShown()) return;
    const QPointF pixel = ToPixels(e->position());

    if (m_button == Qt::NoButton)
    {
        if (OnlyCamera()) { setCursor(Qt::ArrowCursor); return; }
        preview->CallLatest("hover", "hover", { { "screen", Pixel(pixel) } }, [this](const Json& under) {
            const bool handle = !Text(under, "handle").isEmpty();
            if (m_button == Qt::NoButton) setCursor(handle ? Qt::PointingHandCursor : m_workspace.IsTesting() && !Text(under, "part").isEmpty() ? Qt::CrossCursor : Qt::ArrowCursor);
        });
        return;
    }

    const QPointF by = pixel - m_last;
    if (!m_moved)
    {
        if ((pixel - m_press).manhattanLength() < DragStart) return;
        m_moved = true;
    }
    m_last = pixel;

    switch (m_doing)
    {
    case Doing::Handle: DragTo(pixel); break;
    case Doing::Orbit: SendCamera("orbit", by); break;
    case Doing::Pan: SendCamera("pan", by); break;
    case Doing::Hold: preview->CallLatest("hold", "grabMove", { { "screen", Pixel(pixel) } }); break;
    default: break;
    }
}

// The camera moves by steps, and none of them may be lost when they come faster than the preview takes them.
void ModelView::SendCamera(const QString& command, const QPointF& by)
{
    m_owed += by;
    if (m_cameraMoves || m_owed.isNull() || !m_workspace.Preview()) return;
    m_cameraMoves = true;
    const QPointF sent = std::exchange(m_owed, QPointF());
    m_workspace.Preview()->Call(command, { { "by", Pixel(sent) } }, [this, command](const Json&) {
        m_cameraMoves = false;
        SendCamera(command, QPointF());
    });
}

void ModelView::EndDrag()
{
    PreviewProcess* preview = m_workspace.Preview();
    if (!preview) return;
    preview->Forget("drag");
    if (!m_moved) { preview->Call("release"); return; }

    const QString part = m_workspace.Selected();
    preview->Call("drag", { { "handle", m_handle.toStdString() }, { "from", Pixel(m_press) }, { "to", Pixel(m_last) } }, [this, part](const Json& answer) {
        if (answer.contains("hitbox")) m_workspace.Change({ { "part", part.toStdString() }, { "set", answer["hitbox"] } });
        else if (m_workspace.Preview()) m_workspace.Preview()->Call("release");
    });
}

void ModelView::mouseReleaseEvent(QMouseEvent* e)
{
    if (e->button() != m_button) return;
    const Doing was = m_doing;
    const bool click = !m_moved;
    const bool testing = m_workspace.IsTesting();
    m_button = Qt::NoButton;
    m_doing = Doing::Nothing;

    if (was == Doing::Handle) EndDrag();
    if (was == Doing::Hold && m_workspace.Preview())
    {
        m_workspace.Preview()->Forget("hold");
        m_workspace.Preview()->Call("release");
    }

    PreviewProcess* preview = m_workspace.Preview();
    if (!preview || !click || OnlyCamera()) return;

    // The answers come in order: by the time of this one the press has its own.
    const QPoint global = e->globalPosition().toPoint();
    const bool right = e->button() == Qt::RightButton;
    if (right)
        preview->Call("pick", { { "screen", Pixel(m_press) } }, [this, global](const Json& under) {
            const QString part = Text(under, "part");
            if (!part.isEmpty()) m_workspace.Select(part);
            emit MenuAsked(global);
        });
    else if (was == Doing::Asking)
    {
        // Let go before it was known what is there: a click all the same.
        const int serial = m_serial;
        const QPointF at = m_press;
        preview->Call("pick", { { "screen", Pixel(at) } }, [this, serial, at, testing](const Json& under) {
            if (serial != m_serial || m_button != Qt::NoButton || testing != m_workspace.IsTesting()) return;
            const QString part = Text(under, "part");
            if (!testing) { if (Text(under, "handle").isEmpty()) m_workspace.Select(part); }
            else if (!part.isEmpty() && m_workspace.Tool() != "grab") m_workspace.Hit(m_workspace.Tool(), at);
        });
    }
    else if (was == Doing::Orbit && !testing && m_under.isEmpty()) m_workspace.Select(QString());
}

void ModelView::mouseDoubleClickEvent(QMouseEvent* e)
{
    // The second press of a fast pair is a press as well; on a part it also brings the part near.
    mousePressEvent(e);
    if (e->button() == Qt::LeftButton && !OnlyCamera() && !m_workspace.IsTesting() && !m_workspace.Selected().isEmpty()) m_workspace.FrameSelected();
}

void ModelView::wheelEvent(QWheelEvent* e)
{
    if (!m_workspace.Preview() || !m_workspace.IsShown()) return;
    m_workspace.Preview()->Call("zoom", { { "steps", e->angleDelta().y() / 120.0 } });
}

void ModelView::leaveEvent(QEvent*)
{
    PreviewProcess* preview = m_workspace.Preview();
    if (!preview || !m_workspace.IsShown() || OnlyCamera()) return;
    preview->Forget("hover");
    preview->Call("hover");
}
