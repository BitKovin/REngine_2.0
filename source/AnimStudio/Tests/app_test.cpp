// Drives the real window with a mouse and keys of its own, against a real preview, and checks what comes of it.
//
//   AnimStudioTest [--shots <folder>] [--only <group>]
//
// The window stays off the screen and takes no focus. It works on a copy of a model that is deleted at the end.

#include "BodyScreen.h"
#include "ClipPanel.h"
#include "ClipsScreen.h"
#include "GraphCanvas.h"
#include "GraphFields.h"
#include "GraphPanel.h"
#include "GraphScreen.h"
#include "ModelView.h"
#include "MontageTimeline.h"
#include "ListPopup.h"
#include "MainWindow.h"
#include "Theme.h"
#include "Timeline.h"
#include "Widgets.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QPointer>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPainter>
#include <QSettings>
#include <QShortcut>
#include <QTemporaryDir>
#include <QTest>

#include <cstdio>

#ifdef Q_OS_WIN
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dbghelp.h>

// A crash says where it was.
static LONG WINAPI SayCrash(EXCEPTION_POINTERS* what)
{
    static bool once = false;
    const DWORD code = what->ExceptionRecord->ExceptionCode;
    if (once || (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_STACK_OVERFLOW && code != 0xe06d7363 && code != 0xc0000409)) return EXCEPTION_CONTINUE_SEARCH;
    once = code != 0xe06d7363;
    void* frames[40];
    const int count = CaptureStackBackTrace(0, 40, frames, nullptr);
    SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_UNDNAME);
    SymInitialize(GetCurrentProcess(), nullptr, TRUE);
    std::printf("CRASH %08lx\n", code);
    for (int i = 0; i < count; ++i)
    {
        alignas(SYMBOL_INFO) char room[sizeof(SYMBOL_INFO) + 256] = {};
        auto* symbol = reinterpret_cast<SYMBOL_INFO*>(room);
        symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
        symbol->MaxNameLen = 255;
        DWORD off = 0;
        IMAGEHLP_LINE64 line{ sizeof(line) };
        const bool known = SymFromAddr(GetCurrentProcess(), DWORD64(frames[i]), nullptr, symbol);
        const bool placed = SymGetLineFromAddr64(GetCurrentProcess(), DWORD64(frames[i]), &off, &line);
        std::printf("  %s %s:%lu\n", known ? symbol->Name : "?", placed ? line.FileName : "", placed ? line.LineNumber : 0);
    }
    std::fflush(stdout);
    return EXCEPTION_CONTINUE_SEARCH;
}
#endif

namespace
{
    int passed = 0, failed = 0;

    void Check(bool ok, const char* name, const QString& measured)
    {
        ok ? ++passed : ++failed;
        std::printf("%s %s: %s\n", ok ? "PASS" : "FAIL", name, measured.toUtf8().constData());
        std::fflush(stdout);
    }

    QByteArray ReadAll(const QString& path)
    {
        QFile file(path);
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    }

    struct Driver
    {
        MainWindow& window;
        Workspace& work;
        ModelView* view;
        QString shots;

        // Asks the preview and waits for the answer.
        Json Ask(const QString& command, const Json& arguments = Json::object())
        {
            Json given;
            bool done = false;
            if (!work.Preview()) return given;
            work.Preview()->Call(command, arguments, [&](const Json& answer) { given = answer; done = true; });
            (void)QTest::qWaitFor([&] { return done; }, 8000);
            return given;
        }

        void Settle()
        {
            for (int i = 0; i < 3; ++i) { Ask("now"); QTest::qWait(20); }
            QTest::qWait(160);   // the check after a change
            Ask("now");
        }

        QPoint Point(const Json& screen) const
        {
            return QPoint(qRound(screen[0].get<double>() / view->devicePixelRatioF()), qRound(screen[1].get<double>() / view->devicePixelRatioF()));
        }

        QPoint PartAt(const QString& bone)
        {
            const Json state = Ask("state");
            for (const Json& part : state["parts"])
                if (Text(part, "bone") == bone) return Point(part["screen"]);
            return QPoint();
        }

        QPoint HandleAt(const QString& name)
        {
            const Json state = Ask("state");
            for (const Json& handle : state["handles"])
                if (Text(handle, "name") == name) return Point(handle["screen"]);
            return QPoint();
        }

        // Sent to the widget alone: the cursor of whoever sits at the computer stays where it is.
        void Move(QWidget* widget, QPoint at, Qt::MouseButtons buttons)
        {
            QMouseEvent move(QEvent::MouseMove, at, widget->mapToGlobal(at), Qt::NoButton, buttons, {});
            QApplication::sendEvent(widget, &move);
        }

        void Drag(QWidget* widget, QPoint from, QPoint to, Qt::MouseButton button = Qt::LeftButton, int steps = 12)
        {
            Move(widget, from, Qt::NoButton);
            QTest::mousePress(widget, button, {}, from);
            QTest::qWait(60);
            for (int i = 1; i <= steps; ++i)
            {
                Move(widget, from + (to - from) * i / steps, button);
                QTest::qWait(10);
            }
            QTest::mouseRelease(widget, button, {}, to);
        }

        void Click(QWidget* widget, QPoint at)
        {
            QTest::mousePress(widget, Qt::LeftButton, {}, at);
            QTest::qWait(60);
            QTest::mouseRelease(widget, Qt::LeftButton, {}, at);
        }

        // A shortcut of the window: it has no focus here, so its action is started directly.
        void Key(const QKeySequence& keys)
        {
            for (QShortcut* shortcut : window.findChildren<QShortcut*>())
                if (shortcut->key() == keys && static_cast<QWidget*>(shortcut->parent())->isVisible()) { emit shortcut->activated(); return; }
            Check(false, "shortcut", keys.toString() + " does nothing");
        }

        // The field in the row of a label, as the user finds it.
        NumberField* Field(const QString& label, int index = 0)
        {
            for (QLabel* text : window.findChildren<QLabel*>())
                if (text->text() == label && text->isVisible())
                {
                    const QList<NumberField*> fields = text->parentWidget()->findChildren<NumberField*>();
                    if (index < fields.size()) return fields[index];
                }
            return nullptr;
        }

        void Type(NumberField* field, const QString& text)
        {
            Click(field, QPoint(20, 15));
            auto* edit = field->findChild<QLineEdit*>();
            if (!edit) { Check(false, "type", "the field opens no line to type in"); return; }
            edit->selectAll();
            QTest::keyClicks(edit, text);
            QTest::keyClick(edit, Qt::Key_Return);
        }

        QAbstractButton* Button(const QString& text)
        {
            for (QAbstractButton* button : window.findChildren<QAbstractButton*>())
                if (button->isVisible() && (button->text() == text || button->toolTip().startsWith(text))) return button;
            return nullptr;
        }

        double Mass(const QString& bone) { return Number(*work.File().Part(bone), "mass"); }

        // The window with the picture of the game in its place.
        void Shot(const QString& name)
        {
            if (shots.isEmpty()) return;
            Capture().save(shots + "/" + name + ".png");
        }

        // What Windows itself shows of the window, the game inside it included.
        QImage Capture()
        {
            Ask("now");
            QTest::qWait(200);
#ifdef Q_OS_WIN
            const QSize size = window.size() * window.devicePixelRatioF();
            HDC screen = GetDC(nullptr);
            HDC memory = CreateCompatibleDC(screen);
            HBITMAP bitmap = CreateCompatibleBitmap(screen, size.width(), size.height());
            HGDIOBJ before = SelectObject(memory, bitmap);
            PrintWindow(reinterpret_cast<HWND>(window.winId()), memory, 2);   // PW_RENDERFULLCONTENT
            SelectObject(memory, before);
            const QImage image = QImage::fromHBITMAP(bitmap).convertToFormat(QImage::Format_RGB32);
            DeleteObject(bitmap);
            DeleteDC(memory);
            ReleaseDC(nullptr, screen);
            return image;
#else
            return window.grab().toImage();
#endif
        }

        void ShotPopup(const QString& name)
        {
            if (shots.isEmpty()) return;
            if (QWidget* popup = QApplication::activePopupWidget())
            {
                QPixmap picture(popup->size() * popup->devicePixelRatioF());
                picture.setDevicePixelRatio(popup->devicePixelRatioF());
                picture.fill(Theme::Back);
                popup->render(&picture);
                picture.save(shots + "/" + name + ".png");
            }
        }

        void ClosePopup()
        {
            if (QWidget* popup = QApplication::activePopupWidget()) popup->close();
            QTest::qWait(20);
        }
    };

    void CheckEmbedding(Driver& d)
    {
        const Json state = d.Ask("state");
        const QSize wanted = d.view->size() * d.view->devicePixelRatioF();
        Check(state["screen"][0].get<int>() == wanted.width() && state["screen"][1].get<int>() == wanted.height(), "picture_fills_view",
            QString("%1 x %2 in a view of %3 x %4").arg(state["screen"][0].get<int>()).arg(state["screen"][1].get<int>()).arg(wanted.width()).arg(wanted.height()));

        d.window.resize(1300, 800);
        QTest::qWait(700);
        const Json small = d.Ask("state");
        d.window.resize(1920, 1080);
        QTest::qWait(700);
        const QSize now = d.view->size();
        Check(small["screen"][0].get<int>() == 1300 - 52 - 321, "picture_follows_window",
            QString("%1 wide in a window of 1300; the view is %2 x %3 in one of 1920 x 1080").arg(small["screen"][0].get<int>()).arg(now.width()).arg(now.height()));

#ifdef Q_OS_WIN
        // The game's picture is really seen in the window: it is not one flat colour.
        const QImage seen = d.Capture();
        const QRect inside(d.view->mapTo(&d.window, QPoint(0, 0)), d.view->size());
        QSet<QRgb> colours;
        for (int y = inside.top() + 5; y < inside.bottom(); y += 23)
            for (int x = inside.left() + 5; x < inside.right(); x += 23) colours.insert(seen.pixel(x, y));
        Check(colours.size() > 60, "picture_is_seen", QString("%1 different colours in the view").arg(colours.size()));

        // The mouse goes through the game's window to the view.
        HWND view = reinterpret_cast<HWND>(d.view->winId());
        HWND child = GetWindow(view, GW_CHILD);
        const HWND under = ChildWindowFromPointEx(view, POINT{ 200, 200 }, CWP_SKIPDISABLED | CWP_SKIPINVISIBLE);
        Check(child && IsWindowVisible(child) && !IsWindowEnabled(child) && under == view, "mouse_stays_here",
            QString("the game's window is %1, %2; the mouse over it is over %3").arg(child ? "in the view" : "missing", IsWindowVisible(child) ? "shown" : "hidden", under == view ? "the view" : "the game"));
#endif
    }

    void CheckEditing(Driver& d, const QString& meta, const QByteArray& original)
    {
        const Json before = d.work.File().Root();

        d.Click(d.view, d.PartAt("neck_01"));
        d.Settle();
        Check(d.work.Selected() == "neck_01", "click_selects", "a click on the neck selects '" + d.work.Selected() + "'");

        d.Click(d.view, QPoint(30, 30));
        d.Settle();
        Check(d.work.Selected().isEmpty(), "click_on_nothing", "selected after it: '" + d.work.Selected() + "'");
        d.Shot("nothing_selected");

        d.work.Select("upperarm_l");
        d.Settle();
        const double weighed = d.Mass("upperarm_l");
        d.Type(d.Field("Weight"), "4");
        d.Settle();
        Check(d.Mass("upperarm_l") == 4 && d.Mass("upperarm_r") == 4 && d.work.File().IsChanged(), "type_weight",
            QString("4 typed: left %1 kg, right %2 kg").arg(d.Mass("upperarm_l")).arg(d.Mass("upperarm_r")));
        d.Key(QKeySequence::Undo);
        d.Settle();
        const bool back = d.work.File().Root() == before;
        const double shown = Number(d.Ask("change", { { "part", "upperarm_l" }, { "set", Json::object() } })["hitboxes"][4], "mass");
        Check(back && !d.work.File().IsChanged() && qAbs(shown - weighed) < 0.01, "undo", QString("the file is as before: %1, the preview has %2 kg").arg(back ? "yes" : "no").arg(shown));

        NumberField* weight = d.Field("Weight");
        d.Drag(weight, QPoint(40, 15), QPoint(100, 15), Qt::LeftButton, 30);
        d.Settle();
        const double scrubbed = d.Mass("upperarm_l");
        d.Key(QKeySequence::Undo);
        d.Settle();
        Check(qAbs(scrubbed - weighed - 6) < 0.01 && d.work.File().Root() == before, "drag_number", QString("%1 kg dragged by 60 pixels: %2 kg, back with one undo: %3").arg(weighed).arg(scrubbed).arg(d.work.File().Root() == before ? "yes" : "no"));

        // A handle in the picture.
        d.work.Select("calf_l");
        d.work.SetTool("size");
        d.Settle();
        const Json size = (*d.work.File().Part("calf_l"))["size"];
        QString handle;
        QPoint at;
        const Json state = d.Ask("state");
        for (const Json& found : state["handles"])
        {
            const QPoint point = d.Point(found["screen"]);
            const Json under = d.Ask("pick", { { "screen", { point.x(), point.y() } } });
            if (Text(under, "handle") == Text(found, "name")) { handle = Text(found, "name"); at = point; break; }
        }
        const QPoint middle = d.PartAt("calf_l");
        const QPointF way = QPointF(at - middle) / qMax(1.0, std::hypot(at.x() - middle.x(), at.y() - middle.y()));
        d.Drag(d.view, at, at + (way * 40).toPoint());
        d.Settle();
        const Json grown = (*d.work.File().Part("calf_l"))["size"], other = (*d.work.File().Part("calf_r"))["size"];
        const auto sum = [](const Json& v) { return Number(v, "x") + Number(v, "y") + Number(v, "z"); };
        Check(sum(grown) > sum(size) + 0.01 && qAbs(sum(grown) - sum(other)) < 0.001, "drag_handle",
            QString("handle '%1': the sides add up to %2 cm, %3 cm before; the other side %4 cm").arg(handle).arg(sum(grown) * 100, 0, 'f', 1).arg(sum(size) * 100, 0, 'f', 1).arg(sum(other) * 100, 0, 'f', 1));
        d.Key(QKeySequence::Undo);
        d.Settle();
        Check(d.work.File().Root() == before, "undo_handle", "one undo takes the whole drag back");

        d.Key(Qt::Key_M);
        d.work.Select("upperarm_l");
        d.Settle();
        d.Type(d.Field("Damage"), "2,5");
        d.Settle();
        const double left = Number(*d.work.File().Part("upperarm_l"), "damageMultiplier"), right = Number(*d.work.File().Part("upperarm_r"), "damageMultiplier");
        Check(left == 2.5 && right == 1, "one_side", QString("without the mirror: left %1, right %2").arg(left).arg(right));
        d.Key(Qt::Key_M);

        // The limits.
        const auto beyond = [&] {
            for (const Workspace::Mistake& mistake : d.work.Mistakes())
                if (mistake.part == "upperarm_l" && mistake.kind == "clip beyond limit") return true;
            return false;
        };
        const bool wrong = beyond();
        d.work.SetTool("limits");
        QTest::mouseClick(d.Button("Fit to clips"), Qt::LeftButton);
        d.Settle();
        Check(wrong && !beyond(), "fit_to_clips", QString("beyond its limits before: %1, after: %2").arg(wrong ? "yes" : "no", beyond() ? "yes" : "no"));

        // Saving writes only what changed; everything undone and saved gives the same bytes.
        d.Key(QKeySequence::Save);
        const QByteArray saved = ReadAll(meta);
        const Json reread = Json::parse(saved.constBegin(), saved.constEnd(), nullptr, false);
        Check(!d.work.File().IsChanged() && reread == d.work.File().Root() && saved != original && saved.contains("\r\n") == original.contains("\r\n"), "save",
            QString("%1 bytes, %2 before; not marked as changed any more").arg(saved.size()).arg(original.size()));
        while (d.work.File().CanUndo()) { d.Key(QKeySequence::Undo); QTest::qWait(10); }
        d.Settle();
        d.Key(QKeySequence::Save);
        Check(ReadAll(meta) == original, "same_bytes", "everything undone and saved: the file is byte for byte the one it was");
    }

    void CheckCamera(Driver& d)
    {
        const Json before = d.Ask("camera");
        d.Drag(d.view, QPoint(300, 300), QPoint(500, 340), Qt::RightButton);
        d.Settle();
        const Json turned = d.Ask("camera");
        d.Drag(d.view, QPoint(300, 300), QPoint(300, 400), Qt::MiddleButton);
        d.Settle();
        const Json moved = d.Ask("camera");
        QWheelEvent wheel(QPointF(400, 400), d.view->mapToGlobal(QPointF(400, 400)), QPoint(), QPoint(0, 240), Qt::NoButton, {}, Qt::NoScrollPhase, false);
        QApplication::sendEvent(d.view, &wheel);
        d.Settle();
        const Json closer = d.Ask("camera");
        const auto distance = [](const Json& c) {
            double sum = 0;
            for (int i = 0; i < 3; ++i) sum += std::pow(c["position"][i].get<double>() - c["target"][i].get<double>(), 2);
            return std::sqrt(sum);
        };
        const double height = d.view->height() * d.view->devicePixelRatioF();
        const auto yaw = [](const Json& c) { return std::atan2(c["position"][0].get<double>() - c["target"][0].get<double>(), c["position"][2].get<double>() - c["target"][2].get<double>()); };
        const double wanted = 200 * d.view->devicePixelRatioF() * 3.14159265 * 1.4 / height, got = std::remainder(yaw(before) - yaw(turned), 6.2831853);
        Check(turned["target"] == before["target"] && qAbs(got - wanted) < 0.02, "right_drag_turns", QString("turned by %1 degrees, %2 wanted").arg(got * 57.3, 0, 'f', 1).arg(wanted * 57.3, 0, 'f', 1));
        Check(moved["target"] != turned["target"] && qAbs(distance(moved) - distance(turned)) < 0.001, "middle_drag_moves", "the target moves, the distance stays");
        Check(distance(closer) < distance(moved) * 0.8, "wheel", QString("%1 m -> %2 m").arg(distance(moved), 0, 'f', 2).arg(distance(closer), 0, 'f', 2));
        d.work.Select(QString());
        d.Key(Qt::Key_F);
        d.Settle();
    }

    void CheckTesting(Driver& d)
    {
        d.work.SetClip("pistol_aim");
        d.Settle();
        d.work.SetMode("following");
        d.work.SetTool("shoot");
        QTest::qWait(400);
        const QPoint chest = d.PartAt("spine_02");
        d.Click(d.view, chest);
        d.Settle();
        const Json hit = d.work.LastHit();
        Check(hit.is_object() && Text(hit, "part") == d.work.Selected() && hit.value("moved", false), "shoot",
            QString("%1 for %2 damage, %3 Ns, selected '%4'").arg(Text(hit, "part")).arg(Number(hit, "damage")).arg(Number(hit, "impulse")).arg(d.work.Selected()));

        // Something is changed while it runs, and compared.
        d.work.Select("spine_02");
        d.Settle();
        auto* when = [&]() -> Segment* { for (Segment* s : d.window.findChildren<Segment*>()) if (s->isVisible() && s->sizeHint().height() == 30) return s; return nullptr; }();
        const bool hiddenFirst = when == nullptr;
        const double was = d.Mass("spine_02");
        d.Type(d.Field("Weight"), "8");
        d.Settle();
        for (Segment* s : d.window.findChildren<Segment*>()) if (s->isVisible() && s->sizeHint().height() == 30) when = s;
        const auto weight = [&] { const Json answer = d.Ask("change", { { "set", Json::object() }, { "part", "spine_02" } }); for (const Json& p : answer["hitboxes"]) if (Text(p, "boneName") == "spine_02") return Number(p, "mass"); return 0.0; };
        const double now = weight();
        if (when) QTest::mouseClick(when, Qt::LeftButton, {}, QPoint(20, 15));
        d.Settle();
        const double before = weight();
        const double shown = d.Field("Weight")->Value();
        if (when) QTest::mouseClick(when, Qt::LeftButton, {}, QPoint(when->width() - 15, 15));
        d.Settle();
        Check(hiddenFirst && when && now == 8 && before == was && shown == was && weight() == 8, "before_and_now",
            QString("the choice shows once something changed: %1; now %2 kg, before %3 kg, again %4 kg; the field showed %5 of %6").arg(hiddenFirst && when ? "yes" : "no").arg(now).arg(before).arg(weight()).arg(shown).arg(was));

        d.work.SetRepeats(true);
        QTest::qWait(500);
        d.Shot("body_test");
        // Each time the character stands in the clip again: seen by the head going up at once.
        int stoodUp = 0;
        double last = 0;
        for (int i = 0; i < 60; ++i)
        {
            const Json state = d.Ask("state");
            for (const Json& part : state["parts"])
                if (Text(part, "bone") == "neck_01")
                {
                    const Json& at = part["position"];
                    if (!at.is_array() || at.size() < 2 || !at[1].is_number()) { Check(false, "neck", QString::fromStdString(state.dump()).left(1500)); continue; }
                    const double height = at[1].get<double>();
                    if (last > 0 && height > last + 0.15) ++stoodUp;
                    last = height;
                }
            QTest::qWait(100);
        }
        Check(stoodUp >= 1, "repeat", QString("the hit was done again %1 times in about 6 s").arg(stoodUp));
        d.work.SetRepeats(false);

        // The arrow of a changed value brings it back.
        NumberField* field = d.Field("Weight");
        QTest::mouseClick(field, Qt::LeftButton, {}, QPoint(field->width() - 15, 15));
        d.Settle();
        Check(d.Mass("spine_02") == was && !d.work.ChangedInTest(), "reset_value", QString("%1 kg again").arg(d.Mass("spine_02")));

        const double before2 = Number(d.Ask("now"), "simulated");
        d.Key(Qt::Key_Period);
        d.Settle();
        const double paused = Number(d.Ask("now"), "simulated");
        d.Key(Qt::Key_Period);
        d.Settle();
        const double stepped = Number(d.Ask("now"), "simulated");
        Check(!d.work.IsPlaying() && paused > before2 && qAbs(stepped - paused - 1.0 / 60) < 0.001, "one_frame", QString("%1 s further while paused").arg(stepped - paused, 0, 'f', 4));
        d.Key(Qt::Key_Space);

        QTest::qWait(1500);
        d.Key(Qt::Key_Q);
        double farthest = 0;
        const Json state = d.Ask("state");
        for (const Json& part : state["parts"]) farthest = qMax(farthest, Number(part, "distance"));
        Check(farthest < 0.05, "start_over", QString("the farthest part is %1 cm from the clip").arg(farthest * 100, 0, 'f', 1));

        // A part is held and pulled.
        d.work.SetMode("limp");
        d.work.SetTool("grab");
        QTest::qWait(200);
        const QPoint head = d.PartAt("neck_01");
        QTest::mousePress(d.view, Qt::LeftButton, {}, head);
        QTest::qWait(100);
        const QString held = Text(d.Ask("state"), "held");
        QTest::mouseRelease(d.view, Qt::LeftButton, {}, head);
        d.Settle();
        Check(!held.isEmpty() && Text(d.Ask("state"), "held").isEmpty(), "grab", "held '" + held + "', nothing after letting go");

        d.work.SetMode("animation");
        d.Settle();
        Check(Text(d.Ask("state"), "mode") == "animation" && !d.work.IsPlaying(), "test_ends", "back in the animation, paused as it was");
    }

    void CheckPreviewComesBack(Driver& d, const QString& exe)
    {
#ifdef Q_OS_WIN
        d.work.SetClip("run");
        d.work.SetTime(0.3);
        d.work.Select("thigh_l");
        d.Settle();
        d.Type(d.Field("Weight"), "7");
        d.Settle();
        const Json camera = d.Ask("camera");
        const qint64 old = d.work.Preview()->Id();
        if (HANDLE process = OpenProcess(PROCESS_TERMINATE, FALSE, DWORD(old))) { TerminateProcess(process, 9); CloseHandle(process); }   // our own preview
        QTest::qWait(200);
        const bool back = QTest::qWaitFor([&] { return d.work.Preview() && d.work.IsShown() && d.work.Preview()->Id() != old; }, 30000);
        d.Settle();
        Json state = d.Ask("state");
        Check(back && Text(state, "clip") == "run" && qAbs(Number(state, "time") - 0.3) < 0.02 && Text(state, "selected") == "thigh_l" && d.Mass("thigh_l") == 7 && d.view->IsAttached(), "after_a_crash",
            QString("clip %1 at %2 s, '%3' selected, its change is there").arg(Text(state, "clip")).arg(Number(state, "time")).arg(Text(state, "selected")));

        // A new build: the file gets a new time, as a linker gives it, and its own again afterwards.
        QFile file(exe);
        const QDateTime built = QFileInfo(exe).lastModified();
        const Json here = d.Ask("camera");
        const qint64 second = d.work.Preview()->Id();
        const auto stamp = [&](const QDateTime& time) { if (file.open(QIODevice::ReadWrite)) { file.setFileTime(time, QFileDevice::FileModificationTime); file.close(); } };
        stamp(built.addSecs(2));
        const bool swapped = QTest::qWaitFor([&] { return d.work.Preview() && d.work.Preview()->Id() != second; }, 30000);
        stamp(built);
        d.Settle();
        state = d.Ask("state");
        Check(swapped && Text(state, "clip") == "run" && Text(state, "selected") == "thigh_l" && d.Ask("camera")["position"] == here["position"], "after_a_build",
            QString("the new one took over: %1; clip %2, '%3' selected, same camera").arg(swapped ? "yes" : "no").arg(Text(state, "clip"), Text(state, "selected")));
        QTest::qWait(3500);   // the time was set back: an older build does not take over
        d.Key(QKeySequence::Undo);
        d.Settle();
#else
        Q_UNUSED(d); Q_UNUSED(exe);
#endif
    }

    // Other models take the place of the one before, in the preview that runs.
    void CheckOtherModels(Driver& d, const QString& folder)
    {
        const qint64 process = d.work.Preview()->Id();
        for (const QString& name : { "enemies/dog/dog.glb", "enemies/zombie/zombie.glb", "npc/guard.glb" })
        {
            const QString path = folder + "/GameData/models/" + name;
            if (!QFile::exists(path)) continue;
            QString error;
            const bool opened = d.work.Open(path, &error) && QTest::qWaitFor([&] { return d.work.IsShown() || !d.work.Trouble().isEmpty(); }, 20000);
            d.Settle();
            Check(opened && d.work.IsShown() && !d.work.PartNames().isEmpty() && !d.work.File().IsChanged() && d.work.Preview()->Id() == process, "open_another",
                QString("%1: %2 parts, %3 clips, %4 mistakes %5").arg(d.work.Name()).arg(d.work.PartNames().size()).arg(d.work.Clips().size()).arg(d.work.Mistakes().size()).arg(d.work.Trouble() + error));
            d.Shot(d.work.Name());
        }

        // One without a .skmm: its body is built with one button.
        const QString bare = folder + QString("/GameData/models/npc/anim_studio_bare_%1.glb").arg(QCoreApplication::applicationPid());
        QFile::copy(folder + "/GameData/models/npc/base.glb", bare);
        QString error;
        d.work.Open(bare, &error);
        (void)QTest::qWaitFor([&] { return d.work.IsShown() || !d.work.Trouble().isEmpty(); }, 20000);
        d.Settle();
        const int before = d.work.PartNames().size();
        if (QAbstractButton* build = d.Button("Build from model")) QTest::mouseClick(build, Qt::LeftButton);
        d.Settle();
        Check(before == 0 && d.work.PartNames().size() > 5 && !QFile::exists(bare + ".skmm"), "build_a_body",
            QString("%1: %2 parts before, %3 after, %4 kg; nothing is written before saving %5").arg(d.work.Name()).arg(before).arg(d.work.PartNames().size()).arg(d.work.TotalWeight()).arg(d.work.Trouble()));
        d.Shot("built");
        QFile::remove(bare);
    }

    using Kind = ClipEdit::Kind;

    // Clips mode with its timeline, as the user reaches them.
    struct ClipDriver
    {
        Driver& d;
        Timeline* line = d.window.findChild<Timeline*>();
        ClipEdit& clip = d.window.findChild<ClipsScreen*>()->Clip();

        Json Item(Kind kind, int index, int curve = -1) const
        {
            const Json data = clip.Data();
            const Json* item = ClipEdit::Find(data, { kind, index, curve });
            return item ? *item : Json::object();
        }
        int Count(Kind kind) const { return int(ClipEdit::List(clip.Data(), kind).size()); }
        QPoint Middle(Kind kind, int index, int curve = -1) const { return line->RectOf({ kind, index, curve }).center().toPoint(); }
        QPoint At(double time, int y) const { return QPoint(qRound(line->XOf(time)), y); }

        void DoubleClick(QPoint at)
        {
            QTest::mousePress(line, Qt::LeftButton, {}, at);
            QTest::mouseRelease(line, Qt::LeftButton, {}, at);
            QMouseEvent twice(QEvent::MouseButtonDblClick, at, line->mapToGlobal(at), Qt::LeftButton, Qt::LeftButton, {});
            QApplication::sendEvent(line, &twice);
            QMouseEvent up(QEvent::MouseButtonRelease, at, line->mapToGlobal(at), Qt::LeftButton, Qt::NoButton, {});
            QApplication::sendEvent(line, &up);
            QTest::qWait(30);
        }

        // Types into the list that asks for a name.
        bool Name(const QString& name)
        {
            QWidget* popup = QApplication::activePopupWidget();
            auto* edit = popup ? popup->findChild<QLineEdit*>() : nullptr;
            if (!edit) { d.ClosePopup(); return false; }
            QTest::keyClicks(edit, name);
            QTest::keyClick(edit, Qt::Key_Return);
            QTest::qWait(40);
            return true;
        }

        void Show(const QString& name)
        {
            auto* list = d.window.findChild<ClipsScreen*>()->findChild<QListWidget*>();
            for (int i = 0; i < list->count(); ++i)
                if (list->item(i)->text() == name)
                {
                    list->scrollToItem(list->item(i));
                    d.Click(list->viewport(), list->visualItemRect(list->item(i)).center());
                }
            d.Settle();
        }

        void Undo() { d.Key(QKeySequence::Undo); QTest::qWait(20); }
    };

    void CheckClips(Driver& d, const QString& meta, const QByteArray& original)
    {
        d.work.Select("upperarm_l");
        const Json before = d.work.File().Root();
        d.Key(Qt::CTRL | Qt::Key_1);
        QTest::qWait(700);
        d.Settle();
        ClipDriver c{ d };

        const Json state = d.Ask("state");
        const QSize wanted = d.view->size() * d.view->devicePixelRatioF();
        const QImage seen = d.Capture();
        const QRect inside(d.view->mapTo(&d.window, QPoint(0, 0)), d.view->size());
        QSet<QRgb> colours;
        for (int y = inside.top() + 5; y < inside.bottom(); y += 23)
            for (int x = inside.left() + 5; x < inside.right(); x += 23) colours.insert(seen.pixel(x, y));
        Check(state["screen"][0].get<int>() == wanted.width() && state["screen"][1].get<int>() == wanted.height() && colours.size() > 60 && state["handles"].empty(), "picture_moves_over",
            QString("the picture is in the Clips screen, %1 x %2, %3 colours, %4 handles of the body").arg(wanted.width()).arg(wanted.height()).arg(colours.size()).arg(state["handles"].size()));

        c.Show("sword_kick");
        Check(d.work.ClipName() == "sword_kick" && Text(d.Ask("now"), "clip") == "sword_kick", "pick_clip", "a click in the list plays " + Text(d.Ask("now"), "clip"));
        d.Drag(d.view, QPoint(300, 300), QPoint(420, 320));
        d.Settle();
        Check(d.Ask("camera")["position"] != state["camera"] && d.work.Selected() == "upperarm_l", "camera_only", "the left button turns the camera and selects nothing");

        // --- the feet that the preview found
        const int found = c.Count(Kind::Contact);
        Check(found > 0 && !c.clip.HasOwnContacts() && d.work.File().Root() == before, "contacts_found", QString("%1 contacts of %2, nothing written").arg(found).arg(c.clip.Feet().join(", ")));

        // --- an event: click, drag, one undo
        const double was = Number(c.Item(Kind::Event, 0), "time");
        d.Click(c.line, c.Middle(Kind::Event, 0));
        const bool selected = c.clip.One() && c.clip.One()->kind == Kind::Event && d.Button("attack_kick");
        const QPoint at = c.Middle(Kind::Event, 0);
        d.Drag(c.line, at, at + QPoint(qRound(c.line->XOf(0.2) - c.line->XOf(0.0)), 0));
        const double moved = Number(c.Item(Kind::Event, 0), "time");
        const bool marked = d.work.File().IsChanged();
        c.Undo();
        Check(selected && qAbs(moved - was - 0.2) < 0.006 && marked && d.work.File().Root() == before, "drag_event",
            QString("dragged from %1 to %2 s, one undo takes it back: %3").arg(was).arg(moved).arg(d.work.File().Root() == before ? "yes" : "no"));

        // --- the playhead, and that it holds what comes near
        d.Drag(c.line, c.At(0.1, 25), c.At(0.8, 25));
        d.Settle();
        const double shown = Number(d.Ask("now"), "time");
        d.Drag(c.line, at, QPoint(c.At(0.8, 0).x() + 4, at.y()));
        const double held = Number(c.Item(Kind::Event, 0), "time");
        c.Undo();
        Check(qAbs(shown - 0.8) < 0.001 && qAbs(held - d.work.Time()) < 0.0011, "scrub_and_snap", QString("the preview is at %1 s; an event let go 4 pixels beside it is at %2 s").arg(shown).arg(held));

        // --- a new one by double-click
        c.DoubleClick(c.At(0.42, at.y()));
        const bool asked = c.Name("swing");
        const Json made = c.Item(Kind::Event, 1);
        Check(asked && c.Count(Kind::Event) == 2 && Text(made, "eventName") == "swing" && qAbs(Number(made, "time") - 0.42) < 0.006, "add_event",
            QString("double-click and a name: %1 at %2 s").arg(Text(made, "eventName")).arg(Number(made, "time")));

        // --- its fields
        d.Type(d.Field("Time"), "0.45");
        auto* data = d.window.findChild<ClipPanel*>()->findChild<TextField*>();
        for (TextField* field : d.window.findChild<ClipPanel*>()->findChildren<TextField*>()) if (field->isVisible()) data = field;
        data->setText("left_hand");
        QTest::keyClick(data, Qt::Key_Return);
        Check(Number(c.Item(Kind::Event, 1), "time") == 0.45 && Text(c.Item(Kind::Event, 1), "userData1") == "left_hand", "event_fields",
            QString("time %1, data '%2'").arg(Number(c.Item(Kind::Event, 1), "time")).arg(Text(c.Item(Kind::Event, 1), "userData1")));

        // --- a range and its edges
        const int rangeRow = at.y() + 38;
        c.DoubleClick(c.At(0.54, rangeRow));
        c.Name("hit");
        QRectF bar = c.line->RectOf({ Kind::Range, 0 });
        d.Drag(c.line, QPoint(int(bar.right()) - 2, int(bar.center().y())), QPoint(c.At(0.9, 0).x() - 2, int(bar.center().y())));
        const double start = Number(c.Item(Kind::Range, 0), "start"), end = Number(c.Item(Kind::Range, 0), "end");
        bar = c.line->RectOf({ Kind::Range, 0 });
        d.Drag(c.line, QPoint(int(bar.left()) + 2, int(bar.center().y())), QPoint(c.At(1.5, 0).x(), int(bar.center().y())));
        const double pushed = Number(c.Item(Kind::Range, 0), "start");
        c.Undo();
        Check(qAbs(start - 0.54) < 0.006 && qAbs(end - 0.9) < 0.006 && pushed < end && Number(c.Item(Kind::Range, 0), "start") == start, "range_edges",
            QString("%1 to %2 s; its start dragged past its end stops at %3 s").arg(start).arg(end).arg(pushed));

        // --- a contact corrected by hand is kept, and found again on request
        const QRectF foot = c.line->RectOf({ Kind::Contact, 0 });
        const Json firstContacts = c.clip.Data()["contacts"];
        d.Drag(c.line, QPoint(int(foot.center().x()), int(foot.center().y())), QPoint(int(foot.center().x()) + 60, int(foot.center().y())));
        d.Click(c.line, c.Middle(Kind::Contact, 0));
        d.Type(d.Field("End"), "0.3");
        const bool own = c.clip.HasOwnContacts();
        c.clip.FindContactsAgain();
        Check(own && !c.clip.HasOwnContacts() && c.clip.Data()["contacts"] == firstContacts, "contacts_by_hand", "a changed contact goes into the file; found again, it leaves it");

        // --- a curve
        c.line->AddCurve();
        c.Name("look_weight");
        const QPoint key = c.line->CurvePoint(0, 0.4, 1.0).toPoint();
        c.DoubleClick(key);
        c.DoubleClick(c.line->CurvePoint(0, 1.2, 0.5).toPoint());
        const Json curve = ClipEdit::Curves(c.clip.Data())[0];
        const double middle = ClipEdit::SampleCurve(curve, 0.2), quarter = ClipEdit::SampleCurve(curve, 0.1);
        Check(curve["keys"].size() == 3 && qAbs(middle - 0.5) < 0.01 && qAbs(quarter - 0.15625) < 0.01, "curve_keys",
            QString("%1 keys, smooth between them: %2 a quarter of the way, %3 half way").arg(curve["keys"].size()).arg(quarter).arg(middle));
        d.Shot("clip_curve");

        // The menu of a key.
        const QPoint first = c.Middle(Kind::Key, 0, 0);
        QTest::mousePress(c.line, Qt::RightButton, {}, first);
        QTest::mouseRelease(c.line, Qt::RightButton, {}, first);
        (void)QTest::qWaitFor([] { return QApplication::activePopupWidget() != nullptr; }, 2000);
        QTest::qWait(60);
        auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        QStringList actions;
        if (menu)
        {
            for (QAction* action : menu->actions()) if (!action->isSeparator()) actions.push_back(action->text().section('\t', 0, 0));
            d.ShotPopup("menu_key");
            menu->actions()[2]->trigger();
            menu->close();
        }
        const QString mode = Text(c.Item(Kind::Key, 0, 0), "mode");
        c.Undo();
        Check(mode == "step" && Text(c.Item(Kind::Key, 0, 0), "mode") == "smooth", "key_menu", actions.join(", ") + "; Step makes it '" + mode + "'");

        // Dragged past its neighbour a key changes places with it and stays selected.
        const QPoint last = c.Middle(Kind::Key, 2, 0);
        d.Drag(c.line, last, QPoint(c.At(0.2, 0).x(), last.y()));
        const auto one = c.clip.One();
        const bool sorted = one && one->index == 1 && qAbs(Number(c.Item(Kind::Key, 1, 0), "time") - 0.2) < 0.006 && qAbs(Number(c.Item(Kind::Key, 1, 0), "value") - 0.5) < 0.011;
        c.Undo();
        Check(sorted, "keys_in_order", QString("the last of three keys dragged between the others is number %1").arg(one ? one->index + 1 : 0));

        // --- several at once, copied into another clip
        const QRectF e0 = c.line->RectOf({ Kind::Event, 0 }), e1 = c.line->RectOf({ Kind::Event, 1 });
        d.Drag(c.line, QPoint(int(qMin(e0.left(), e1.left())) - 14, 50), QPoint(int(qMax(e0.right(), e1.right())) + 6, 80));
        const int framed = int(c.clip.Selected().size());
        const double apart = Number(c.Item(Kind::Event, 0), "time") - Number(c.Item(Kind::Event, 1), "time");
        d.Key(QKeySequence::Copy);
        c.Show("walk");
        d.work.SetTime(0.1);
        d.Key(QKeySequence::Paste);
        Check(framed == 2 && c.Count(Kind::Event) == 2 && qAbs(Number(c.Item(Kind::Event, 0), "time") - Number(c.Item(Kind::Event, 1), "time") - apart) < 0.0011, "copy_to_a_clip",
            QString("%1 in the frame, %2 in walk, %3 s apart as before").arg(framed).arg(c.Count(Kind::Event)).arg(apart));
        d.Key(Qt::Key_Delete);
        Check(c.Count(Kind::Event) == 0, "delete", "Del removes what is selected");
        Check(d.window.findChild<ClipPanel*>()->isVisible() && c.clip.FootSpeed() > 1.2 && c.clip.FootSpeed() < 1.8, "foot_speed", QString("the feet of walk go at %1 m/s").arg(c.clip.FootSpeed()));
        d.Shot("clip_walk");

        // --- a contact that goes over the end of the loop: two bars, one contact
        Json round = c.clip.Data();
        round["contacts"] = Json::array({ { { "foot", "foot_l" }, { "start", 0.9 }, { "end", 0.2 } } });
        d.work.SetClipData("walk", round);
        const QPoint tail = c.At(0.1, c.Middle(Kind::Contact, 0).y()), endOf = c.At(0.2, tail.y()) - QPoint(3, 0);
        d.Drag(c.line, tail, tail + QPoint(c.At(0.15, 0).x() - c.At(0.05, 0).x(), 0));
        const Json shifted = c.Item(Kind::Contact, 0);
        c.Undo();
        d.Drag(c.line, endOf, QPoint(c.At(0.4, 0).x() - 3, tail.y()));
        const Json longer = c.Item(Kind::Contact, 0);
        c.Undo();
        Check(qAbs(Number(shifted, "start") - 1.0) < 0.011 && qAbs(Number(shifted, "end") - 0.3) < 0.011 && Number(longer, "start") == 0.9 && qAbs(Number(longer, "end") - 0.4) < 0.011, "contact_over_the_end",
            QString("0.9 to 0.2 s moved by 0.1: %1 to %2; its end alone: %3 to %4").arg(Number(shifted, "start")).arg(Number(shifted, "end")).arg(Number(longer, "start")).arg(Number(longer, "end")));
        c.Undo();

        // --- playing once, and again and again
        c.Show("slide");
        d.Key(Qt::Key_L);
        d.Key(Qt::Key_Space);
        const bool stopped = QTest::qWaitFor([&] { return !d.work.IsPlaying(); }, 6000);
        const double stood = d.work.Time();
        d.Key(Qt::Key_L);
        d.Key(Qt::Key_Space);
        QTest::qWait(700);
        const bool goes = d.work.IsPlaying();
        d.Key(Qt::Key_Space);
        Check(stopped && qAbs(stood - d.work.Length()) < 0.01 && goes, "play_once", QString("without the loop it stops at %1 of %2 s; with it, it plays on").arg(stood).arg(d.work.Length()));

        // --- nearer
        c.Show("smoking");
        const double anchor = c.line->TimeAt(900);
        for (int i = 0; i < 12; ++i)
        {
            QWheelEvent wheel(QPointF(900, 60), c.line->mapToGlobal(QPointF(900, 60)), QPoint(), QPoint(0, 120), Qt::NoButton, {}, Qt::NoScrollPhase, false);
            QApplication::sendEvent(c.line, &wheel);
        }
        const double under = c.line->TimeAt(900), seconds = c.line->TimeAt(1900) - c.line->TimeAt(264);
        d.Shot("clip_near");
        QTest::qWait(700);
        d.Shot("clip_near2");
        d.Key(Qt::Key_A);
        Check(qAbs(under - anchor) < 0.01 && seconds < 4 && c.line->TimeAt(1864) > 25.9, "zoom", QString("%1 s stay under the mouse; %2 s are seen, then all %3 s again").arg(under).arg(seconds).arg(d.work.Length()));

        // --- the search in the list also knows the events
        auto* search = d.window.findChild<ClipsScreen*>()->findChild<QLineEdit*>();
        search->setText("attack_kick");
        const auto* list = d.window.findChild<ClipsScreen*>()->findChild<QListWidget*>();
        const QString hit = list->count() == 1 ? list->item(0)->text() : QString::number(list->count());
        search->clear();
        Check(hit == "sword_kick", "find_by_event", "'attack_kick' finds " + hit);

        // --- an event after the end is a mistake that leads to its clip
        c.Show("slide");
        c.clip.Add(Kind::Event, "late", 0.1);
        Json late = c.clip.Data();
        late["animationEvents"][0]["time"] = 0.9;
        const int fine = int(d.work.Mistakes().size());
        d.work.SetClipData("slide", late);
        const bool told = d.work.Mistakes().size() == fine + 1 && d.work.Mistakes().last().clip == "slide";
        Check(told, "event_after_the_end", told ? d.work.Mistakes().last().message : QString("no mistake is shown"));
        d.Shot("clip_mistake");

        // --- saved, the game reads it; undone and saved, the file is the same
        c.Show("sword_kick");
        d.Key(QKeySequence::Save);
        const QByteArray saved = ReadAll(meta);
        const Json root = Json::parse(saved.constBegin(), saved.constEnd(), nullptr, false);
        const Json applied = d.Ask("apply", { { "meta", root } });
        const Json* kept = d.work.File().Clip("sword_kick");
        Check(root == d.work.File().Root() && applied.value("ok", false) && kept && kept->contains("curves") && kept->contains("ranges") && !kept->contains("contacts"), "save", QString("%1 bytes; the preview takes it").arg(saved.size()));
        while (d.work.File().CanUndo()) d.Key(QKeySequence::Undo);
        d.Settle();
        d.Key(QKeySequence::Save);
        Check(ReadAll(meta) == original, "same_bytes", "everything undone and saved: the file is byte for byte the one it was");

        // --- back to the body
        d.Key(Qt::CTRL | Qt::Key_2);
        (void)QTest::qWaitFor([&] { return !d.Ask("state").value("handles", Json::array()).empty(); }, 5000);
        d.Settle();
        const Json body = d.Ask("state");
        Check(Text(body, "selected") == "upperarm_l" && !body["handles"].empty() && body["screen"][0].get<int>() == d.view->width(), "back_to_the_body",
            QString("%1 is selected again, with %2 handles").arg(Text(body, "selected")).arg(body["handles"].size()));
    }

    // The Clips screen as it was drawn.
    void ShowDrawnClips(Driver& d)
    {
        d.Key(Qt::CTRL | Qt::Key_1);
        d.Settle();
        ClipDriver c{ d };
        c.Show("sword_kick");
        const auto key = [](double time, double value, const char* mode) { return Json{ { "time", time }, { "value", value }, { "mode", mode } }; };
        const auto event = [](double time, const char* name) { return Json{ { "eventName", name }, { "time", time }, { "userData1", "" }, { "userData2", "" }, { "userData3", "" } }; };
        Json data = c.clip.Data();
        data.erase("contacts");
        data["animationEvents"] = Json::array({ event(0.42, "swing"), event(0.6, "attack_kick"), event(0.9, "footstep") });
        data["ranges"] = Json::array({ { { "name", "hit" }, { "start", 0.54 }, { "end", 0.69 } } });
        data["curves"] = Json::array({
            { { "name", "look_weight" }, { "keys", Json::array({ key(0, 1, "linear"), key(0.24, 1, "smooth"), key(0.44, 0, "linear"), key(0.84, 0, "smooth"), key(1.2, 1, "linear"), key(1.6, 1, "linear") }) } },
            { { "name", "camera_shake" }, { "keys", Json::array({ key(0.5, 0, "smooth"), key(0.6, 0.7, "smooth"), key(0.86, 0, "linear") }) } } });
        d.work.SetClipData("sword_kick", data);
        d.Click(c.line, QPoint(24, Timeline::RulerHeight + 132 + 90 + 20));   // folds the second curve
        d.work.SetTime(0.6);
        c.clip.Select({ { Kind::Event, 1 } });
        d.Ask("frame", { { "part", "" }, { "yaw", 40 }, { "pitch", 8 } });
        d.Settle();
        d.Shot("clips");

        c.clip.Select({ { Kind::Key, 4, 0 } });
        d.Shot("clips_key");
        c.clip.Select({ { Kind::Range, 0 } });
        d.Shot("clips_range");
        c.clip.Select({});
        c.line->AddAt(Kind::Event, 0.3);
        QTest::qWait(80);
        d.ShotPopup("list_names");
        d.ClosePopup();
        QTest::mouseClick(d.Button("Search"), Qt::LeftButton);
        QTest::qWait(80);
        d.ShotPopup("list_clip_search");
        d.ClosePopup();
        d.Shot("clips_nothing");
        d.window.resize(1300, 760);
        QTest::qWait(500);
        d.Shot("clips_small");
        // At once again: if this one is whole, only the first look at a window beside the screen is old.
        d.Capture();
        d.Shot("clips_small2");
        d.window.resize(1920, 1080);
        QTest::qWait(300);
        d.Ask("frame", { { "part", "" } });
        while (d.work.File().CanUndo()) d.Key(QKeySequence::Undo);
        d.Key(Qt::CTRL | Qt::Key_2);
        d.Settle();
    }

    // The two screens that were drawn first, set up the same.
    void ShowDrawnScreens(Driver& d)
    {
        d.work.SetClip("pistol_aim");
        d.work.SetTime(0.2);
        d.work.Select("upperarm_l");
        d.work.SetTool("limits");
        d.Ask("frame", { { "part", "upperarm_l" }, { "yaw", 40 }, { "pitch", 14 } });
        d.Settle();
        d.Shot("body_edit");
        d.work.SetTool("size");
        d.Key(Qt::Key_F);
        d.Settle();
        d.Shot("body_size");
        QTest::mouseClick(d.Button("Advanced"), Qt::LeftButton);
        d.Settle();
        d.Shot("body_advanced");
        QTest::mouseClick(d.Button("Advanced"), Qt::LeftButton);

        const auto popup = [&](QAbstractButton* button, const QString& name) {
            if (!button) { Check(false, "button", name + " was not found"); return; }
            QTest::mouseClick(button, Qt::LeftButton);
            QTest::qWait(80);
            Check(QApplication::activePopupWidget() != nullptr, "list_opens", name);
            d.ShotPopup(name);
            d.ClosePopup();
        };
        popup(d.Button("pistol_aim"), "list_clips");
        popup(d.Button("Mistakes"), "list_mistakes");
        popup(d.Button("Search"), "list_search");
        popup(d.Button("Ball"), "list_joint");
        popup(d.Button(d.work.Name()), "list_files");
        popup(d.Button("Flat"), "list_places");
    }
}

    // The Graph screen with the guard's own graph, on a copy of its files.
    struct GraphDriver
    {
        Driver& d;
        GraphEdit& graph;
        GraphCanvas* canvas;

        void Settle() { d.Ask("graphNow"); QTest::qWait(140); d.Ask("graphNow"); QTest::qWait(60); }
        void Click(QPoint at, Qt::KeyboardModifiers keys = {}) { d.Move(canvas, at, Qt::NoButton); QTest::mouseClick(canvas, Qt::LeftButton, keys, at); QTest::qWait(20); }
        void Open(QPoint at) { QTest::mouseDClick(canvas, Qt::LeftButton, {}, at); QTest::qWait(60); }
        void Drag(QPoint from, QPoint to) { d.Drag(canvas, from, to); QTest::qWait(30); }

        // What the panel shows for one value.
        template<class Widget> Widget* InPanel(const QString& row)
        {
            for (QLabel* label : d.window.GraphPage()->findChildren<QLabel*>())
            {
                if (label->text() != row || !label->isVisible()) continue;
                const int y = label->mapTo(&d.window, QPoint(0, label->height() / 2)).y();
                for (Widget* found : d.window.GraphPage()->findChildren<Widget*>())
                {
                    if (!found->isVisible() || found->mapTo(&d.window, QPoint(0, 0)).x() < label->mapTo(&d.window, QPoint(0, 0)).x()) continue;
                    const int top = found->mapTo(&d.window, QPoint(0, 0)).y();
                    if (top <= y && top + found->height() >= y) return found;
                }
            }
            return nullptr;
        }

        // A row of a short list, which has no search line.
        QStringList Rows() const
        {
            QStringList rows;
            if (QWidget* popup = QApplication::activePopupWidget())
                if (auto* list = popup->findChild<QListWidget*>()) for (int i = 0; i < list->count(); ++i) rows.push_back(list->item(i)->text());
            return rows;
        }

        void ClickRow(const QString& text)
        {
            QWidget* popup = QApplication::activePopupWidget();
            auto* list = popup ? popup->findChild<QListWidget*>() : nullptr;
            const int row = int(Rows().indexOf(text));
            if (!list || row < 0) { Check(false, "list", "no list with '" + text + "' is open"); return; }
            QTest::mouseClick(list->viewport(), Qt::LeftButton, {}, list->visualItemRect(list->item(row)).center());
            QTest::qWait(60);
        }

        void Take(const QString& typed)
        {
            QWidget* popup = QApplication::activePopupWidget();
            QLineEdit* search = popup ? popup->findChild<QLineEdit*>() : nullptr;
            if (!search) { Check(false, "list", "no list with a search line is open for '" + typed + "'"); return; }
            QTest::keyClicks(search, typed);
            QTest::qWait(20);
            QTest::keyClick(search, Qt::Key_Return);
            QTest::qWait(60);
        }

        Json Now() { return d.Ask("graphNow"); }
        const Json& Value(const QString& node, const QString& path) { static const Json none; const Json* at = graph.NodeAt(graph.Shown(), node); at = at ? GraphEdit::At(*at, path) : nullptr; return at ? *at : none; }
    };

    // Writes down every window that opens and is no list: a part of a panel that is shown before it has a parent.
    class StrayWindows : public QObject
    {
    public:
        QStringList seen;
        StrayWindows() { qApp->installEventFilter(this); }

    protected:
        bool eventFilter(QObject* object, QEvent* event) override
        {
            const auto* widget = event->type() == QEvent::Show ? qobject_cast<QWidget*>(object) : nullptr;
            if (widget && widget->isWindow() && (widget->windowFlags() & Qt::WindowType_Mask) == Qt::Window) seen.push_back(widget->metaObject()->className());
            return false;
        }
    };

    using Part = GraphEdit::Item::Kind;

    // Variables belong to the graph: made, named, read by nodes and expressions, and set by their name.
    void CheckVariables(GraphDriver& g)
    {
        GraphEdit& graph = g.graph;
        const Json before = graph.Root();
        const auto yaw = [&] { g.Settle(); const Json* now = graph.Now("n_gaze"); return now ? Number((*now)["values"], "yaw") : -1; };

        const QString made = graph.AddVariable("float");
        g.Settle();
        g.d.Shot("graph_variable");
        const bool known = graph.Variable(made) && graph.IsSelected({ Part::Variable, made }) && graph.Mistakes().isEmpty();
        graph.Set(graph.Shown(), { { Part::Node, "n_gaze" } }, "yaw", (made + " * 2").toStdString());
        graph.SetVariable(made, 10.0);
        const double first = yaw();
        graph.RenameVariable(made, "lean");
        const double second = yaw();
        const std::string typed = Text(g.Value("n_gaze", "yaw")).toStdString();
        Check(known && first == 20 && second == 20 && typed == "lean * 2" && graph.Mistakes().isEmpty(), "graph_variable", QString("a new one set to 10 gives %1; named lean the node reads '%2' and gives %3").arg(first).arg(QString::fromStdString(typed)).arg(second));

        const Json used = graph.Root();
        graph.RemoveVariable("lean");
        const bool kept = graph.Root() == used;
        graph.RenameVariable("lean", "speed");
        const bool other = graph.Root() == used;
        graph.RenameVariable("lean", "a b");
        Check(kept && other && graph.Root() == used, "graph_variable_refused", QString("deleted while it is read: %1, a name that is taken: %2, no name at all: %3").arg(kept ? "no" : "yes", other ? "no" : "yes", graph.Root() == used ? "no" : "yes"));

        // The entries of an enum, renamed where they are used too.
        const Json* weapon = graph.Variable("weapon");
        const int at = weapon ? int(std::find((*weapon)["entries"].begin(), (*weapon)["entries"].end(), Json("Ready")) - (*weapon)["entries"].begin()) : -1;
        graph.Select({ { Part::Variable, "weapon" } });
        g.Settle();
        g.d.Shot("graph_enum");
        graph.RenameEntry("weapon", at, "Low");
        g.Settle();
        const std::string file = graph.Root().dump();
        Check(at >= 0 && file.find("\"Low\"") != std::string::npos && file.find("\"Ready\"") == std::string::npos && graph.Mistakes().isEmpty(), "graph_entries", QString("Ready is named Low, also in the blend by enum; %1 mistakes").arg(graph.Mistakes().size()));

        graph.Set(graph.Shown(), { { Part::Node, "n_gaze" } }, "yaw", "lean *");
        g.Settle();
        while (graph.CanUndo()) graph.Undo();
        g.Settle();
        Check(graph.Root() == before && graph.Mistakes().isEmpty(), "graph_variable_undo", graph.Root() == before ? "all of it is undone" : "something is left");
    }

    // The axes of a blend space are whatever they are called, one or two of them.
    void CheckAxes(GraphDriver& g)
    {
        GraphEdit& graph = g.graph;
        const Json before = *graph.SpaceAt("walk_run");
        const GraphEdit::View view = graph.Shown();
        const QList<GraphEdit::Item> itself{ { Part::Output } };
        graph.Select({});
        int steps = 0;
        const auto set = [&](const char* path, const Json& value) { graph.Set(view, itself, path, value); ++steps; };
        set("x.name", "Lean");
        set("x.unit", "deg");
        set("x.min", -45);
        set("x.max", 45);
        g.Settle();
        g.d.Shot("space_axes");
        GraphEdit::View around = view;
        around.space.clear();
        const Json* node = graph.NodeAt(around, "n_walk");
        // The node also plays sword_move, where it is still called Right.
        const QString called = node ? graph.AxisOf(*node, "x") : QString();
        const bool named = called == "Right / Lean" && graph.AxisOf(*node, "y") == "Forward";
        graph.Show(around);
        graph.Select({ { Part::Node, "n_walk" } });
        g.Settle();
        g.d.Shot("space_node");
        const bool shown = g.InPanel<ExpressionLine>("Right / Lean") != nullptr;

        // Without the vertical one it is a strip, and the node has no input for it.
        graph.Show(view);
        g.canvas->ShowAll();
        set("y", Json());
        set("points", { { { "clip", "sword_idle" }, { "at", { -45, 0 } } }, { { "clip", "idle" }, { "at", { 0, 0 } } }, { { "clip", "scared" }, { "at", { 45, 0 } } } });
        g.Settle();
        g.canvas->ShowAll();
        g.Click(g.canvas->PointOnField({ 22.5, 0 }));
        QTest::qWait(400);
        g.Settle();
        g.d.Shot("space_line");
        const double leaned = graph.ValueOf("moveRight").get<double>();
        const Json* known = graph.SpaceNow("walk_run");
        const bool strip = known && (*known)["lines"].size() == 2 && qAbs(leaned - 22.5) < 0.3;
        for (int i = 0; i < steps; ++i) graph.Undo();
        graph.Show(view);
        g.Settle();
        Check(named && shown && strip && *graph.SpaceAt("walk_run") == before, "space_axes", QString("the input is called '%1', in the panel: %4, a strip with one axis is played at %2, undone: %3").arg(called).arg(leaned).arg(*graph.SpaceAt("walk_run") == before ? "yes" : "no", shown ? "yes" : "no"));
        graph.SetVariable("moveRight", 0.0);
        graph.SetVariable("moveForward", 1.5);
    }

    // A box with a heading round nodes, which come along when it is moved.
    void CheckComments(GraphDriver& g)
    {
        GraphEdit& graph = g.graph;
        const Json before = graph.Root();
        graph.Select({ { Part::Node, "n_gaze" }, { Part::Node, "n_task" } });
        g.canvas->AddComment();
        QTest::qWait(30);
        QLineEdit* line = g.canvas->findChild<QLineEdit*>();
        if (line) { QTest::keyClicks(line, "Look and tasks"); QTest::keyClick(line, Qt::Key_Return); }
        g.Settle();
        const Json& comments = graph.Comments(graph.Shown());
        const QString id = comments.empty() ? QString() : Text(comments[0], "id");
        const bool typed = !id.isEmpty() && Text(comments[0], "text") == "Look and tasks" && !g.canvas->findChild<QLineEdit*>();
        const QRect rect = g.canvas->CommentRect(id);
        const bool round = rect.contains(g.canvas->PointOf("n_gaze")) && rect.contains(g.canvas->PointOf("n_task"));
        graph.Set(graph.Shown(), { { Part::Comment, id } }, "color", "green");
        g.Settle();
        g.d.Shot("graph_comment");
        Check(typed && round, "graph_comment", QString("typed: %1, round both nodes: %2").arg(typed ? "yes" : "no", round ? "yes" : "no"));

        const auto place = [&](const char* node) { const Json at = g.Value(node, "at"); return QPointF(at[0].get<double>(), at[1].get<double>()); };
        const QPointF gaze = place("n_gaze"), task = place("n_task"), layer = place("n_layer");
        g.Click(g.canvas->rect().bottomRight() - QPoint(12, 60));
        g.Drag(rect.topLeft() + QPoint(40, 11), rect.topLeft() + QPoint(40, 91));
        const QPointF by = place("n_gaze") - gaze;
        Check(by.y() > 40 && place("n_task") - task == by && place("n_layer") == layer, "graph_comment_moves", QString("its nodes went %1 down with it, the others stayed: %2").arg(by.y()).arg(place("n_layer") == layer ? "yes" : "no"));

        const QRect moved = g.canvas->CommentRect(id);
        const QPointF stays = place("n_gaze");
        g.Drag(moved.bottomRight() + QPoint(1, 1), moved.bottomRight() + QPoint(71, 61));
        const QRect larger = g.canvas->CommentRect(id);
        Check(larger.width() > moved.width() + 40 && larger.height() > moved.height() + 30 && larger.topLeft() == moved.topLeft() && place("n_gaze") == stays, "graph_comment_size", QString("from %1 x %2 to %3 x %4").arg(moved.width()).arg(moved.height()).arg(larger.width()).arg(larger.height()));

        const size_t nodes = graph.GraphAt(graph.Shown())->at("nodes").size();
        graph.Select({ { Part::Comment, id }, { Part::Node, "n_gaze" } });
        graph.Copy();
        graph.Paste(QPointF(0, 900));
        g.Settle();
        Check(graph.Comments(graph.Shown()).size() == 2 && graph.GraphAt(graph.Shown())->at("nodes").size() == nodes + 1 && graph.Mistakes().isEmpty(), "graph_comment_copy", QString("%1 comments and %2 more node after copy and paste").arg(graph.Comments(graph.Shown()).size()).arg(graph.GraphAt(graph.Shown())->at("nodes").size() - nodes));
        while (graph.CanUndo()) graph.Undo();
        g.Settle();
        Check(graph.Root() == before, "graph_comment_undo", graph.Root() == before ? "all of it is undone" : "something is left");
    }

    // Clips of another model.
    void CheckOtherClips(GraphDriver& g)
    {
        GraphEdit& graph = g.graph;
        const Json before = graph.Root();
        const QString mobster = "GameData/models/npc/mobster.glb";
        const auto others = [&] { int count = 0; for (const Json& clip : graph.Clips()) count += Text(clip, "from") == mobster; return count; };
        const bool offered = graph.ModelFiles().contains(mobster);
        graph.SetRoot("clipsFrom", Json::array({ mobster.toStdString() }));
        (void)QTest::qWaitFor([&] { return others() > 0; }, 8000);
        graph.Select({});
        g.Settle();
        QString clip;
        for (const Json& each : graph.Clips()) if (Text(each, "from") == mobster) { clip = Text(each, "name"); break; }
        g.canvas->AddClip(clip, g.canvas->Middle());
        g.Settle();
        const int mistakes = int(graph.Mistakes().size());
        graph.Select({});
        g.Settle();
        g.d.Shot("graph_other_clips");
        Check(offered && others() > 0 && mistakes == 0, "graph_other_clips", QString("%1 clips of the mobster, '%2' used with %3 mistakes").arg(others()).arg(clip).arg(mistakes));
        while (graph.CanUndo()) graph.Undo();
        g.Settle();

        Check(graph.Root() == before, "graph_other_clips_undone", "gone again with undo");
    }

    // The side buttons of the mouse go through the places that were open, over all screens.
    void CheckTravel(GraphDriver& g)
    {
        MainWindow& window = g.d.window;
        GraphEdit& graph = g.graph;
        Workspace& work = g.d.work;
        const auto press = [&](Qt::MouseButton button) { QTest::mouseClick(g.canvas->isVisible() ? static_cast<QWidget*>(g.canvas) : static_cast<QWidget*>(g.d.view), button); QTest::qWait(60); };
        const auto where = [&] {
            const QString screen = work.Shown() == Workspace::Screen::Clips ? "Clips " + work.ClipName() : work.Shown() == Workspace::Screen::Body ? "Body" : "Graph " + graph.Shown().Key();
            return screen;
        };
        graph.Show({});
        graph.Select({ { Part::Node, "n_gaze" } });
        QStringList went{ where() };
        graph.Show({ {}, { "n_move" }, {} });
        went << where();
        graph.Show({ "Arms", {}, {} });
        went << where();
        graph.Show({ {}, {}, {}, "sword_combo" });
        went << where();
        window.ShowScreen(Workspace::Screen::Clips);
        work.SetClip("walk");
        QTest::qWait(900);
        went << where();
        work.SetClip("run");
        QTest::qWait(900);
        went << where();
        window.ShowScreen(Workspace::Screen::Body);
        went << where();

        QStringList wrong;
        for (int i = int(went.size()) - 2; i >= 0; --i) { press(Qt::BackButton); if (where() != went[i]) wrong.push_back(QString("back to '%1', not '%2'").arg(where(), went[i])); }
        const bool selected = graph.IsSelected({ Part::Node, "n_gaze" });
        for (int i = 1; i < went.size(); ++i) { press(Qt::ForwardButton); if (where() != went[i]) wrong.push_back(QString("forward to '%1', not '%2'").arg(where(), went[i])); }
        Check(wrong.isEmpty() && selected, "travel", wrong.isEmpty() ? QString("%1 places back and forward, the node is selected again: %2").arg(went.size() - 1).arg(selected ? "yes" : "no") : wrong.join("; "));

        // A clip in the graph opens on the Clips screen, and Back returns to its node.
        window.ShowScreen(Workspace::Screen::Graph);
        graph.Show({ "Arms", {}, {} });
        g.Settle();
        g.canvas->ShowAll();
        g.Open(g.canvas->PointOf("n_aim"));
        const QString opened = where();
        press(Qt::BackButton);
        Check(opened == "Clips pistol_aim" && where() == "Graph Arms|||" && graph.IsSelected({ Part::Node, "n_aim" }), "open_clip", QString("a double click opens '%1', Back goes to '%2'").arg(opened, where()));
        graph.Show({});
        g.Settle();
        g.Open(g.canvas->rect().bottomRight() - QPoint(300, 60));
        Check(QApplication::activePopupWidget() != nullptr, "add_by_double_click", QApplication::activePopupWidget() ? "a double click on the paper opens the list of nodes" : "no list");
        g.d.ShotPopup("graph_add");
        g.d.ClosePopup();
        for (int i = 0; i < 20 && where() != went[1]; ++i) press(Qt::BackButton);

        // Another way from the middle: what was ahead is gone. A place that is gone is left out.
        const QString function = graph.AddFunction("Gone");
        graph.Show({ function, {}, {} });
        const QString gone = where();
        graph.Show({ {}, {}, "walk_run" });
        while (graph.CanUndo()) graph.Undo();
        // Undo goes to where the function was made, and that is the last place now.
        press(Qt::ForwardButton);
        const bool stays = where() == went[1];
        press(Qt::BackButton);
        const QString space = where();
        press(Qt::BackButton);
        const QString back = where();
        Check(stays && space == "Graph ||walk_run|" && back != gone && back == went[1], "travel_gone", QString("nothing ahead after another way: %1; back to '%2', then past the deleted function to '%3'").arg(stays ? "yes" : "no", space, back));
        window.ShowScreen(Workspace::Screen::Graph);
        graph.Show({});
        (void)QTest::qWaitFor([&] { return graph.IsRunning(); }, 5000);
        g.Settle();
    }

    // What reads a variable, and every node by its name from the search.
    void CheckPlaces(GraphDriver& g)
    {
        GraphEdit& graph = g.graph;
        QStringList speed;
        for (const GraphEdit::Place& place : graph.Places("speed")) speed.push_back(place.title + " (" + place.detail + ")");
        graph.Select({ { Part::Variable, "aimYaw" } });
        g.Settle();
        g.d.Shot("graph_uses");
        const QList<GraphEdit::Place> aim = graph.Places("aimYaw");
        if (!aim.isEmpty()) graph.Go(aim.first());
        g.Settle();
        const bool there = graph.Shown().function == "Arms" && graph.IsSelected({ Part::Node, "n_turn" });
        Check(speed.size() >= 2 && aim.size() == 1 && there, "graph_uses", QString("speed is read by %1; aimYaw leads to '%2'").arg(speed.join(", "), graph.Shown().Key()));

        graph.Show({});
        QTest::qWait(30);
        const QList<ListEntry> all = g.d.window.GraphPage()->Commands();
        const auto found = std::find_if(all.begin(), all.end(), [](const ListEntry& entry) { return entry.words.contains("sword_block"); });
        if (found != all.end()) found->run();
        g.Settle();
        Check(graph.Shown().function == "Arms" && graph.IsSelected({ Part::Node, "n_block" }) && g.canvas->rect().contains(g.canvas->PointOf("n_block")), "graph_search", "the search for sword_block opens '" + graph.Shown().Key() + "' with its node");
        graph.Show({});
        g.Settle();
    }

    // Enter and Escape belong to the line that is typed in, not to the shortcuts of the screen, and Enter ends the typing.
    void CheckTyping(GraphDriver& g)
    {
        GraphEdit& graph = g.graph;
        int lines = 0;
        QStringList wrong;
        const auto look = [&](const QList<GraphEdit::Item>& items) {
            graph.Select(items);
            g.Settle();
            QList<QPointer<QLineEdit>> found;
            for (QLineEdit* line : g.d.window.GraphPage()->findChildren<QLineEdit*>()) if (line->isVisible() && line->isEnabled() && !line->isReadOnly()) found.push_back(line);
            for (const QPointer<QLineEdit>& line : found)
            {
                if (!line) continue;
                ++lines;
                const QString name = QString("%1 '%2'").arg(line->parentWidget()->metaObject()->className(), line->text());
                line->setFocus();
                QKeyEvent asks(QEvent::ShortcutOverride, Qt::Key_Return, Qt::NoModifier);
                asks.ignore();
                QApplication::sendEvent(line, &asks);
                if (!asks.isAccepted()) { wrong.push_back(name + " loses Enter"); continue; }
                QTest::keyClick(line, Qt::Key_Return);
                QTest::qWait(30);
                if (line && line->isVisible() && line->window()->focusWidget() == line) wrong.push_back(name + " keeps typing");
            }
        };
        const Json before = graph.Root();
        look({ { Part::Node, "n_gaze" } });
        look({ { Part::Variable, "weapon" } });
        look({ { Part::Variable, "speed" } });
        Check(lines > 10 && wrong.isEmpty() && graph.Root() == before, "graph_enter", QString("%1 lines, %2").arg(lines).arg(wrong.isEmpty() ? "Enter ends the typing in all of them" : wrong.join(", ")));
        graph.Select({});
    }

    // A graph is a file of its own: opened, made and closed for itself, and run by whichever model is chosen.
    void CheckGraphFiles(Driver& d, const QString& folder)
    {
        MainWindow& window = d.window;
        GraphEdit& graph = window.Graph();
        const QString own = d.work.ModelPath(), copy = folder + "/guard.animgraph.json", npc = QFileInfo(own).path();
        const auto runs = [&] { return QTest::qWaitFor([&] { return graph.IsRunning() && d.work.IsShown(); }, 20000); };
        const auto file = [&] { for (PickButton* each : window.findChildren<PickButton*>()) if (each->isVisible() && each->mapTo(&window, QPoint()).y() < 47 && each->x() < 400) return each; return static_cast<PickButton*>(nullptr); };
        const auto listed = [&](QWidget* at) {
            QStringList rows;
            QTest::mouseClick(at, Qt::LeftButton);
            QTest::qWait(60);
            if (const QWidget* popup = QApplication::activePopupWidget())
                if (const auto* list = popup->findChild<QListWidget*>()) for (int i = 0; i < list->count(); ++i) rows.push_back(list->item(i)->text());
            return rows;
        };

        window.ShowScreen(Workspace::Screen::Graph);
        QTest::qWait(300);
        const bool none = !graph.IsOpen() && d.Button("New graph") && d.Button("Open a graph");
        d.Shot("files_none");
        const QStringList graphs = file() ? listed(file()) : QStringList();
        d.ShotPopup("files_graphs");
        d.ClosePopup();
        Check(none && graphs.contains("guard") && graphs.contains("New graph...") && !graphs.contains("base"), "files_list", QString("without a graph both ways to one are there: %1; the file button on the Graph screen lists graphs: %2").arg(none ? "yes" : "no", graphs.join(", ")));

        const bool opened = window.Open(copy) && runs() && graph.Mistakes().isEmpty() && graph.Path() == copy && d.work.ModelPath() == own;
        window.ShowScreen(Workspace::Screen::Body);
        QTest::qWait(100);
        const QString onBody = file() ? file()->text() : QString();
        const QStringList models = file() ? listed(file()) : QStringList();
        d.ClosePopup();
        window.ShowScreen(Workspace::Screen::Graph);
        QTest::qWait(100);
        const QString onGraph = file() ? file()->text() : QString();
        Check(opened && onBody == d.work.Name() && onGraph == "guard" && models.contains("base") && !models.contains("New graph..."), "files_two_documents", QString("Body shows the model '%1' and lists models, Graph shows '%2'").arg(onBody, onGraph));

        // Another model runs the same graph, with what was changed in it.
        graph.Set(graph.Shown(), { { GraphEdit::Item::Kind::Node, "n_gaze" } }, "yaw", 12.5);
        const Json changed = graph.Root();
        QAbstractButton* on = nullptr;
        for (QAbstractButton* each : window.GraphPage()->findChildren<QAbstractButton*>()) if (each->isVisible() && each->toolTip().startsWith("The model that runs")) on = each;
        const QStringList choices = on ? listed(on) : QStringList();
        d.ShotPopup("files_models");
        d.ClosePopup();
        const bool other = window.Open(npc + "/mobster.glb") && runs();
        d.Settle();
        d.Shot("files_other_model");
        const bool kept = graph.Path() == copy && graph.Root() == changed && graph.IsChanged() && graph.CanUndo() && d.work.Name() == "mobster" && graph.Mistakes().isEmpty();
        const auto where = [&] { return d.work.Name() + (d.work.Shown() == Workspace::Screen::Clips ? " Clips " + d.work.ClipName() : d.work.Shown() == Workspace::Screen::Body ? " Body" : " Graph"); };
        Check(on && choices.contains("mobster") && other && kept, "files_other_model", QString("%1 models to choose from; on the mobster the changed graph stays open and runs: %2").arg(choices.size()).arg(kept ? "yes" : "no"));

        // Back goes to the clip of the model before.
        window.ShowScreen(Workspace::Screen::Clips);
        (void)QTest::qWaitFor([&] { return !d.work.ClipName().isEmpty(); }, 5000);
        QTest::qWait(800);
        d.work.SetClip(d.work.Clips().last().name);
        QTest::qWait(800);
        const QString was = where();
        window.Open(own);
        (void)QTest::qWaitFor([&] { return d.work.IsShown() && !d.work.ClipName().isEmpty(); }, 20000);
        QTest::qWait(800);
        const QString then = where();
        window.Travel(true);
        (void)QTest::qWaitFor([&] { return d.work.IsShown() && !d.work.ClipName().isEmpty(); }, 20000);
        QTest::qWait(200);
        const QString back = where();
        window.Travel(false);
        (void)QTest::qWaitFor([&] { return d.work.IsShown() && !d.work.ClipName().isEmpty(); }, 20000);
        Check(was != then && back == was && where() == then, "files_travel", QString("'%1', then '%2'; back at '%3', forward at '%4'").arg(was, then, back, where()));

        // A new one is a file at once, and starts empty.
        while (graph.CanUndo()) graph.Undo();
        const QString fresh = folder + "/fresh.animgraph.json";
        const bool made = window.NewGraph(fresh) && QFile::exists(fresh) && runs() && graph.Path() == fresh && !graph.IsChanged() && graph.Root()["graph"]["nodes"].empty() && GraphEdit::ModelOf(fresh) == own;
        d.Settle();
        d.Shot("files_new");
        const bool outside = window.NewGraph(QDir::tempPath() + "/outside.animgraph.json");
        Check(made && !outside && !QFile::exists(QDir::tempPath() + "/outside.animgraph.json") && graph.Path() == fresh, "files_new", QString("an empty graph for %1: %2; outside of GameData it is refused: %3").arg(QFileInfo(own).fileName(), made ? "yes" : "no", outside ? "no" : "yes"));

        // A graph that was made for another model brings that along.
        const QString guards = QString(folder).left(folder.lastIndexOf("_test_")) + "/guard.animgraph.json";
        const bool brings = window.Open(guards) && runs() && d.work.ModelPath() == GraphEdit::ModelOf(guards) && graph.Mistakes().isEmpty();
        const QString name = d.work.Name();
        const bool returns = window.Open(copy) && runs() && d.work.ModelPath() == own;
        Check(brings && returns, "files_own_model", QString("the guard's graph opens on %1, and the copy on its own again: %2").arg(name, returns ? "yes" : "no"));

        MainWindow second;
        second.setAttribute(Qt::WA_ShowWithoutActivating);
        second.OpenFromArguments({ QString() });
        Check(second.Graph().Path() == copy && second.Work().ModelPath() == own, "files_remembered", QString("the next start opens %1 on %2").arg(second.Graph().Name(), second.Work().Name()));
    }

    // The left hand stays on the weapon while an idle is added to the aim: cached poses, a virtual bone and FABRIK.
    void CheckHold(Driver& d, const QString& folder)
    {
        MainWindow& window = d.window;
        GraphEdit& graph = window.Graph();
        window.NewGraph(folder + "/hold.animgraph.json");
        QString cache, make, reach, output;
        graph.Together([&] {
            const auto add = [&](const char* type, double x, double y, Json fields) { return graph.AddNode(type, { x, y }, fields); };
            const QString aim = add("PlayClip", 0, 0, { { "clip", "pistol_aim" } });
            make = add("MakeVirtualBone", 240, 0, { { "pose", aim.toStdString() }, { "bone", "hand_l" }, { "parent", "hand_r" } });
            cache = add("CachePose", 520, 0, { { "pose", make.toStdString() } });
            const QString use = add("UseCachedPose", 0, 220, Json::object());
            const QString idle = add("EvaluateClip", 0, 330, { { "clip", "walk" }, { "time", 0.35 } }), first = add("EvaluateClip", 0, 460, { { "clip", "idle" } });
            const QString made = add("MakeAdditive", 240, 330, { { "pose", idle.toStdString() }, { "base", first.toStdString() } });
            const QString sum = add("ApplyAdditive", 520, 220, { { "base", use.toStdString() }, { "additive", made.toStdString() } });
            reach = add("Fabrik", 800, 220, { { "pose", sum.toStdString() }, { "tip", "hand_l" }, { "root", "upperarm_l" }, { "targetBone", Text(*graph.NodeAt({}, make), "name").toStdString() } });
            graph.Connect(reach, QString(), { QString(), QString() });
            graph.Move({ { Part::Output } }, { 1060, 220 }, QString());
            graph.Select({});
        });
        const auto runs = [&] { return QTest::qWaitFor([&] { return graph.IsRunning() && graph.Mistakes().isEmpty() && graph.NamesOf("bone").contains("VirtualBone"); }, 8000); };
        const bool running = runs();
        GraphDriver g{ d, graph, window.GraphPage()->Canvas() };
        g.Settle();
        g.canvas->ShowAll();
        g.Settle();
        QString wrong;
        for (const GraphEdit::Mistake& mistake : graph.Mistakes()) wrong += "; " + mistake.message;
        d.Shot("hold_graph");
        const auto name = [&](const QString& id) { return Text(*graph.NodeAt({}, id), "name"); };
        Check(running && name(cache) == "Pose" && name(make) == "VirtualBone" && graph.NamesOf("cached pose") == QStringList{ "Pose" } && graph.IsVirtual("VirtualBone"), "hold_graph", QString("it runs, the new nodes have names: %1, %2%3").arg(name(cache), name(make), wrong));

        // Named in the panel: whatever uses them goes along, and one step takes it back.
        const auto write = [&](const QString& id, const QString& text) {
            graph.Select({ { Part::Node, id } });
            g.Settle();
            QLineEdit* line = g.InPanel<QLineEdit>("Name");
            if (!line) return;
            line->setFocus();
            line->selectAll();
            QTest::keyClicks(line, text);
            QTest::keyClick(line, Qt::Key_Return);
            QTest::qWait(80);
        };
        write(cache, "Aim");
        write(make, "left_grip");
        const bool follows = runs() || QTest::qWaitFor([&] { return graph.Mistakes().isEmpty() && graph.NamesOf("bone").contains("left_grip"); }, 5000);
        const auto uses = [&] { for (const Json& node : graph.Root()["graph"]["nodes"]) if (Text(node, "type") == "UseCachedPose") return Text(node, "name"); return QString(); };
        const QString used = uses(), target = Text(*graph.NodeAt({}, reach), "targetBone");
        graph.Undo();
        const QString before = Text(*graph.NodeAt({}, reach), "targetBone");
        graph.Redo();
        g.Settle();
        d.Shot("hold_virtual");
        Check(follows && used == "Aim" && target == "left_grip" && before == "VirtualBone", "hold_rename", QString("the pose is used as %1, the hand reaches for %2, after undo for %3").arg(used, target, before));

        // The virtual bone stands below the one it hangs on.
        graph.Select({ { Part::Node, reach } });
        g.Settle();
        d.Shot("hold_fabrik");
        if (PickButton* pick = g.InPanel<PickButton>("Bone")) QTest::mouseClick(pick, Qt::LeftButton);
        QTest::qWait(80);
        const QStringList bones = graph.NamesOf("bone");
        const bool below = graph.BoneDepth("left_grip") == graph.BoneDepth("hand_r") + 1 && bones.indexOf("left_grip") > bones.indexOf("hand_r");
        d.ShotPopup("hold_bones");
        d.ClosePopup();

        for (const double weight : { 0.0, 1.0 })
        {
            graph.Set({}, { { Part::Node, reach } }, "weight", weight);
            QTest::qWait(500);
            g.Settle();
            d.Shot(weight > 0.0 ? "hold_on" : "hold_off");
        }
        graph.Undo();
        graph.Undo();

        // A state sees the pose, and goes to where it is cached. No wire goes in a circle through a name.
        const QString machine = graph.AddNode("StateMachine", { 520, 480 }, Json::object());
        const GraphEdit::View inside{ QString(), { machine, "State" } };
        graph.Show(inside);
        const QString there = graph.AddNode("UseCachedPose", { 0, 0 }, Json::object());
        graph.Connect(there, QString(), { QString(), QString() });
        g.Settle();
        const bool seen = Text(*graph.NodeAt(inside, there), "name") == "Aim" && graph.Mistakes().isEmpty();
        d.Shot("hold_state");
        g.canvas->AddMenu(g.canvas->mapToGlobal(QPoint(500, 200)));
        QTest::qWait(60);
        const bool offered = g.Rows().contains("Use Aim");
        d.ShotPopup("hold_menu");
        d.ClosePopup();
        graph.Select({ { Part::Node, there } });
        g.canvas->OpenSelected();
        const bool went = graph.Shown() == GraphEdit::View() && graph.IsSelected({ Part::Node, cache });
        const bool circle = graph.Connect(reach, QString(), { cache, "pose" });
        Check(below && seen && offered && went && !circle, "hold_uses", QString("below the hand %1, in a state %2, in the menu %3, goes to the cache %4, a circle is refused %5").arg(below).arg(seen).arg(offered).arg(went).arg(!circle));

        // One more of it has a name of its own. A wrong name is told.
        graph.Select({ { Part::Node, cache } });
        graph.Copy();
        graph.Paste({ 520, 100 });
        const QStringList both = graph.NamesOf("cached pose");
        graph.Undo();
        for (const Json& node : graph.Root()["graph"]["nodes"])
            if (Text(node, "type") == "UseCachedPose") { graph.Set({}, { { Part::Node, Text(node, "id") } }, "name", "Amm"); break; }
        (void)QTest::qWaitFor([&] { return !graph.Mistakes().isEmpty(); }, 5000);
        const QString says = graph.Mistakes().isEmpty() ? QString() : graph.Mistakes().first().message;
        graph.Undo();
        Check(both == QStringList({ "Aim", "Aim2" }) && says.contains("no pose is cached"), "hold_names", QString("a copy: %1; a wrong name: %2").arg(both.join(", "), says));
    }

    // A clip made additive on the Clips screen, and what a graph does with it.
    void CheckAdditive(Driver& d, const QString& folder)
    {
        MainWindow& window = d.window;
        GraphEdit& graph = window.Graph();
        window.ShowScreen(Workspace::Screen::Clips);
        d.work.SetClip("pistol_fire");
        d.Settle();
        const auto row = [&](const QString& label) -> QWidget* {
            for (QLabel* text : window.findChildren<QLabel*>()) if (text->text() == label && text->isVisible() && text->mapTo(&window, QPoint()).x() > 1500) return text->parentWidget();
            return nullptr;
        };
        const auto pick = [&](const QString& label, int index) {
            Segment* segment = row(label) ? row(label)->findChild<Segment*>() : nullptr;
            for (int x = 6; segment && segment->Current() != index && x < segment->width(); x += 12) { QTest::mouseClick(segment, Qt::LeftButton, {}, QPoint(x, segment->height() / 2)); QTest::qWait(10); }
            return segment && segment->Current() == index;
        };
        const auto choose = [&](const QString& label, const QString& entry) {
            PickButton* button = row(label) ? row(label)->findChild<PickButton*>() : nullptr;
            if (!button) return false;
            QTest::mouseClick(button, Qt::LeftButton);
            QTest::qWait(60);
            const QWidget* popup = QApplication::activePopupWidget();
            const auto* list = popup ? popup->findChild<QListWidget*>() : nullptr;
            for (int i = 0; list && i < list->count(); ++i)
                if (list->item(i)->text() == entry) { QTest::mouseClick(list->viewport(), Qt::LeftButton, {}, list->visualItemRect(list->item(i)).center()); QTest::qWait(60); return true; }
            d.ClosePopup();
            return false;
        };
        const auto saved = [&] { const Json* clip = d.work.File().Clip("pistol_fire"); return clip ? clip->value("additive", Json()) : Json(); };

        const bool off = saved().is_null() && !(row("Base") && row("Base")->isVisible());
        const bool mesh = pick("Additive", 2);
        const Json first = saved();
        d.work.SetTime(0.1);
        QTest::qWait(100);
        if (QAbstractButton* take = d.Button("Take the moment")) QTest::mouseClick(take, Qt::LeftButton);
        const double taken = Number(saved(), "time");
        d.Settle();
        d.Shot("additive_clip");
        const auto lacks = [&] { return std::any_of(d.work.Mistakes().begin(), d.work.Mistakes().end(), [](const Workspace::Mistake& each) { return each.kind == "no base"; }); };
        const bool based = choose("Base", "Frame of another clip") && lacks() && choose("Clip", "pistol_aim") && !lacks();
        if (NumberField* frame = d.Field("Frame")) d.Type(frame, "0.2");
        d.Settle();
        d.Shot("additive_clip_other");
        const Json last = saved();
        Check(off && mesh && first == Json({ { "space", "Mesh" }, { "base", "OwnFrame" }, { "time", 0.0 } }) && taken == 0.1 && based && last == Json({ { "space", "Mesh" }, { "base", "OtherFrame" }, { "clip", "pistol_aim" }, { "time", 0.2 } }), "additive_clip",
            QString("set by hand on the panel: %1, a frame taken at %2, then %3").arg(QString::fromStdString(first.dump())).arg(taken).arg(QString::fromStdString(last.dump())));

        // Used in a graph before it is saved: over a run, together with a difference that is made in the graph.
        const QString path = folder + "/additive.animgraph.json";
        window.NewGraph(path);
        graph.Together([&] {
            const auto add = [&](const char* type, double x, double y, Json fields) { return graph.AddNode(type, { x, y }, fields).toStdString(); };
            const std::string run = add("PlayClip", 0, 0, { { "clip", "run" } });
            const std::string fire = add("PlayClip", 0, 110, { { "clip", "pistol_fire" } });
            const std::string shot = add("ApplyAdditive", 280, 0, { { "base", run }, { "additive", fire }, { "branches", Json::array({ { { "bone", "spine_01" }, { "depth", 3 } } }) } });
            const std::string aim = add("EvaluateClip", 0, 240, { { "clip", "pistol_aim" }, { "time", 0.1 } });
            const std::string idle = add("EvaluateClip", 0, 350, { { "clip", "idle" } });
            const std::string made = add("MakeAdditive", 280, 240, { { "pose", aim }, { "base", idle }, { "space", "Mesh" } });
            const std::string both = add("ApplyAdditive", 560, 0, { { "base", shot }, { "additive", made }, { "weight", 0.5 } });
            const std::string look = add("LookAt", 820, 0, { { "pose", both }, { "target", { 1.5, 1.6, 2.0 } }, { "space", "Character" }, { "bones", Json::array({ { { "bone", "head" } } }) } });
            graph.Connect(QString::fromStdString(look), QString(), { QString(), QString() });
            graph.Move({ { Part::Output } }, { 1080, 0 }, QString());
            graph.Select({});
        });
        (void)QTest::qWaitFor([&] { return graph.IsRunning() && !graph.NowAll().empty(); }, 8000);
        GraphDriver g{ d, graph, window.GraphPage()->Canvas() };
        g.Settle();
        g.canvas->ShowAll();
        g.Settle();
        const auto spaces = [&] {
            QStringList all;
            for (const Json& node : graph.Root()["graph"]["nodes"]) if (const QString space = graph.AdditiveOf(Text(node, "id")); !space.isEmpty()) all.push_back(Text(node, "type") + ' ' + space);
            return all.join(", ");
        };
        const QString now = spaces();
        QString wrong;
        for (const GraphEdit::Mistake& mistake : graph.Mistakes()) wrong += "; " + mistake.message;
        d.Shot("additive_graph");
        const auto select = [&](const char* type, const char* picture) {
            for (const Json& node : graph.Root()["graph"]["nodes"]) if (Text(node, "type") == type) graph.Select({ { Part::Node, Text(node, "id") } });
            g.Settle();
            d.Shot(picture);
        };
        select("ApplyAdditive", "additive_apply");
        select("EvaluateClip", "additive_evaluate");
        select("LookAt", "additive_look");
        Check(now == "PlayClip Mesh, MakeAdditive Mesh" && wrong.isEmpty(), "additive_graph", QString("additive in the graph: %1; %2 mistakes%3").arg(now).arg(graph.Mistakes().size()).arg(wrong));

        // The clip is a whole pose again: the graph says where that does not fit.
        window.ShowScreen(Workspace::Screen::Clips);
        d.work.SetClip("pistol_fire");
        const bool whole = pick("Additive", 0) && saved().is_null();
        window.ShowScreen(Workspace::Screen::Graph);
        graph.Select({});
        (void)QTest::qWaitFor([&] { return !graph.Mistakes().isEmpty(); }, 5000);
        const QString says = graph.Mistakes().isEmpty() ? QString() : graph.Mistakes().first().message;
        d.Shot("additive_mistake");
        d.work.Undo();
        window.ShowScreen(Workspace::Screen::Clips);
        window.ShowScreen(Workspace::Screen::Graph);
        const bool again = QTest::qWaitFor([&] { return graph.IsRunning() && graph.Mistakes().isEmpty(); }, 5000);
        Check(whole && says.contains("needs an additive pose") && again, "additive_mistake", QString("switched off the graph says '%1'; with undo it is right again: %2").arg(says, again ? "yes" : "no"));
        g.Settle();
        g.canvas->AddMenu(g.canvas->mapToGlobal(QPoint(600, 200)));
        QTest::qWait(60);
        d.ShotPopup("additive_nodes");
        d.ClosePopup();

        // How the details of the other nodes look, each fresh from the menu.
        for (const char* type : { "RandomClips", "ModifyBone", "TwoBoneIk", "Mirror", "BlendMulti", "BlendByInt" })
        {
            const QString id = graph.AddNode(type, { 560, 240 }, Json::object());
            graph.Select({ { Part::Node, id } });
            g.Settle();
            d.Shot(QString("node_%1").arg(type));
            graph.Undo();
        }
    }

    void CheckSlots(Driver& d, const QString& folder);

    // A montage from nothing: its clips, sections, events and ranges, played in the slot of the graph and alone.
    void CheckMontage(Driver& d, const QString& folder)
    {
        MainWindow& window = d.window;
        GraphEdit& graph = window.Graph();
        MontageTimeline* line = window.GraphPage()->Montage();
        GraphDriver g{ d, graph, window.GraphPage()->Canvas() };
        window.Open(folder + "/guard.animgraph.json");
        const bool runs = QTest::qWaitFor([&] { return graph.IsRunning() && !graph.Clips().empty(); }, 15000);
        if (!runs) { Check(false, "montage", "the graph does not run"); return; }

        const auto montage = [&]() -> Json { const Json* now = graph.MontageAt(graph.Shown().montage); return now ? *now : Json(); };
        const auto pieces = [&] { return MontageData::Pieces(montage(), graph.ClipLengths()); };
        const auto choose = [&](const QString& entry) {
            const QWidget* popup = QApplication::activePopupWidget();
            const auto* list = popup ? popup->findChild<QListWidget*>() : nullptr;
            for (int i = 0; list && i < list->count(); ++i)
                if (list->item(i)->text() == entry) { QTest::mouseClick(list->viewport(), Qt::LeftButton, {}, list->visualItemRect(list->item(i)).center()); QTest::qWait(60); return true; }
            return false;
        };
        const auto at = [&](double time, const GraphEdit::Item& row) { return QPoint(qRound(line->XOf(time)), qRound(line->RectOf(row).center().y())); };
        const auto now = [&] { d.Ask("graphNow"); QTest::qWait(120); return d.Ask("graphNow").value("montage", Json::object()); };
        const auto twice = [&](QPoint point) { QTest::mouseDClick(line, Qt::LeftButton, {}, point); QTest::qWait(80); };

        // Made with the plus, named where it stands, filled from the list of clips.
        QTest::mouseClick(d.Button("Add a function"), Qt::LeftButton);
        QTest::qWait(60);
        const bool offered = choose("Montage");
        QLineEdit* name = nullptr;
        for (QLineEdit* each : window.GraphPage()->findChildren<QLineEdit*>()) if (each->isVisible() && each->text() == "montage") name = each;
        if (name) { name->selectAll(); QTest::keyClicks(name, "combo"); QTest::keyClick(name, Qt::Key_Return); }
        QTest::qWait(100);
        g.Settle();
        d.Shot("1_empty");
        d.Key(Qt::Key_Tab);
        g.Take("sword_attack_main");
        d.Key(Qt::Key_Tab);
        g.Take("sword_kick");
        g.Settle();
        const QList<MontageData::Piece> two = pieces();
        const Json* known = graph.MontageNow("combo");
        Check(offered && graph.Shown().montage == "combo" && two.size() == 2 && known && qAbs(Number(*known, "length") - two.last().end) < 0.002 && graph.Mistakes().isEmpty(), "montage_new",
            QString("'%1' with %2 clips, %3 s here and %4 s in the game").arg(graph.Shown().montage).arg(two.size()).arg(two.isEmpty() ? 0.0 : two.last().end).arg(known ? Number(*known, "length") : 0.0));
        if (two.size() != 2) return;

        // It plays in the slot of the graph, tells what its clips tell, and begins again.
        QTest::qWait(int(two.last().end * 1000) + 1500);
        QStringList told;
        double first = -1;
        for (const Json& each : d.Ask("graphNow").value("came", Json::array()))
            if (Text(each, "name").startsWith("attack")) { if (told.isEmpty()) first = Number(each, "time"); told.push_back(Text(each, "name")); }
        const Json playing = now();
        Check(told.size() >= 2 && told[0] == "attack_sword_normal" && told[1] == "attack_kick" && qAbs(first - 0.634) < 0.002 && playing.value("seen", false), "montage_plays",
            QString("heard %1, the first at %2 s; in the graph it is seen: %3").arg(told.join(", ")).arg(first).arg(playing.value("seen", false) ? "yes" : "no"));

        // Its first clip is cut: what comes after it moves along, and one undo brings all of it back.
        const Json whole = montage();
        const GraphEdit::Item swing{ Part::Clip, QString(), 0 }, kick{ Part::Clip, QString(), 1 };
        const QRectF bar = line->RectOf(swing);
        d.Drag(line, QPoint(qRound(bar.right()) - 3, qRound(bar.center().y())), QPoint(qRound(bar.right()) - 3 - 150, qRound(bar.center().y())));
        g.Settle();
        const QList<MontageData::Piece> cut = pieces();
        const double shorter = two[0].end - cut[0].end;
        double toldKick = -1;
        if (const Json* read = graph.MontageNow("combo")) for (const Json& each : (*read)["events"]) if (Text(each, "name") == "attack_kick") toldKick = Number(each, "start");
        const Json trimmed = montage();
        d.Key(QKeySequence::Undo);
        const bool back = montage() == whole;
        graph.Redo();
        Check(shorter > 0.05 && qAbs(cut[1].start - cut[0].end) < 1e-6 && qAbs(toldKick - (cut[1].start + 0.6)) < 0.003 && back && montage() == trimmed, "montage_cut",
            QString("%1 s shorter, the kick is told at %2 s instead of %3; one undo: %4").arg(shorter, 0, 'f', 2).arg(toldKick, 0, 'f', 2).arg(two[1].start + 0.6, 0, 'f', 2).arg(back ? "yes" : "no"));

        // Events and ranges of its own, by a double click in their rows; the second clip takes them along.
        const int events = qRound(line->RectOf(swing).bottom()) + 28;
        twice(QPoint(qRound(line->XOf(cut[1].start + 0.3)), events));
        g.Take("whoosh");
        twice(QPoint(qRound(line->XOf(cut[1].start + 0.4)), events + 40));
        g.Take("can_combo");
        const GraphEdit::Item whoosh{ Part::Event, QString(), 0 }, combo{ Part::Range, QString(), 0 };
        const QRectF range = line->RectOf(combo);
        d.Drag(line, QPoint(qRound(range.right()) - 2, qRound(range.center().y())), QPoint(qRound(range.right()) + 98, qRound(range.center().y())));
        const Json own = montage();
        const double eventAt = own.contains("animationEvents") ? Number(own["animationEvents"][0], "time") : -1, from = own.contains("ranges") ? Number(own["ranges"][0], "start") : -1, to = own.contains("ranges") ? Number(own["ranges"][0], "end") : -1;
        const QRectF before = line->RectOf(swing);
        d.Drag(line, QPoint(qRound(before.left()) + 3, qRound(before.center().y())), QPoint(qRound(before.left()) + 43, qRound(before.center().y())));
        const Json after = montage();
        const double by = cut[1].start - pieces()[1].start;
        const bool along = by > 0.02 && after.contains("ranges") && qAbs(Number(after["animationEvents"][0], "time") - (eventAt - by)) < 0.003 && qAbs(Number(after["ranges"][0], "end") - (to - by)) < 0.003;
        d.Key(QKeySequence::Undo);
        Check(qAbs(eventAt - (cut[1].start + 0.3)) < 0.02 && to - from > 0.1 && along, "montage_events", QString("an event at %1 s, a range from %2 to %3 s; the clip before them %4 s shorter takes them along: %5").arg(eventAt).arg(from).arg(to).arg(by, 0, 'f', 2).arg(along ? "yes" : "no"));

        // Two sections; the first one goes round until it is told to go on.
        const GraphEdit::Item nameless{ Part::Section, QString(), -1 };
        twice(QPoint(qRound(line->XOf(0.0)) + 1, qRound(line->RectOf(nameless).center().y())));
        g.Take("swing");
        twice(at(cut[1].start, { Part::Section, QString(), 0 }));
        g.Take("kick");
        d.Click(line, QPoint(qRound(line->XOf(0.2)), qRound(line->RectOf({ Part::Section, QString(), 0 }).center().y())));
        g.Settle();
        if (auto* then = g.InPanel<PickButton>("Then")) { QTest::mouseClick(then, Qt::LeftButton); QTest::qWait(60); choose("Itself again"); }
        g.Settle();
        const Json sections = montage().value("sections", Json::array());
        graph.JumpTo("swing");
        QTest::qWait(int(cut[0].end * 1000) + 700);
        const Json round = now();
        d.Shot("2_sections");
        graph.GoOnWith("kick");
        bool reached = QTest::qWaitFor([&] { return Text(d.Ask("graphNow").value("montage", Json::object()), "section") == "kick"; }, 4000);
        Check(sections.size() == 2 && Text(sections[0], "next") == "swing" && Text(sections[1], "name") == "kick" && qAbs(Number(sections[1], "at") - cut[1].start) < 0.02 && Text(round, "section") == "swing" && reached, "montage_sections",
            QString("%1; after more than its length it is in '%2', told to go on it reaches the kick: %3").arg(QString::fromStdString(sections.dump()), Text(round, "section"), reached ? "yes" : "no"));

        // The ruler holds it at a moment; the arrows of its ends are the blend.
        d.work.SetPlaying(false);
        d.Drag(line, QPoint(qRound(line->XOf(0.1)), 20), QPoint(qRound(line->XOf(0.45)), 20));
        const Json held = now(), stays = now();
        const QPointF out = line->BlendHandle(true);
        d.Drag(line, out.toPoint(), out.toPoint() - QPoint(60, 0));
        const double blend = Number(montage(), "blendOut");
        d.Click(line, QPoint(qRound(line->XOf(cut[1].start + 0.5)), qRound(line->RectOf(kick).center().y())));
        g.Settle();
        d.Shot("3_held");
        Check(qAbs(Number(held, "time") - 0.45) < 0.03 && Number(held, "time") == Number(stays, "time") && !d.work.IsPlaying() && blend > 0.32, "montage_held", QString("held at %1 s; blend out %2 s").arg(Number(held, "time")).arg(blend));

        // Another order, by dragging.
        d.Drag(line, line->RectOf(kick).center().toPoint(), QPoint(qRound(line->RectOf(swing).left()) + 10, qRound(line->RectOf(swing).center().y())));
        const QStringList order{ pieces()[0].clip, pieces()[1].clip };
        const double kickAt = Number(montage()["sections"][1], "at");
        d.Key(QKeySequence::Undo);
        Check(order == QStringList{ "sword_kick", "sword_attack_main" } && kickAt == 0.0, "montage_order", QString("%1; the section of the kick begins at %2").arg(order.join(", ")).arg(kickAt));

        // Alone, it covers the whole body with no graph below it.
        graph.SetAlone(true);
        d.work.SetPlaying(true);
        QTest::qWait(500);
        const Json alone = now();
        d.Shot("4_alone");
        graph.SetAlone(false);
        Check(alone.value("seen", false) && alone.value("playing", false) && Number(alone, "time") > 0.2, "montage_alone", QString("plays on at %1 s").arg(Number(alone, "time")));

        // A clip that is not there: told, and the way to it.
        graph.Set(graph.Shown(), { kick }, "clip", "sword_kik");
        const bool wrong = QTest::qWaitFor([&] { return !graph.Mistakes().isEmpty(); }, 3000);
        const QString says = wrong ? graph.Mistakes().first().message : QString();
        graph.Show({});
        g.Settle();
        d.Shot("5_mistake_elsewhere");
        if (wrong) graph.ShowMistake(graph.Mistakes().first());
        g.Settle();
        d.Shot("6_mistake");
        const bool there = graph.Shown().montage == "combo" && graph.IsSelected(kick) && Number(montage()["ranges"][0], "start") == from && line->RectOf(kick).width() > 30;
        d.Key(QKeySequence::Undo);
        Check(wrong && there && says.contains("sword_kick"), "montage_mistake", QString("%1; a click leads to it: %2").arg(says, there ? "yes" : "no"));

        // The slot tries it; the list has it above the clips.
        graph.Show({});
        g.Settle();
        d.Shot("8_told");
        graph.Select({ { Part::Node, "n_action" } });
        g.Settle();
        if (auto* pick = g.InPanel<PickButton>("Play")) QTest::mouseClick(pick, Qt::LeftButton);
        QTest::qWait(80);
        d.ShotPopup("7_try");
        g.Take("combo");
        g.Settle();
        const Json slot = d.Ask("graphNow").value("slots", Json::object());
        Check(slot.contains("Action") && Text(slot["Action"], "montage") == "combo", "montage_try", QString::fromStdString(slot.dump()));

        // An event that is given to the clip is told by the montage as well.
        window.ShowScreen(Workspace::Screen::Clips);
        const Json* clip = d.work.File().Clip("sword_kick");
        Json data = clip ? *clip : Json::object();
        const Json clipBefore = data;
        data["animationEvents"].push_back({ { "eventName", "kick_starts" }, { "time", 0.2 } });
        d.work.SetClipData("sword_kick", data);
        window.ShowScreen(Workspace::Screen::Graph);
        graph.Show({ {}, {}, {}, "combo" });
        const bool comes = QTest::qWaitFor([&] {
            const Json* read = graph.MontageNow("combo");
            return read && QString::fromStdString(read->dump()).contains("kick_starts");
        }, 5000);
        Check(comes, "montage_clip_event", QString("an event added on the Clips screen comes with the montage: %1").arg(comes ? "yes" : "no"));

        // Saved with the model, without what else is not saved there yet, and read again as it was.
        const Json written = montage();
        window.ShowScreen(Workspace::Screen::Graph);
        const QString path = folder + "/guard.animgraph.json", meta = d.work.File().Path();
        const auto inFile = [&](const char* key, const QString& of) {
            const Json file = Json::parse(ReadAll(of).toStdString(), nullptr, false);
            return file.is_object() && file.contains(key) ? file[key] : Json::array();
        };
        const auto stored = [&](const QString& montage) { for (const Json& each : inFile("montages", meta)) if (Text(each, "name") == montage) return each; return Json(); };
        const Json metaBefore = Json::parse(ReadAll(meta).toStdString(), nullptr, false);
        QString error;
        const bool saved = graph.Save(&error) && !graph.IsChanged() && d.work.File().IsChanged() && !d.work.File().ChangedOnDisk();
        Json expected = written, metaAfter = Json::parse(ReadAll(meta).toStdString(), nullptr, false);
        expected["name"] = "combo";
        const bool onlyIt = stored("combo") == expected && stored("sword_combo").is_object() && metaAfter["animations"] == metaBefore["animations"] && metaAfter["hitboxes"] == metaBefore["hitboxes"];
        const bool again = graph.Open(path) && graph.MontageAt("combo") && *graph.MontageAt("combo") == written;
        d.work.Undo();
        const bool kept = d.work.File().Root().dump().find("kick_starts") == std::string::npos && d.work.File().Root()["montages"].size() == 2;
        d.work.Redo();
        Check(saved && onlyIt && again && kept, "montage_file", QString("in %1; only it was written: %2; read again the same: %3; undoing on the Clips screen leaves it: %4 %5").arg(QFileInfo(meta).fileName()).arg(onlyIt).arg(again).arg(kept).arg(error));

        // Every graph for the model has it: a child, and one that knows nothing of this one.
        const bool child = graph.Open(folder + "/guard_alert.animgraph.json") && graph.NamesOf("montage") == QStringList{ "combo", "sword_combo" } && graph.NamesOf("slot") == QStringList{ "Action", "Arms", "Task" };
        const bool other = window.NewGraph(folder + "/other.animgraph.json") && graph.NamesOf("montage") == QStringList{ "combo", "sword_combo" } && graph.UsedSlots().isEmpty();
        const bool known2 = QTest::qWaitFor([&] { return graph.IsRunning() && graph.MontageNow("combo"); }, 15000);
        d.Settle();
        d.Shot("9_other_graph");
        Check(child && other && known2 && graph.Mistakes().isEmpty(), "montage_shared", QString("a child graph has it: %1; an empty graph for the model too: %2, and in the game: %3").arg(child).arg(other).arg(known2));

        CheckSlots(d, folder);

        graph.Open(path);
        (void)QTest::qWaitFor([&] { return graph.IsRunning() && graph.MontageNow("combo"); }, 15000);
        graph.RemoveFile({ {}, {}, {}, "combo" });
        const bool gone = QTest::qWaitFor([&] { return graph.IsRunning() && !graph.MontageNow("combo"); }, 5000) && !graph.MontageNow("combo") && stored("combo").is_object();
        graph.Undo();
        const bool undone = graph.MontageAt("combo") && !graph.IsChanged();
        graph.Redo();
        Check(gone && undone && graph.Save(&error) && stored("combo").is_null() && stored("sword_combo").is_object() && !graph.IsChanged(), "montage_deleted", QString("the game does not know it before it is saved: %1; undone it is there: %2 %3").arg(gone).arg(undone).arg(error));
        d.work.File().SetClip("sword_kick", clipBefore);
    }

    // The list of slots: made, named, changed everywhere at once, and not taken away while something needs them.
    void CheckSlots(Driver& d, const QString& folder)
    {
        MainWindow& window = d.window;
        GraphEdit& graph = window.Graph();
        GraphDriver g{ d, graph, window.GraphPage()->Canvas() };
        const auto runs = [&] { return QTest::qWaitFor([&] { return graph.IsRunning() && !graph.Clips().empty(); }, 15000); };
        const auto said = [&](auto run) {
            QString message;
            const auto heard = QObject::connect(&graph, &GraphEdit::Said, &graph, [&](const QString& text) { message = text; });
            run();
            QObject::disconnect(heard);
            return message;
        };
        const auto list = [&]() -> QListWidget* {
            for (QListWidget* each : window.GraphPage()->findChildren<QListWidget*>()) if (each->isVisible() && !each->findItems("Arms", Qt::MatchExactly).isEmpty() && each->findItems("Pose", Qt::MatchExactly).isEmpty()) return each;
            return nullptr;
        };
        const auto typed = [&](const QString& text) {
            for (QLineEdit* each : window.GraphPage()->findChildren<QLineEdit*>())
                if (each->isVisible() && each->text() == "Slot") { each->selectAll(); QTest::keyClicks(each, text); QTest::keyClick(each, Qt::Key_Return); QTest::qWait(100); return true; }
            return false;
        };

        // A slot leads to its node; a new one is named where it stands.
        graph.Open(folder + "/guard.animgraph.json");
        if (!runs()) { Check(false, "slots", "the graph does not run"); return; }
        d.Settle();
        QListWidget* names = list();
        if (names) QTest::mouseClick(names->viewport(), Qt::LeftButton, {}, names->visualItemRect(names->item(1)).center());
        QTest::qWait(60);
        const bool leads = graph.Shown().function == "Arms" && graph.Selected().size() == 1 && Text(*graph.ObjectOf(graph.Shown(), graph.Selected().first()), "name") == "Arms";
        QTest::mouseClick(d.Button("Add a slot"), Qt::LeftButton);
        QTest::qWait(60);
        const bool made = typed("Face") && graph.NamesOf("slot") == QStringList{ "Action", "Arms", "Task", "Face" } && graph.UsedSlots().size() == 3;
        g.Settle();
        d.Shot("10_slots");
        Check(names && leads && made && graph.IsChanged() && graph.Mistakes().isEmpty(), "slots_list", QString("a click shows its node: %1; the slots are %2").arg(leads).arg(graph.NamesOf("slot").join(", ")));

        // A montage may be for a slot that only other graphs have.
        graph.Show({ {}, {}, {}, "combo" });
        g.Settle();
        if (auto* pick = g.InPanel<PickButton>("Slot")) QTest::mouseClick(pick, Qt::LeftButton);
        QTest::qWait(80);
        d.ShotPopup("11_slot_of_montage");
        const QWidget* popup = QApplication::activePopupWidget();
        if (const auto* entries = popup ? popup->findChild<QListWidget*>() : nullptr; entries && !entries->findItems("Face", Qt::MatchExactly).isEmpty())
            QTest::mouseClick(entries->viewport(), Qt::LeftButton, {}, entries->visualItemRect(entries->findItems("Face", Qt::MatchExactly).first()).center());
        QTest::qWait(60);
        g.Settle();
        Check(Text(*graph.MontageAt("combo"), "slot") == "Face" && !graph.HasSlot() && graph.IsAlone() && graph.Mistakes().isEmpty(), "slots_montage", QString("played in %1, which this graph has no node for: %2; mistakes: %3").arg(Text(*graph.MontageAt("combo"), "slot")).arg(!graph.HasSlot()).arg(graph.Mistakes().size()));

        // Another name goes everywhere: to the node, the montages and the expressions; and the game goes on.
        graph.Show({});
        const Json gazed = *graph.At(*graph.NodeAt({}, "n_gaze"), "weight");
        graph.RenameSlot("Action", "Body");
        g.Settle();
        d.Settle();
        QTest::qWait(300);
        graph.PlayMontage("Body", "sword_combo");
        QTest::qWait(300);
        const Json slots_ = d.Ask("graphNow").value("slots", Json::object());
        const bool everywhere = Text(*graph.NodeAt({}, "n_action"), "name") == "Body" && Text(*graph.At(*graph.NodeAt({}, "n_gaze"), "weight")) == "not Playing(\"Body\")" && Text(*graph.MontageAt("sword_combo"), "slot") == "Body" && slots_.contains("Body") && !slots_.contains("Action");
        const bool clean = graph.Mistakes().isEmpty();
        graph.Undo();
        Check(everywhere && clean && *graph.At(*graph.NodeAt({}, "n_gaze"), "weight") == gazed && graph.NamesOf("slot").contains("Action"), "slots_rename", QString("the node, the expression, the montage and the game have it: %1; mistakes: %2").arg(everywhere).arg(!clean));

        // Taken away only when nothing is played there.
        const QString used = said([&] { graph.RemoveSlot("Action"); }), byMontage = said([&] { graph.RemoveSlot("Face"); });
        graph.Undo();
        const QString silent = said([&] { graph.RemoveSlot("Face"); });
        Check(used.contains("this graph") && used.contains("sword_combo") && byMontage.contains("combo") && silent.isEmpty() && !graph.NamesOf("slot").contains("Face"), "slots_remove", used + "; " + byMontage);

        // In a child the nodes are the parent's; a slot of another graph is not renamed from here.
        window.NewGraph(folder + "/slots.animgraph.json");
        (void)runs();
        graph.AddNode("Slot", {}, { { "name", "Task" } });
        QString error;
        graph.Save(&error);
        graph.Open(folder + "/guard_alert.animgraph.json");
        const QString inChild = said([&] { graph.RenameSlot("Action", "Body"); });
        graph.Open(folder + "/guard.animgraph.json");
        (void)runs();
        const QString others = said([&] { graph.RenameSlot("Task", "Work"); });
        graph.Undo();
        Check(inChild.contains("guard") && others.contains("slots") && !others.contains("guard_alert") && !graph.IsChanged(), "slots_others", inChild + "; " + others);

        // One that no list has is a mistake with a way out.
        graph.Set({}, { { GraphEdit::Item::Kind::Node, "n_action" } }, "name", "Actoin");
        const bool told = QTest::qWaitFor([&] { return std::any_of(graph.Mistakes().begin(), graph.Mistakes().end(), [](const GraphEdit::Mistake& each) { return each.message.contains("Did you mean \"Action\""); }); }, 5000);
        graph.Undo();
        Check(told, "slots_mistake", "a name that is not in the list is told");
        g.Settle();
    }

    // A child graph: the parent's nodes with values of its own. Its file has only those.
    void CheckChild(Driver& d, const QString& folder)
    {
        MainWindow& window = d.window;
        GraphEdit& graph = window.Graph();
        GraphCanvas* canvas = window.GraphPage()->Canvas();
        GraphDriver g{ d, graph, canvas };
        const QString parent = folder + "/guard.animgraph.json", path = folder + "/child.animgraph.json", below = folder + "/grandchild.animgraph.json";
        const auto runs = [&] { return QTest::qWaitFor([&] { return graph.IsRunning() && !graph.Clips().empty(); }, 15000); };
        const auto file = [&](const QString& of) { return Json::parse(ReadAll(of).toStdString(), nullptr, false); };
        const auto save = [&] { d.Key(QKeySequence::Save); QTest::qWait(60); };
        const auto labels = [&] { QStringList all; for (QLabel* each : window.GraphPage()->findChildren<QLabel*>()) if (each->isVisible()) all.push_back(each->text()); return all; };
        const auto said = [&](auto run) {
            QString message;
            const auto heard = QObject::connect(&graph, &GraphEdit::Said, &graph, [&](const QString& text) { message = text; });
            run();
            QObject::disconnect(heard);
            return message;
        };
        const GraphEdit::View arms{ "Arms", {}, {} }, machine{ {}, { "n_move" }, {} };
        window.ShowScreen(Workspace::Screen::Graph);
        window.Open(parent);
        if (!runs()) { Check(false, "child", "the graph does not run"); return; }
        const Json whole = graph.Root();

        // The example that is there.
        const bool alert = window.Open(folder + "/guard_alert.animgraph.json") && runs();
        d.Settle();
        Check(alert && graph.Changes().size() == 3 && graph.Mistakes().isEmpty() && !graph.IsChanged(), "child_example", QString("guard_alert runs with %1 changes and %2 mistakes").arg(graph.Changes().size()).arg(graph.Mistakes().size()));
        window.Open(parent);
        (void)runs();

        // Made: the same as the parent, and a file that only names it.
        const bool made = window.NewGraph(path, parent) && runs();
        d.Settle();
        d.Shot("1_new");
        Check(made && graph.IsChild() && graph.ParentPath() == parent && graph.Root() == whole && file(path) == Json({ { "parent", "guard.animgraph.json" } }) && !graph.IsChanged() && graph.Mistakes().isEmpty() && labels().contains("none yet"),
            "child_new", QString::fromStdString(file(path).dump()));

        // Values are changed as anywhere, in the panel and on the canvas; the file has these alone.
        g.Click(canvas->PointOf("n_gaze"));
        QTest::qWait(60);
        NumberField* limit = g.InPanel<NumberField>("Yaw");
        const Json was = g.Value("n_gaze", "yawLimit");
        if (limit) d.Type(limit, "42");
        QTest::qWait(80);
        graph.Show(arms);
        graph.Set(arms, { { Part::Node, "n_hold" } }, "clip", "pistol_idle");
        graph.Set(machine, { { Part::Arrow, QString(), 2 } }, "time", 0.1);
        save();
        const Json expected = { { "parent", "guard.animgraph.json" }, { "nodes", { { "n_gaze", { { "yawLimit", 42 } } }, { "n_move", { { "arrows.Stand+Scared>Crouch.time", 0.1 } } } } },
            { "functions", { { "Arms", { { "n_hold", { { "clip", "pistol_idle" } } } } } } } };
        Check(limit && file(path) == expected && graph.Changes().size() == 3 && !graph.IsChanged(), "child_values", QString("%1 changes; the file: %2").arg(graph.Changes().size()).arg(QString::fromStdString(file(path).dump())));

        // The game runs it with them.
        d.Settle();
        graph.SetVariable("weapon", "Held");
        QTest::qWait(700);
        const Json now = g.Now();
        const std::string clip = now.contains("nodes") && now["nodes"].contains("n_arms/n_hold") ? now["nodes"]["n_arms/n_hold"].value("now", Json::object()).value("Clip", std::string()) : std::string();
        Check(clip == "pistol_idle", "child_runs", QString("the arms play '%1'").arg(QString::fromStdString(clip)));

        // Where it differs is marked: the node, and what it is in.
        const bool marks = graph.HasOwn({}, "n_gaze") && graph.HasOwn({}, "n_move") && graph.HasOwn({}, "n_arms") && graph.HasOwn(machine, "#2") && graph.HasOwn(arms, "n_hold") && !graph.HasOwn({}, "n_layer") && !graph.HasOwn(machine, "#0") && !graph.HasOwn(arms, "n_aim");
        graph.Show({});
        graph.Select({});
        QTest::qWait(100);
        const bool listed = labels().contains("Parent") && labels().contains("Made with");
        d.Settle();
        d.Shot("2_changes");
        graph.Show(machine);
        graph.Select({ { Part::Arrow, QString(), 2 } });
        d.Settle();
        d.Shot("3_machine");
        const bool noEnds = !labels().contains("From") && !labels().contains("To");
        graph.Show({});
        graph.Select({ { Part::Node, "n_gaze" } });
        d.Settle();
        d.Shot("4_node");
        Check(marks && listed && noEnds, "child_marks", QString("marked right: %1; listed: %2; the ends of an arrow are no rows: %3").arg(marks ? "yes" : "no", listed ? "yes" : "no", noEnds ? "yes" : "no"));

        // The nodes are the parent's: nothing is moved, wired, added or taken out, and it says why.
        const Json before = graph.Root();
        graph.Show({});
        graph.Select({});
        QTest::qWait(60);
        const QPoint gaze = canvas->PointOf("n_gaze");
        QStringList told;
        told << said([&] { g.Drag(gaze, gaze + QPoint(80, 40)); });
        told << said([&] { const QPoint pin = canvas->PinOf("n_gaze", "pose"); g.Drag(pin, pin + QPoint(-60, 120)); });
        d.ClosePopup();
        graph.Select({ { Part::Node, "n_gaze" } });
        told << said([&] { d.Key(Qt::Key_Delete); });
        told << said([&] { d.Key(QKeySequence(Qt::CTRL | Qt::Key_D)); });
        told << said([&] { graph.Connect("n_move", QString(), { "n_gaze", "pose" }); });
        told << said([&] { graph.Copy(); graph.Paste(QPointF(0, 300)); });
        told << said([&] { graph.AddNode("PlayClip", QPointF()); });
        told << said([&] { graph.AddVariable("float"); });
        told << said([&] { graph.RemoveFunction("Arms"); });
        told << said([&] { graph.Show(machine); const QPoint state = canvas->PointOf("Stand"); g.Drag(state, state + QPoint(50, 50)); });
        told << said([&] { graph.AddArrow("Crouch", "Scared"); });
        const bool alike = std::all_of(told.begin(), told.end(), [](const QString& each) { return each == "The nodes are those of guard. Open it to change them"; });
        const bool hidden = !d.Button("Add a variable");
        Check(alike && hidden && graph.Root() == before && !graph.IsChanged(), "child_fixed", QString("%1 of %2 say why; nothing changed: %3; no way to add a variable: %4").arg(told.count("The nodes are those of guard. Open it to change them")).arg(told.size()).arg(graph.Root() == before ? "yes" : "no", hidden ? "yes" : "no"));

        // Back to the parent's, with the button in the list of changes, and undone.
        graph.Show({});
        graph.Select({});
        QTest::qWait(100);
        QAbstractButton* back = d.Button("Back to that of guard");
        const int count = int(graph.Changes().size());
        if (back) QTest::mouseClick(back, Qt::LeftButton);
        QTest::qWait(80);
        const int fewer = int(graph.Changes().size());
        graph.Undo();
        const int again = int(graph.Changes().size());
        graph.Reset({}, { { Part::Node, "n_gaze" } }, "yawLimit");
        const bool reset = g.Value("n_gaze", "yawLimit") == was && !graph.HasOwn({}, "n_gaze");
        graph.Undo();
        const Json shown = graph.Root();
        for (QAbstractButton* each : window.GraphPage()->findChildren<QAbstractButton*>()) if (each->isVisible() && each->text() == "guard") { QTest::mouseClick(each, Qt::LeftButton); break; }
        QTest::qWait(60);
        d.ShotPopup("7_parents");
        d.ClosePopup();
        Check(back && graph.Root() == shown && fewer == count - 1 && again == count && reset && graph.Root() == before, "child_reset", QString("%1 changes, %2 after a click, %3 when undone").arg(count).arg(fewer).arg(again));

        // A function is overridden, with the button beside the list. It starts as a call to the parent's and is then edited like in any graph.
        {
            const auto tree = [&] { QStringList names; for (const GraphEdit::Row& row : graph.Tree()) if (row.depth == 0) names.push_back(row.name); return names; };
            const auto button = [&] { return d.Button("Override"); };
            graph.Show(arms);
            QTest::qWait(60);
            const QString why = said([&] { graph.AddNode("PlayClip", QPointF()); });
            const bool none = !tree().contains("Arms") && button() && button()->isEnabled();
            d.Shot("8_function");
            graph.Show({});
            if (button()) QTest::mouseClick(button(), Qt::LeftButton);
            QTest::qWait(80);
            d.ShotPopup("8_functions");
            const bool offered = g.Rows() == QStringList{ "Arms" };
            QString told;
            told = said([&] { g.ClickRow("Arms"); });
            const Json start = graph.Root()["functions"]["Arms"];
            const bool open = graph.Overrides("Arms") && graph.Shown() == arms && !graph.IsFixed(arms) && graph.IsFixed({}) && tree().contains("Arms") && button() && !button()->isEnabled();
            const bool calls = start["nodes"].size() == 1 && Text(start["nodes"][0], "type") == "Parent" && Text(start, "output") == "n_parent" && graph.TitleOf(start["nodes"][0]) == "Parent: Arms";
            (void)runs();
            graph.SetVariable("weapon", "Held");
            QTest::qWait(500);
            Json played = g.Now();
            const bool as = played.contains("nodes") && played["nodes"].contains("n_arms/n_parent/n_hold") && played["nodes"].contains("n_arms/n_parent");
            d.Settle();
            canvas->ShowAll();
            d.Shot("9_override");

            graph.Move({ { Part::Node, "n_parent" } }, QPointF(-200, 26), "x");
            const QString added = graph.AddNode("PlayClip", QPointF(20, -60), { { "clip", "sword_idle" } }), pick = graph.AddNode("BlendByBool", QPointF(250, 0), { { "value", "blocking" } });
            const bool wired = graph.Connect("n_parent", QString(), { pick, "whenFalse" }) && graph.Connect(added, QString(), { pick, "whenTrue" }) && graph.Connect(pick, QString(), {});
            graph.Set(arms, { { Part::Node, added } }, "rate", 2);
            graph.Reset(arms, { { Part::Node, added } }, "rate");              // here the default, there is none of the parent
            const bool plain = !graph.NodeAt(arms, added)->contains("rate");
            const QString stays = said([&] { graph.Show({}); graph.AddNode("PlayClip", QPointF()); graph.Show(arms); });
            // The call can be deleted, and put there again from the list of nodes. Outside of an override it has no place.
            graph.Remove({ { Part::Node, "n_parent" } });
            const bool cut = !graph.NodeAt(arms, "n_parent") && !graph.NodeAt(arms, pick)->contains("whenFalse");
            graph.Undo();
            g.Settle();
            g.Open(canvas->rect().bottomRight() - QPoint(300, 60));
            g.Take("Parent");
            const QString again = graph.Selected().size() == 1 ? graph.Selected().first().id : QString();
            const Json* second = graph.NodeAt(arms, again);
            const bool placed = second && again != "n_parent" && Text(*second, "type") == "Parent";
            const QString put = again + " " + (second ? Text(*second, "type") : QString("none"));
            graph.Undo();
            save();
            (void)runs();
            graph.SetVariable("weapon", "Held");
            graph.SetVariable("blocking", true);
            QTest::qWait(700);
            played = g.Now();
            const bool plays = played.contains("nodes") && played["nodes"].contains("n_arms/" + added.toStdString());
            graph.SetVariable("blocking", false);
            QTest::qWait(500);
            const Json written = file(path)["functions"]["Arms"], own = graph.Root()["functions"]["Arms"];
            const bool saved = written.contains("nodes") && written["nodes"].is_array() && !written.contains("overrides") && !written.contains("parent") && file(path)["nodes"] == expected["nodes"] && written["nodes"] == own["nodes"];
            g.Click(canvas->PointOf("n_parent"));
            d.Settle();
            canvas->ShowAll();
            d.Shot("9_wired");
            QString trouble;
            const bool same = graph.Reload(&trouble) && graph.Root()["functions"]["Arms"] == own && graph.Overrides("Arms") && !graph.IsChanged();
            graph.Show({});
            graph.Select({});
            QTest::qWait(80);
            d.Settle();
            d.Shot("10_listed");
            const bool listed = std::any_of(graph.Changes().begin(), graph.Changes().end(), [](const GraphEdit::Own& each) { return each.detail == "Overridden" && each.title == "Arms"; });
            const bool marked = graph.HasOwn({}, "n_arms");
            const GraphEdit::Own change = *std::find_if(graph.Changes().begin(), graph.Changes().end(), [](const GraphEdit::Own& each) { return each.detail == "Overridden"; });
            graph.Reset(change);
            const bool theirs = !graph.Overrides("Arms") && !tree().contains("Arms") && graph.Root()["functions"]["Arms"] == whole["functions"]["Arms"];
            graph.Undo();
            const bool undone = graph.Overrides("Arms");
            // The function opens in the parent with a double click on the call, and Back returns.
            graph.Show(arms);
            g.Settle();
            g.Open(canvas->PointOf("n_parent"));
            const QString opened = graph.Path() + " " + graph.Shown().Key() + " " + QString::number(graph.Selected().size());
            const bool there = runs() && graph.Path() == parent && graph.Shown() == arms;
            window.Travel(true);
            const bool returned = runs() && graph.Path() == path && graph.Shown() == arms;
            // A graph of its own has it like any other function, and the parent's as another one.
            graph.SetParent(QString());
            const Json& functions = graph.Root()["functions"];
            const bool alone = !graph.IsChild() && functions.size() == 2 && functions.contains("Arms base") && functions["Arms base"]["nodes"] == whole["functions"]["Arms"]["nodes"] && !functions["Arms"].contains("overrides") && !functions["Arms"].contains("parent")
                && Text(*graph.NodeAt(arms, "n_parent"), "function") == "Arms base";
            g.Settle();
            const bool right = graph.Mistakes().isEmpty();
            graph.Undo();
            graph.Reset(change);
            graph.Set(arms, { { Part::Node, "n_hold" } }, "clip", "pistol_idle");
            save();
            QStringList bad;
            const auto want = [&bad](bool fine, const QString& what) { if (!fine) bad.push_back(what); };
            want(why.endsWith("or override Arms"), "told why"); want(none, "not in the list before"); want(offered, "offered"); want(open, "opened and in the list"); want(calls, "starts with the call"); want(as, "plays the parent's");
            want(told.contains("without the values"), "told of the values"); want(wired, "wired"); want(plain, "default"); want(stays == "The nodes are those of guard. Open it to change them", "others stay"); want(cut, "call deleted"); want(placed, "call placed: " + put);
            want(plays, "plays"); want(saved, "saved"); want(same, "read again"); want(listed, "listed"); want(marked, "marked"); want(theirs, "the parent's again"); want(undone, "undone"); want(there, "opens in the parent: " + opened); want(returned, "back"); want(alone, "alone"); want(right, "alone without mistakes");
            want(file(path) == expected, "the file as before");
            Check(bad.isEmpty(), "child_override", bad.isEmpty() ? QString("picked with the button, calls the parent's, is edited, saved and taken back") : "not: " + bad.join(", ") + "; " + QString::fromStdString(written.dump()));
        }

        // A variable keeps everything but its default.
        graph.Select({ { Part::Variable, "gazeYaw" } });
        QTest::qWait(60);
        const QStringList rows = labels();
        graph.Set({}, { { Part::Variable, "gazeYaw" } }, "default", 15);
        const Json* variable = graph.Variable("gazeYaw");
        save();
        Check(rows.contains("Default") && !rows.contains("Unit") && !rows.contains("Type") && variable && (*variable)["default"] == 15 && file(path).value("variables", Json()) == Json({ { "gazeYaw", 15 } }), "child_variable", QString::fromStdString(file(path).value("variables", Json()).dump()));

        // A child of the child, and the way between them.
        const bool second = window.NewGraph(below, path) && runs() && graph.Changes().isEmpty() && Text(*graph.NodeAt(arms, "n_hold"), "clip") == "pistol_idle";
        graph.Set({}, { { Part::Node, "n_gaze" } }, "yawLimit", 20);
        save();
        const bool two = file(below) == Json({ { "parent", "child.animgraph.json" }, { "nodes", { { "n_gaze", { { "yawLimit", 20 } } } } } });
        graph.Select({});
        QTest::qWait(60);
        if (QAbstractButton* open = d.Button("Open the parent")) QTest::mouseClick(open, Qt::LeftButton);
        const bool up = runs() && graph.Path() == path && graph.Children() == QStringList{ below };
        d.Settle();
        d.Shot("5_middle");
        window.Travel(true);
        const bool returned = runs() && graph.Path() == below;
        const QString circle = [&] { window.Open(path); (void)runs(); return said([&] { graph.SetParent(below); }); }();
        Check(second && two && up && returned && circle.contains("has child as a parent") && graph.ParentPath() == parent, "child_of_child", QString("made: %1; its file: %2; to the parent: %3; back: %4; a circle: '%5'").arg(second ? "yes" : "no", QString::fromStdString(file(below).dump()), up ? "yes" : "no", returned ? "yes" : "no", circle));

        // The parent changes: the child has it too. What fits nothing any more is told, kept, and can be forgotten.
        window.Open(parent);
        (void)runs();
        graph.Set({}, { { Part::Node, "n_gaze" } }, "fade", 0.7);
        graph.Show(arms);
        graph.Remove({ { Part::Node, "n_hold" } });
        save();
        window.Open(path);
        (void)runs();
        d.Settle();
        const bool came = g.Value("n_gaze", "fade") == 0.7 && g.Value("n_gaze", "yawLimit") == 42;
        QString lost;
        for (const GraphEdit::Mistake& mistake : graph.Mistakes()) if (mistake.field == "changes") lost += mistake.message + "; ";
        graph.Select({});
        QTest::qWait(60);
        d.Shot("6_lost");
        graph.Set({}, { { Part::Node, "n_gaze" } }, "yawLimit", 43);
        save();
        const bool kept = file(path)["functions"]["Arms"].contains("n_hold");
        for (const GraphEdit::Own& own : QList<GraphEdit::Own>(graph.Changes())) if (own.lost >= 0) { graph.Reset(own); break; }
        save();
        d.Settle();
        const bool forgotten = !file(path).contains("functions") && graph.Mistakes().isEmpty();
        Check(came && !lost.isEmpty() && kept && forgotten, "child_parent_changes", QString("the parent's new value is there: %1; lost: %2 kept in the file: %3; forgotten: %4").arg(came ? "yes" : "no", lost, kept ? "yes" : "no", forgotten ? "yes" : "no"));

        // A blend space of the parent's folder: changed here, it is the child's own.
        QDir().mkpath(folder + "/other");
        const QString apart = folder + "/other/apart.animgraph.json", space = folder + "/other/walk_run.blendspace.json";
        const bool apartRuns = window.NewGraph(apart, parent) && runs() && graph.Mistakes().isEmpty() && graph.ComesFromParent({ {}, {}, "walk_run" });
        graph.Set({ {}, {}, "walk_run" }, { { Part::Output } }, "x.max", 2.5);
        save();
        const bool written = QFile::exists(space) && !QFile::exists(folder + "/other/crouch_walk.blendspace.json") && graph.ReplacesParents({ {}, {}, "walk_run" }) && graph.Changes().size() == 1;
        graph.Reset(graph.Changes().value(0));
        save();
        Check(apartRuns && written && !QFile::exists(space) && !graph.IsChanged() && graph.ComesFromParent({ {}, {}, "walk_run" }), "child_blend_space", QString("in another folder it has the parent's: %1; its own when changed: %2; gone again: %3").arg(apartRuns ? "yes" : "no", written ? "yes" : "no", QFile::exists(space) ? "no" : "yes"));

        // Without a parent: a graph of its own with everything in it.
        window.Open(path);
        (void)runs();
        const Json merged = graph.Root();
        graph.SetParent(QString());
        const bool free = !graph.IsChild() && graph.Root() == merged && !graph.AddNode("PlayClip", QPointF(0, 500)).isEmpty();
        graph.Undo();
        save();
        const bool own = file(path) == merged && !file(path).contains("parent");
        graph.Undo();
        const bool undone = graph.IsChild() && graph.ParentPath() == parent;
        save();
        d.Settle();
        Check(free && own && undone && file(path).contains("parent") && graph.Mistakes().isEmpty(), "child_detached", QString("on its own: %1; written whole: %2; undone: %3").arg(free ? "yes" : "no", own ? "yes" : "no", undone ? "yes" : "no"));
        graph.Set({}, { { Part::Variable, "gazeYaw" } }, "default", 0);
        save();

        // A function with poses that go into it; a child has the same ones.
        {
            const QString leaned = folder + "/leaned.animgraph.json", lower = folder + "/leaned_child.animgraph.json";
            const bool fresh = window.NewGraph(leaned) && runs();
            const QString walk = graph.AddNode("PlayClip", QPointF(-300, 0), { { "clip", "walk" } }), idle = graph.AddNode("PlayClip", QPointF(-300, 90), { { "clip", "idle" } });
            const QString name = graph.AddFunction("Lean");
            const GraphEdit::View lean{ name, {}, {} };
            const QString call = graph.AddNode("Function", QPointF(-60, 0), { { "function", name.toStdString() } });
            graph.Move({ { Part::Output } }, QPointF(160, 0), "x");
            graph.Show(lean);
            canvas->ShowAll();
            g.Settle();
            g.Open(canvas->rect().bottomRight() - QPoint(300, 60));
            g.Take("Input");
            const QString first = graph.Selected().value(0).id;
            const QString other = graph.AddNode("Input", QPointF(-200, 90)), turn = graph.AddNode("TurnChain", QPointF(0, 0), { { "bones", Json::array({ { { "bone", "spine_02" } } }) }, { "yaw", 40 }, { "yawLimit", 90 } }), blend = graph.AddNode("BlendByBool", QPointF(200, 0));
            graph.Set(lean, { { Part::Node, first } }, "at", { -200, 0 });
            graph.Move({ { Part::Output } }, QPointF(420, 0), "x");
            const bool names = graph.InputsOf(name) == QStringList{ "Pose", "Pose 2" };
            graph.Connect(first, QString(), { turn, "pose" });
            graph.Connect(turn, QString(), { blend, "whenFalse" });
            graph.Connect(other, QString(), { blend, "whenTrue" });
            graph.Connect(blend, QString(), {});
            graph.Set(lean, { { Part::Node, blend } }, "value", false);
            graph.Show({});
            graph.Connect(call, QString(), {});
            g.Settle();
            canvas->ShowAll();
            // With the mouse, from the clip to the pin of the function.
            g.Drag(canvas->PinOf(walk, QString()), canvas->PinOf(call, "inputs.Pose"));
            g.Drag(canvas->PinOf(idle, QString()), canvas->PinOf(call, "inputs.Pose 2"));
            const Json given = (*graph.NodeAt({}, call))["inputs"];
            const bool wired = given == Json({ { "Pose", walk.toStdString() }, { "Pose 2", idle.toStdString() } });
            graph.RenameInput(name, "Pose 2", "Rest");
            const bool renamed = graph.InputsOf(name) == QStringList{ "Pose", "Rest" } && Text((*graph.NodeAt({}, call))["inputs"], "Rest") == idle;
            const bool circle = graph.WouldCircle(call, call) && !graph.Connect(call, QString(), { call, "inputs.Pose" });
            save();
            (void)runs();
            QTest::qWait(300);
            const Json played = g.Now();
            const bool plays = fresh && played.contains("nodes") && played["nodes"].contains(walk.toStdString()) && played["nodes"].contains(call.toStdString() + "/" + turn.toStdString()) && graph.Mistakes().isEmpty();
            g.Click(canvas->PointOf(call));
            d.Settle();
            canvas->ShowAll();
            d.Shot("11_call");
            graph.Show(lean);
            g.Settle();
            canvas->ShowAll();
            g.Click(canvas->PointOf(first));
            d.Settle();
            d.Shot("12_inputs");

            // Without the input nothing goes in there; without the function the wire goes on.
            graph.Remove({ { Part::Node, other } });
            const bool gone = !(*graph.NodeAt({}, call))["inputs"].contains("Rest") && graph.InputsOf(name) == QStringList{ "Pose" };
            graph.Show({});
            graph.Remove({ { Part::Node, call } });
            const bool through = Text(*graph.GraphAt({}), "output") == walk;
            graph.Undo();
            graph.Undo();
            save();

            const bool below = window.NewGraph(lower, leaned) && runs();
            graph.Override(name);
            graph.Show(lean);
            const QString kept = said([&] { graph.Remove({ { Part::Node, "n_input" } }); });
            const QString fixed = said([&] { graph.RenameInput(name, "Pose", "Other"); });
            const Json body = graph.Root()["functions"][name.toStdString()];
            const bool both = body["nodes"].size() == 3 && body["nodes"][2]["inputs"] == Json({ { "Pose", "n_input" }, { "Rest", "n_input2" } }) && graph.InputsOf(name) == QStringList{ "Pose", "Rest" };
            save();
            (void)runs();
            QTest::qWait(300);
            const Json now = g.Now();
            const bool same = below && now.contains("nodes") && now["nodes"].contains(call.toStdString() + "/n_parent/" + turn.toStdString()) && graph.Mistakes().isEmpty();
            graph.Select({});
            g.Settle();
            canvas->ShowAll();
            d.Settle();
            d.Shot("13_both");
            QStringList bad;
            const auto want = [&bad](bool fine, const QString& what) { if (!fine) bad.push_back(what); };
            want(names, "names"); want(wired, "wired"); want(renamed, "renamed"); want(circle, "circle"); want(plays, "plays"); want(gone, "input removed"); want(through, "wired through"); want(kept == "Lean has the inputs that it has in leaned", "input stays"); want(fixed == kept, "name stays");
            want(both, "an override has them"); want(same, "calls the parent's");
            Check(bad.isEmpty(), "function_inputs", bad.isEmpty() ? QString("placed, wired with the mouse, renamed, removed, and the same in an override") : "not: " + bad.join(", ") + "; " + QString::fromStdString(given.dump() + body.dump()) + kept);
        }

        // And with values: made from a pin, given a type in the panel, read by wire and by name, set and wired where it is called.
        {
            const QString aimed = folder + "/aimed.animgraph.json", lower = folder + "/aimed_child.animgraph.json";
            QStringList bad;
            const auto want = [&bad](bool fine, const QString& what) { if (!fine) bad.push_back(what); };
            const auto text = [](const Json* json) { return json ? QString::fromStdString(json->dump()) : QString("nothing"); };
            want(window.NewGraph(aimed) && runs(), "opens");
            graph.RenameVariable(graph.AddVariable("float"), "look");
            const QString weapon = graph.AddVariable("enum");
            graph.RenameVariable(weapon, "weapon");
            graph.RenameEntry("weapon", 1, "Rifle");
            const QString idle = graph.AddNode("PlayClip", QPointF(-300, 0), { { "clip", "idle" } });
            const QString name = graph.AddFunction("Aim");
            const GraphEdit::View aim{ name, {}, {} };
            const QString call = graph.AddNode("Function", QPointF(-60, 0), { { "function", name.toStdString() } });
            graph.Connect(call, QString(), {});
            graph.Move({ { Part::Output } }, QPointF(200, 0), "x");
            graph.Show(aim);
            const QString pose = graph.AddNode("Input", QPointF(-260, 0)), turn = graph.AddNode("TurnChain", QPointF(0, 0), { { "bones", Json::array({ { { "bone", "spine_02" } } }) }, { "yawLimit", 90 }, { "pitchLimit", 90 } }), blend = graph.AddNode("BlendByBool", QPointF(230, 0));
            graph.Move({ { Part::Output } }, QPointF(460, 0), "x");
            graph.Connect(pose, QString(), { turn, "pose" });
            graph.Connect(turn, QString(), { blend, "whenTrue" });
            graph.Connect(pose, QString(), { blend, "whenFalse" });
            graph.Connect(blend, QString(), {});
            graph.Select({});
            g.Settle();
            canvas->ShowAll();

            // From the pin onto nothing.
            g.Drag(canvas->PinOf(turn, "yaw"), canvas->PinOf(turn, "yaw") + QPoint(-150, 120));
            d.ShotPopup("14_input_offers");
            g.Take("New input");
            const Json wire = g.Value(turn, "yaw");
            const QString yaw = wire.is_object() ? Text(wire, "node") : QString();
            want(!yaw.isEmpty() && g.Value(yaw, "valueType") == "float" && g.Value(yaw, "name") == "yaw", "made from a pin: " + text(graph.NodeAt(aim, yaw)));
            graph.Set(aim, { { Part::Node, turn } }, "pitch", "yaw * 0.5");

            // One that gets its type in the panel.
            const QString held = graph.AddNode("Input", QPointF(-20, 220));
            g.Settle();
            canvas->ShowAll();
            auto* type = g.InPanel<PickButton>("Type");
            want(type, "a row for the type");
            if (type) { QTest::mouseClick(type, Qt::LeftButton); QTest::qWait(60); d.ShotPopup("15_types"); g.ClickRow("enum"); }
            want(g.Value(held, "valueType") == "enum" && g.Value(held, "enum") == "weapon" && g.Value(held, "name") == "choice", "an enum: " + text(graph.NodeAt(aim, held)));
            graph.RenameInput(name, "choice", "held");
            graph.Set(aim, { { Part::Node, blend } }, "value", "held == Rifle");
            g.Settle();
            canvas->ShowAll();
            d.Settle();
            d.Shot("16_input_enum");
            graph.Select({ { Part::Node, yaw } });
            graph.Set(aim, { { Part::Node, yaw } }, "default", 12.0);
            graph.Set(aim, { { Part::Node, yaw } }, "doc", "How far it turns, in degrees");
            g.Settle();
            d.Settle();
            d.Shot("17_input_number");

            // Where it is called: the default, a value, an expression.
            graph.Show({});
            graph.Connect(idle, QString(), { call, "inputs.Pose" });
            graph.Set({}, { { Part::Node, call } }, "inputs.held", "Rifle");
            graph.Select({ { Part::Node, call } });
            const auto angle = [](const Json* now, size_t axis) { return now && now->contains("now") && (*now)["now"].contains("Turned") ? (*now)["now"]["Turned"][axis].get<double>() : -999.0; };
            const auto turned = [&](size_t axis) { g.Settle(); return angle(graph.Now(graph.EngineId(aim, turn)), axis); };
            QTest::qWait(300);
            const double byItself = turned(0), half = turned(1);
            canvas->ShowAll();
            d.Settle();
            d.Shot("18_call_values");
            want(byItself == 12 && half == 6, QString("the default: %1 and %2").arg(byItself).arg(half));
            const QPoint box = canvas->PinOf(call, "inputs.held");
            g.Click(box + QPoint(60, 0));
            const QStringList entries = g.Rows();
            d.ShotPopup("19_entries");
            if (QApplication::activePopupWidget()) QApplication::activePopupWidget()->close();
            want(entries.contains("Rifle") && entries.contains("First"), "the entries on the canvas: " + entries.join(", "));
            auto* number = g.InPanel<NumberField>("yaw");
            want(number, "a number in the panel");
            graph.Set({}, { { Part::Node, call } }, "inputs.yaw", 30);
            QTest::qWait(200);
            const double set = turned(0);
            graph.SetVariable("look", 20.0);
            graph.Set({}, { { Part::Node, call } }, "inputs.yaw", "look * 2");
            QTest::qWait(200);
            const double worked = turned(0);
            want(set == 30 && worked == 40 && graph.Mistakes().isEmpty(), QString("set %1, worked out %2, %3 mistakes").arg(set).arg(worked).arg(graph.Mistakes().size()));

            // Names: in the function, where it is called, and none that is taken.
            const QString asVariable = said([&] { graph.RenameInput(name, "yaw", "look"); }), asInput = said([&] { graph.RenameVariable("look", "yaw"); });
            graph.RenameInput(name, "yaw", "side");
            graph.RenameVariable("look", "aside");
            graph.RenameEntry("weapon", 1, "Shotgun");
            const Json* called = graph.NodeAt({}, call);
            const Json* chain = graph.NodeAt(aim, turn);
            want(!asVariable.isEmpty() && !asInput.isEmpty(), "taken names");
            want((*called)["inputs"] == Json({ { "Pose", idle.toStdString() }, { "held", "Shotgun" }, { "side", "aside * 2" } }) && (*chain)["pitch"] == "side * 0.5" && (*chain)["yaw"] == wire && (*graph.NodeAt(aim, blend))["value"] == "held == Shotgun", "renamed: " + text(called) + text(chain) + text(graph.NodeAt(aim, blend)));
            const QString enumUsed = said([&] { graph.RemoveVariable("weapon"); });
            graph.Show(aim);
            const QString used = said([&] { graph.Remove({ { Part::Node, held } }); });
            want(!enumUsed.isEmpty() && graph.Variable("weapon") && used.contains("held") && graph.NodeAt(aim, held), "what is used stays: " + enumUsed + ", " + used);

            // In a state of the function it is the same input.
            const Json flat = graph.Root();
            const QString machine = graph.AddNode("StateMachine", QPointF(0, 400));
            const GraphEdit::View state{ name, { machine, "State" }, {} };
            graph.Show(state);
            const QString again = graph.AddNode("Input", QPointF(0, 0), { { "name", "side" } });
            graph.RenameInput(name, "side", "around");
            const Json* inState = graph.NodeAt(state, again);
            want(inState && (*inState)["valueType"] == "float" && (*inState)["name"] == "around" && graph.InputsOf(name).size() == 3, "in a state: " + text(inState));
            graph.Show(aim);
            while (graph.CanUndo() && graph.Root() != flat) graph.Undo();
            graph.Show(aim);

            // Typed in the function its name is offered, and coloured like a variable.
            graph.Select({ { Part::Node, turn } });
            g.Settle();
            if (auto* line = g.InPanel<ExpressionLine>("Pitch"))
            {
                line->setFocus();
                line->selectAll();
                QTest::keyClicks(line, "si");
                QTest::qWait(80);
                QWidget* popup = QApplication::activePopupWidget();
                auto* offers = popup ? qobject_cast<QAbstractItemView*>(popup) : nullptr;
                want(offers && offers->model()->index(0, 0).data().toString() == "side", "offered while typing");
                d.ShotPopup("20_typing");
                QTest::keyClick(line, Qt::Key_Escape);
                QTest::keyClick(line, Qt::Key_Escape);
            }
            else want(false, "a line for the pitch");

            // Another type: the call gives nothing any more; back with one step.
            const Json whole = graph.Root();
            graph.Set(aim, { { Part::Node, yaw } }, "valueType", "pose");
            want(!graph.NodeAt(aim, turn)->contains("yaw") && !(*graph.NodeAt({}, call))["inputs"].contains("side"), "another type");
            graph.Undo();
            want(graph.Root() == whole, "undone");
            save();
            graph.Show({});
            want(window.Open(aimed) && runs() && graph.Root() == whole, "the same from the file");

            // A child gives other values, and its override has the same inputs.
            want(window.NewGraph(lower, aimed) && runs(), "a child");
            graph.Set({}, { { Part::Node, call } }, "inputs.side", 15);
            QTest::qWait(300);
            const double own = turned(0);
            want(own == 15 && graph.IsOwn({}, { Part::Node, call }, "inputs.side"), QString("a child's own value: %1").arg(own));
            graph.Override(name);
            graph.Show(aim);
            const Json before = graph.Root()["functions"][name.toStdString()];
            graph.Set(aim, { { Part::Node, "n_parent" } }, "inputs.side", "side + 10");
            save();
            (void)runs();
            QTest::qWait(300);
            g.Settle();
            const Json now = g.Now();
            const std::string inside = call.toStdString() + "/n_parent/" + turn.toStdString();
            const double more = now.contains("nodes") && now["nodes"].contains(inside) ? angle(&now["nodes"][inside], 0) : -999.0;
            want(more == 25 && graph.Mistakes().isEmpty(), QString("an override gives the parent's 10 more: %1, %2 mistakes, %3").arg(more).arg(graph.Mistakes().size()).arg(graph.Mistakes().isEmpty() ? QString() : graph.Mistakes().first().message));
            want(before["nodes"].size() == 4 && graph.FieldsOf(aim, { Part::Node, "n_input" }).empty(), "the inputs of the parent's: " + QString::fromStdString(before.dump()));
            graph.Select({ { Part::Node, "n_parent" } });
            g.Settle();
            canvas->ShowAll();
            d.Settle();
            d.Shot("21_override_values");
            Check(bad.isEmpty(), "function_values", bad.isEmpty() ? QString("made from a pin, typed in the panel, read by wire and name, given, renamed, and the same in a child and its override") : "not: " + bad.join("; "));
        }
    }

    void CheckGraph(Driver& d, const QString& path)
    {
        const QString file = QFileInfo(path).fileName();
        StrayWindows stray;
        d.window.Open(path);
        GraphDriver g{ d, d.window.Graph(), d.window.GraphPage()->Canvas() };
        GraphEdit& graph = g.graph;
        const bool runs = QTest::qWaitFor([&] { return graph.IsRunning() && !graph.NodeTypes().empty(); }, 8000);
        g.Settle();
        Check(runs && graph.Path().endsWith(file) && graph.Mistakes().isEmpty(), "graph_opens", QString("%1: %2 nodes to choose from, %3 variables, %4 mistakes %5").arg(graph.Name()).arg(graph.NodeTypes().size()).arg(graph.Variables().size()).arg(graph.Mistakes().size()).arg(graph.Trouble()));
        if (!runs) { std::printf("%s\n%s\n", d.Ask("api").dump().substr(0, 400).c_str(), d.Ask("graphNow").dump().substr(0, 300).c_str()); return; }
        const Json before = graph.Root();
        const auto same = [&] { return graph.Root() == before; };

        // Selecting and moving.
        g.Click(g.canvas->PointOf("n_gaze"));
        Check(graph.IsSelected({ GraphEdit::Item::Kind::Node, "n_gaze" }), "graph_select", QString("%1 selected").arg(graph.Selected().size()));
        d.Shot("1_pose");
        const Json at = g.Value("n_gaze", "at");
        g.Drag(g.canvas->PointOf("n_gaze"), g.canvas->PointOf("n_gaze") + QPoint(0, 90));
        const Json moved = g.Value("n_gaze", "at");
        d.Key(QKeySequence::Undo);
        Check(moved[1].get<double>() > at[1].get<double>() + 40 && same(), "graph_move", QString("down from %1 to %2, back with one undo: %3").arg(at[1].get<double>()).arg(moved[1].get<double>()).arg(same() ? "yes" : "no"));

        // Wires: cut, drawn again, refused in a circle, taken by a new node.
        g.Click(g.canvas->PinOf("n_action", "pose"), Qt::AltModifier);
        const bool cut = !same() && g.Value("n_action", "pose").is_null();
        g.Drag(g.canvas->PinOf("n_task", ""), g.canvas->PinOf("n_action", "pose"));
        Check(cut && same(), "graph_wire", QString("cut: %1, drawn again: %2").arg(cut ? "yes" : "no", same() ? "yes" : "no"));
        g.Drag(g.canvas->PinOf("n_gaze", ""), g.canvas->PinOf("n_task", "pose"));
        Check(same(), "graph_no_circle", same() ? "a wire back is refused" : "it was drawn");

        g.Drag(g.canvas->PinOf("n_gaze", "yaw"), g.canvas->PinOf("n_gaze", "yaw") + QPoint(-60, 190));
        d.ShotPopup("graph_offers");
        g.Take("Multiply");
        const Json wire = g.Value("n_gaze", "yaw");
        const QString made = wire.is_object() ? Text(wire, "node") : QString();
        if (!made.isEmpty())
        {
            graph.Set(graph.Shown(), { { GraphEdit::Item::Kind::Node, made } }, "a", "gazeYaw");
            graph.Set(graph.Shown(), { { GraphEdit::Item::Kind::Node, made } }, "b", 0.5);
        }
        graph.SetVariable("gazeYaw", 40.0);
        g.Settle();
        const Json* now = graph.Now("n_gaze");
        const QString turned = now ? QString::fromStdString((*now)["now"].dump()) : "nothing";
        const double yaw = now ? Number((*now)["values"], "yaw") : 0;
        graph.Select({ { GraphEdit::Item::Kind::Node, made } });
        g.Settle();
        d.Shot("graph_math");
        Check(yaw == 20 && graph.Mistakes().isEmpty(), "graph_math", QString("gazeYaw 40 times 0.5 from a node gives the yaw %1; it %2").arg(yaw).arg(turned));
        d.Key(QKeySequence::Undo);
        d.Key(QKeySequence::Undo);
        d.Key(QKeySequence::Undo);
        Check(same(), "graph_undo", same() ? "the new node and its wire are one step" : QString::fromStdString(graph.Root().dump()).left(200));

        // The same as text, with a mistake on the way.
        g.Click(g.canvas->PointOf("n_gaze"));
        QTest::qWait(60);
        auto* line = g.InPanel<ExpressionLine>("Yaw");
        const auto write = [&](const QString& text) { if (!line) return; line->setFocus(); line->selectAll(); QTest::keyClicks(line, text); QTest::keyClick(line, Qt::Key_Return); g.Settle(); };
        write("gazeYaw * 0.5");
        now = graph.Now("n_gaze");
        Check(line && now && Number((*now)["values"], "yaw") == 20, "graph_text", QString("typed in the panel: %1, it gives %2").arg(QString::fromStdString(g.Value("n_gaze", "yaw").dump())).arg(now ? Number((*now)["values"], "yaw") : -1));
        line = g.InPanel<ExpressionLine>("Yaw");
        write("gazeYow * 0.5");
        Check(graph.Mistakes().size() == 1, "graph_mistake", graph.Mistakes().isEmpty() ? "none found" : graph.Mistakes().first().message);
        d.Shot("graph_mistake");
        while (graph.CanUndo()) graph.Undo();
        graph.SetVariable("gazeYaw", 0.0);

        // What the game would set.
        graph.SetVariable("weapon", "Aimed");
        graph.SetVariable("moveForward", 1.5);
        graph.SetVariable("speed", 1.5);
        QTest::qWait(700);
        g.Settle();
        // The ground goes by as the two chosen variables say, and stands when none is chosen.
        const auto ground = [&] { QTest::qWait(400); g.Settle(); const Json now = graph.NowAll().value("ground", Json()); return now.is_array() ? QPointF(now[0].get<double>(), now[1].get<double>()) : QPointF(-1, -1); };
        const QPointF moves = ground();
        graph.Select({});
        g.Settle();
        auto* pick = g.InPanel<PickButton>("Forward");
        if (pick) { QTest::mouseClick(pick, Qt::LeftButton); QTest::qWait(80); d.ShotPopup("graph_ground"); d.ClosePopup(); }
        graph.SetRoot("ground", Json());
        const QPointF stands = ground();
        graph.SetRoot("ground", { { "right", "moveForward" } });
        const QPointF aside = ground();
        while (graph.CanUndo()) graph.Undo();
        Check(pick && moves == QPointF(0, 1.5) && stands == QPointF(0, 0) && aside == QPointF(1.5, 0), "graph_ground", QString("by moveForward %1, by none %2, sideways by moveForward %3").arg(moves.y()).arg(stands.y()).arg(aside.x()));
        QTest::qWait(300);
        g.Settle();
        const Json* arms = graph.Now("n_arms/n_turn");
        const Json* layer = graph.Now("n_layer");
        Check(arms && layer && !graph.Now("n_arms/n_hold"), "graph_live", QString("aimed: the aim runs: %1, the held gun: %2").arg(arms ? "yes" : "no", graph.Now("n_arms/n_hold") ? "yes" : "no"));
        g.Click(g.canvas->PointOf("n_layer"));
        g.Settle();
        d.Shot("5_layer");

        // Inside: the function, the state machine, a state, its blend space.
        g.Open(g.canvas->PointOf("n_arms"));
        Check(graph.Shown().function == "Arms", "graph_function", "opened '" + graph.Shown().Key() + "'");
        g.Click(g.canvas->PointOf("n_turn"));
        g.Settle();
        d.Shot("2_arms");
        d.Key(Qt::Key_Backspace);
        g.Open(g.canvas->PointOf("n_move"));
        g.Settle();
        Check(graph.Shown().IsMachine(), "graph_machine", "opened '" + graph.Shown().Key() + "'");
        g.Click(g.canvas->ArrowPoint(0));
        g.Settle();
        d.Shot("3_move");
        const size_t arrows = (*graph.MachineAt(graph.Shown()))["arrows"].size();
        const QPoint scared = g.canvas->PointOf("Scared"), crouch = g.canvas->PointOf("Crouch");
        g.Drag(QPoint(scared.x() - 70, scared.y() + 26), crouch);
        const Json drawn = (*graph.MachineAt(graph.Shown()))["arrows"];
        Check(drawn.size() == arrows + 1 && Text(drawn.back(), "to") == "Crouch" && Text(drawn.back()["from"][0]) == "Scared", "graph_arrow", QString::fromStdString(drawn.back().dump()).simplified().left(160));
        auto* rule = g.InPanel<ExpressionLine>("When");
        d.Shot("graph_new_arrow");
        Check(rule != nullptr, "graph_rule", rule ? "its rule can be typed in the panel" : "the panel has no line for it");
        d.Key(QKeySequence::Undo);

        g.Open(g.canvas->PointOf("Stand"));
        g.Settle();
        g.Click(g.canvas->PointOf("n_walk"));
        g.Settle();
        d.Shot("graph_state");
        g.Open(g.canvas->PointOf("n_walk"));
        g.Settle();
        Check(graph.Shown().space == "walk_run", "graph_space", "opened '" + graph.Shown().Key() + "'");
        g.Click(g.canvas->PointOnField({ 1.5, 2.0 }));
        QTest::qWait(500);
        g.Settle();
        Check(qAbs(graph.ValueOf("moveRight").get<double>() - 1.5) < 0.05 && qAbs(graph.ValueOf("moveForward").get<double>() - 2.0) < 0.05, "graph_place", QString("a click sets moveRight to %1 and moveForward to %2").arg(graph.ValueOf("moveRight").get<double>()).arg(graph.ValueOf("moveForward").get<double>()));
        d.Shot("4_walk_run");
        const Json space = *graph.SpaceAt("walk_run");
        const Json* known = graph.SpaceNow("walk_run");
        const Json run = known ? (*known)["points"][2]["at"] : Json({ 0, 0 });
        const QPointF from(run[0].get<double>(), run[1].get<double>());
        g.Drag(g.canvas->PointOnField(from), g.canvas->PointOnField(from + QPointF(0, 0.5)));
        g.Settle();
        const Json* point = graph.ObjectOf(graph.Shown(), { GraphEdit::Item::Kind::Point, QString(), 2 });
        d.Shot("graph_point");
        Check(point && point->contains("at") && qAbs((*point)["at"][1].get<double>() - from.y() - 0.5) < 0.06, "graph_point", QString("%1 dragged to %2").arg(from.y()).arg(point ? QString::fromStdString(point->dump()).simplified() : "nothing"));

        CheckAxes(g);

        // Saving writes only what changed, and reading it gives the same.
        const QString folder = QFileInfo(graph.Path()).path();
        const QByteArray graphFile = ReadAll(graph.Path()), other = ReadAll(folder + "/crouch_walk.blendspace.json");
        d.Key(QKeySequence::Save);
        QTest::qWait(60);
        const Json written = Json::parse(ReadAll(folder + "/walk_run.blendspace.json").toStdString(), nullptr, false);
        Check(!graph.IsChanged() && written == *graph.SpaceAt("walk_run") && written != space && ReadAll(graph.Path()) == graphFile && ReadAll(folder + "/crouch_walk.blendspace.json") == other, "graph_save", QString("the blend space is written: %1; the graph is left alone: %2").arg(written != space ? "yes" : "no", ReadAll(graph.Path()) == graphFile ? "yes" : "no"));
        d.Key(QKeySequence::Undo);
        d.Key(QKeySequence::Save);

        // The old animator beside it, and back to the other screens.
        graph.Show({});
        if (graph.CanCompare()) graph.SetCompares(true);
        QTest::qWait(500);
        g.Settle();
        d.Shot("graph_beside");
        graph.SetCompares(false);
        d.window.ShowScreen(Workspace::Screen::Clips);
        d.Settle();
        d.window.ShowScreen(Workspace::Screen::Graph);
        const bool again = QTest::qWaitFor([&] { return graph.IsRunning(); }, 5000);
        Check(again && !graph.IsChanged(), "graph_again", again ? "it runs again after the Clips screen" : "it does not run any more");

        // A function and a blend space with names of their own, used in the graph.
        const Json root = graph.Root();
        const QString made1 = graph.AddFunction("Function");
        graph.Show({ made1, {}, {} });
        g.canvas->AddClip("idle", g.canvas->Middle());
        g.Settle();
        graph.RenameFunction(made1, "Legs");
        const QString made2 = graph.AddSpace("blend");
        graph.RenameSpace(made2, "sneak");
        graph.Show({ {}, {}, "sneak" });
        for (const char* clip : { "idle", "walk", "run" }) g.canvas->AddClip(clip, {});
        g.Settle();
        d.Shot("graph_new_space");
        const Json* sneak = graph.SpaceAt("sneak");
        const bool named = graph.Shown().space == "sneak" && sneak && (*sneak)["points"].size() == 3 && !(*sneak)["points"][1]["at"].is_null() && (*sneak)["points"][0]["at"] != (*sneak)["points"][1]["at"] && graph.Root()["functions"].contains("Legs") && !graph.Root()["functions"].contains(made1.toStdString());
        while (graph.CanUndo()) graph.Undo();
        Check(named && graph.Root() == root && !graph.SpaceAt("sneak"), "graph_parts", QString("a function and a blend space made and named: %1, gone again with undo: %2").arg(named ? "yes" : "no", graph.Root() == root && !graph.SpaceAt("sneak") ? "yes" : "no"));
        graph.Show({});
        while (graph.CanUndo()) graph.Undo();

        CheckVariables(g);
        CheckComments(g);
        CheckOtherClips(g);
        CheckTyping(g);
        CheckPlaces(g);
        CheckTravel(g);

        // A graph from nothing: a clip out of the list, one wire, and the character moves.
        const QString fresh = QFileInfo(graph.Path()).path() + "/fresh.animgraph.json";
        d.window.NewGraph(fresh);
        (void)QTest::qWaitFor([&] { return graph.IsRunning(); }, 5000);
        g.Settle();
        d.Shot("graph_empty");
        const QPointF middle = g.canvas->Middle();
        g.canvas->AddClip("walk", QPointF(middle.x() - 320, middle.y()));
        g.Settle();
        const Json& nodes = graph.Root()["graph"]["nodes"];
        const QString walk = nodes.empty() ? QString() : Text(nodes[0], "id");
        g.canvas->ShowAll();
        g.Settle();
        g.Drag(g.canvas->PinOf(walk, ""), g.canvas->PinOf("", ""));
        QTest::qWait(300);
        g.Settle();
        const Json* walks = graph.Now(walk);
        const double weight = walks ? Number(*walks, "weight") : 0;
        d.Shot("graph_new");
        d.Key(QKeySequence::Save);
        QTest::qWait(60);
        const Json file2 = Json::parse(ReadAll(fresh).toStdString(), nullptr, false);
        Check(weight == 1 && graph.Mistakes().isEmpty() && file2 == graph.Root() && !graph.IsChanged(), "graph_new", QString("the clip has a weight of %1, %2 mistakes, saved as %3").arg(weight).arg(graph.Mistakes().size()).arg(QFileInfo(fresh).fileName()));
        Check(stray.seen.isEmpty(), "graph_windows", stray.seen.isEmpty() ? "no part of a panel was a window of its own" : QString("%1 opened: %2").arg(stray.seen.size()).arg(stray.seen.mid(0, 5).join(", ")));
    }

int main(int argc, char** argv)
{
#ifdef Q_OS_WIN
    AddVectoredExceptionHandler(1, SayCrash);
#endif
    QApplication app(argc, argv);
    QTemporaryDir scratch;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, scratch.path());
    app.setApplicationName("Anim Studio Test");
    app.setOrganizationName("AnimStudioTest");
    Theme::Apply(app);

    const QStringList arguments = app.arguments();
    const auto option = [&](const QString& name) { const int at = arguments.indexOf(name); return at > 0 && at + 1 < arguments.size() ? arguments[at + 1] : QString(); };
    const QString only = option("--only"), shots = option("--shots").isEmpty() ? QString() : QDir(option("--shots")).absolutePath();
    if (!shots.isEmpty()) QDir().mkpath(shots);
    const auto wants = [&](const QString& group) { return only.isEmpty() || only == group; };

    QString source;
    for (const Workspace::Model& model : Workspace::FindModels())
        if (model.path.endsWith("StealthAction/GameData/models/npc/base.glb")) source = model.path;
    if (source.isEmpty()) { std::printf("StealthAction is not built, or its models were not found\n"); return 2; }

    const QString model = QFileInfo(source).path() + QString("/anim_studio_test_%1.glb").arg(QCoreApplication::applicationPid());
    const QString meta = model + ".skmm";
    QFile::copy(source, model);
    QFile::copy(source + ".skmm", meta);
    const QByteArray original = ReadAll(meta);

    // The guard's graph, for the copy of the model.
    const QString graphs = source.left(source.indexOf("models/npc/")) + "animations/npc/graph", graphCopy = graphs + QString("_test_%1").arg(QCoreApplication::applicationPid());
    const bool usesGraphs = wants("graph") || wants("files") || wants("additive") || wants("montage") || wants("child") || wants("hold");
    if (usesGraphs)
    {
        QDir().mkpath(graphCopy);
        for (const QFileInfo& file : QDir(graphs).entryInfoList(QDir::Files))
        {
            QFile copy(graphCopy + "/" + file.fileName());
            if (copy.open(QIODevice::WriteOnly)) copy.write(ReadAll(file.filePath()).replace("GameData/models/npc/base.glb", QByteArray("GameData/models/npc/") + QFileInfo(model).fileName().toUtf8()));
        }
    }
    const QString game = source.left(source.indexOf("/GameData/"));
    const QString exe = PreviewHost::Newest(Workspace::Programs(game));

    {
        MainWindow window;
        window.setAttribute(Qt::WA_ShowWithoutActivating);
        window.setWindowFlags(Qt::Tool | Qt::FramelessWindowHint | Qt::WindowDoesNotAcceptFocus);
        window.setGeometry(-6000, 0, 1920, 1080);
        window.show();

        QElapsedTimer clock;
        clock.start();
        window.OpenFromArguments({ QString(), model });
        Driver d{ window, window.Work(), window.findChild<ModelView*>(), shots };
        const bool shown = QTest::qWaitFor([&] { return d.work.IsShown(); }, 40000);
        const auto parts = Json::parse(original.toStdString(), nullptr, false).value("hitboxes", Json::array()).size();
        Check(shown && d.work.PartNames().size() == qsizetype(parts), "open", QString("%1 parts and %2 clips after %3 s %4").arg(d.work.PartNames().size()).arg(d.work.Clips().size()).arg(clock.elapsed() / 1000.0, 0, 'f', 1).arg(d.work.Trouble()));
        if (shown)
        {
            QTest::qWait(600);
            d.Settle();
            if (wants("view")) { CheckEmbedding(d); CheckCamera(d); }
            if (wants("edit")) CheckEditing(d, meta, original);
            if (wants("test")) CheckTesting(d);
            if (wants("shots") && !shots.isEmpty()) ShowDrawnScreens(d);
            if (wants("clips")) CheckClips(d, meta, original);
            if (wants("clipshots") && !shots.isEmpty()) ShowDrawnClips(d);
            if (wants("files")) CheckGraphFiles(d, graphCopy);
            if (wants("additive")) CheckAdditive(d, graphCopy);
            if (wants("hold")) CheckHold(d, graphCopy);
            if (wants("montage")) CheckMontage(d, graphCopy);
            if (wants("child")) CheckChild(d, graphCopy);
            if (wants("graph")) CheckGraph(d, graphCopy + "/guard.animgraph.json");
            if (wants("models")) CheckOtherModels(d, game);
            if (wants("process")) CheckPreviewComesBack(d, exe);
        }
    }

    if (usesGraphs) QDir(graphCopy).removeRecursively();
    QFile::remove(model);
    QFile::remove(meta);
    std::printf("app_test: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
