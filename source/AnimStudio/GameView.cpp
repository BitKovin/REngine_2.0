#include "GameView.h"

#include "Theme.h"

#include <QPainter>
#include <QTimer>

#ifdef Q_OS_WIN
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

GameView::GameView(QWidget* parent) : QWidget(parent)
{
    setAttribute(Qt::WA_NativeWindow);                      // the game window needs a real window to live in
    setAttribute(Qt::WA_DontCreateNativeAncestors);
    setAttribute(Qt::WA_OpaquePaintEvent);
    setMinimumSize(320, 180);
    setFocusPolicy(Qt::ClickFocus);
    setMouseTracking(true);

    // If the game sizes its own window anyway, put it back.
    auto* keeper = new QTimer(this);
    connect(keeper, &QTimer::timeout, this, [this] { Fit(); });
    keeper->start(500);
}

void GameView::SetMessage(const QString& message)
{
    if (m_message == message) return;
    m_message = message;
#ifdef Q_OS_WIN
    if (m_child) ShowWindowAsync(static_cast<HWND>(m_child), message.isEmpty() ? SW_SHOWNA : SW_HIDE);
#endif
    update();
}

#ifdef Q_OS_WIN
namespace
{
    struct Search { DWORD process; HWND found; };

    BOOL CALLBACK IsGameWindow(HWND window, LPARAM parameter)
    {
        auto* search = reinterpret_cast<Search*>(parameter);
        DWORD process = 0;
        GetWindowThreadProcessId(window, &process);
        char name[64] = {};
        GetClassNameA(window, name, sizeof(name));
        if (process != search->process || strcmp(name, "SDL_app") != 0) return TRUE;
        search->found = window;
        return FALSE;
    }
}
#endif

bool GameView::Attach(qint64 processId)
{
#ifdef Q_OS_WIN
    Search search{ DWORD(processId), nullptr };
    EnumWindows(IsGameWindow, reinterpret_cast<LPARAM>(&search));
    if (!search.found) return false;

    HWND before = static_cast<HWND>(m_child);
    HWND child = search.found;
    SetWindowLongPtr(child, GWL_STYLE, WS_CHILD | WS_CLIPSIBLINGS | WS_DISABLED);
    SetWindowLongPtr(child, GWL_EXSTYLE, WS_EX_NOPARENTNOTIFY);
    SetParent(child, reinterpret_cast<HWND>(winId()));
    m_child = child;
    Fit();
    ShowWindowAsync(child, SW_SHOWNA);
    if (before && before != child) ShowWindowAsync(before, SW_HIDE);
    m_message.clear();
    return true;
#else
    Q_UNUSED(processId);
    return false;
#endif
}

void GameView::Detach()
{
    m_child = nullptr;
    update();
}

void GameView::Fit()
{
#ifdef Q_OS_WIN
    HWND child = static_cast<HWND>(m_child);
    if (!child) return;
    if (!IsWindow(child)) { Detach(); return; }

    const qreal ratio = devicePixelRatioF();
    const int w = qMax(64, qRound(width() * ratio)), h = qMax(64, qRound(height() * ratio));
    RECT now{};
    GetWindowRect(child, &now);
    POINT corner{ now.left, now.top };
    ScreenToClient(reinterpret_cast<HWND>(winId()), &corner);
    if (corner.x == 0 && corner.y == 0 && now.right - now.left == w && now.bottom - now.top == h) return;
    // The game may be busy loading; the app does not wait for it.
    SetWindowPos(child, nullptr, 0, 0, w, h, SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_ASYNCWINDOWPOS);
#endif
}

void GameView::resizeEvent(QResizeEvent* e)
{
    QWidget::resizeEvent(e);
    Fit();
}

void GameView::showEvent(QShowEvent* e)
{
    QWidget::showEvent(e);
    Fit();
}

void GameView::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.fillRect(rect(), QColor(0x2a, 0x2a, 0x2a));
    p.setPen(Theme::Muted);
    p.drawText(rect().adjusted(40, 40, -40, -40), Qt::AlignCenter | Qt::TextWordWrap, m_message);
}
