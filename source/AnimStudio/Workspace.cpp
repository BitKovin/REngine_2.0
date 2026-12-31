#include "Workspace.h"

#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QPointF>
#include <QRegularExpression>

#include <algorithm>

namespace
{
    constexpr double RepeatSeconds = 2.5;

    // The source tree this app was built in: the first folder above it with source/Games.
    QString TreeRoot()
    {
        for (QDir dir(QCoreApplication::applicationDirPath()); ; )
        {
            if (dir.exists("source/Games")) return dir.absolutePath();
            if (!dir.cdUp()) return QString();
        }
    }

    const QString MetaEnd = ".skmm";
}

Workspace::Workspace(QObject* parent) : QObject(parent)
{
    connect(&m_host, &PreviewHost::Prepare, this, &Workspace::Prepare);
    connect(&m_host, &PreviewHost::Lost, this, [this](const QString& message) {
        m_shown = false;
        m_trouble = message;
        emit Changed();
    });

    m_checkSoon.setSingleShot(true);
    m_checkSoon.setInterval(120);
    connect(&m_checkSoon, &QTimer::timeout, this, &Workspace::Check);
    m_tellSoon.setSingleShot(true);
    m_tellSoon.setInterval(100);
    connect(&m_tellSoon, &QTimer::timeout, this, &Workspace::TellAdditives);
    m_tick.setInterval(30);
    connect(&m_tick, &QTimer::timeout, this, &Workspace::Tick);
    m_tick.start();
}

// ---------------------------------------------------------------------------------------------------------------------
// The file

// <game folder>/GameData/..., the way the game names its files.
QString Workspace::GameOf(const QString& path)
{
    const int at = QDir::fromNativeSeparators(path).indexOf("/GameData/", 0, Qt::CaseInsensitive);
    return at < 0 ? QString() : QDir::fromNativeSeparators(path).left(at);
}

QStringList Workspace::Programs(const QString& game)
{
    const QString name = QFileInfo(game).fileName(), source = QDir::cleanPath(game + "/../..");
    return { QString("%1/Release/%2.exe").arg(source, name), QDir::cleanPath(QString("%1/../Build/%2/windows/bin/%2.exe").arg(source, name)) };
}

QStringList Workspace::Games()
{
    QStringList games;
    const QString root = TreeRoot();
    if (root.isEmpty()) return games;
    for (const QFileInfo& game : QDir(root + "/source/Games").entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot))
        if (!PreviewHost::Newest(Programs(game.filePath())).isEmpty()) games.push_back(game.filePath());
    return games;
}

QList<Workspace::Model> Workspace::FindModels()
{
    QList<Model> models;
    for (const QString& game : Games())
    {
        QDirIterator files(game + "/GameData", { "*.glb", "*.gltf", "*.fbx" }, QDir::Files, QDirIterator::Subdirectories);
        while (files.hasNext())
        {
            const QFileInfo file = files.nextFileInfo();
            models.push_back({ file.filePath(), file.completeBaseName(), QFileInfo(game).fileName(), QFile::exists(file.filePath() + MetaEnd) });
        }
    }
    std::sort(models.begin(), models.end(), [](const Model& a, const Model& b) { return a.name.compare(b.name, Qt::CaseInsensitive) < 0; });
    return models;
}

bool Workspace::Open(const QString& path, QString* error)
{
    QString model = QDir::fromNativeSeparators(QFileInfo(path).absoluteFilePath());
    if (model.endsWith(MetaEnd, Qt::CaseInsensitive)) model.chop(MetaEnd.size());

    const QString folder = GameOf(model);
    if (!QFile::exists(model) || folder.isEmpty())
    {
        *error = QFile::exists(model) ? QString("%1 is not in the GameData folder of a game.").arg(model) : QString("%1 was not found.").arg(model);
        return false;
    }
    if (!m_file.Open(model + MetaEnd, error)) return false;

    m_model = model;
    m_folder = folder;
    m_shown = false;
    m_trouble.clear();
    m_clips.clear();
    m_bones.clear();
    m_joints.clear();
    m_ranges.clear();
    m_mistakes.clear();
    m_warnings.clear();
    m_found.clear();
    m_selected.clear();
    m_clip.clear();
    m_wanted.clear();
    m_time = m_length = 0.0;
    m_playing = false;
    m_mode = "animation";
    m_asked.clear();
    m_changing = false;
    ForgetTest();

    PreviewProcess* running = Preview();
    m_host.Run(Programs(folder), folder);
    if (running && running == Preview()) Prepare(running);   // the same game: it only gets another model
    emit Changed();
    return true;
}

QString Workspace::GameProgram() const
{
    return m_folder.isEmpty() ? QString() : PreviewHost::Newest(Programs(m_folder));
}

bool Workspace::Save(QString* error)
{
    const bool saved = m_file.Save(error);
    emit Changed();
    return saved;
}

bool Workspace::Reload(QString* error)
{
    if (!m_file.Open(m_file.Path(), error)) return false;
    ForgetTest();
    ApplyShown(Preview());
    emit Changed();
    return true;
}

QString Workspace::Name() const
{
    return QFileInfo(m_model).completeBaseName();
}

void Workspace::Undo()
{
    if (m_changing || !m_file.CanUndo()) return;
    m_showsBefore = false;
    const Json body = m_file.Parts();
    m_file.Undo();
    if (m_file.Parts() != body) ApplyShown(Preview());
    TellAdditives();
    Collect();
    emit Changed();
}

void Workspace::Redo()
{
    if (m_changing || !m_file.CanRedo()) return;
    m_showsBefore = false;
    const Json body = m_file.Parts();
    m_file.Redo();
    if (m_file.Parts() != body) ApplyShown(Preview());
    TellAdditives();
    Collect();
    emit Changed();
}

// ---------------------------------------------------------------------------------------------------------------------
// The preview

Json Workspace::Meta() const
{
    Json meta = m_file.Root();
    meta["hitboxes"] = ShownParts();
    return meta;
}

// A preview that is ready gets everything as the user left it. Only then it is shown.
void Workspace::Prepare(PreviewProcess* process)
{
    if (m_model.isEmpty()) return;

    // After a new build the picture goes on where it was.
    const bool again = m_shown || !m_clips.isEmpty();
    const QString model = m_model;
    const auto still = [this, model] { return model == m_model; };   // the user may have opened another one meanwhile

    const auto finish = [=, this](const Json& camera) {
        process->Call("load", { { "model", m_model.mid(m_folder.size() + 1).toStdString() } }, [=, this](const Json& answer) {
            if (!still()) return;
            if (!answer.value("ok", false))
            {
                m_shown = false;
                m_trouble = Text(answer, "error");
                m_host.Promote(process);
                emit Changed();
                return;
            }
            process->Call("apply", { { "meta", Meta() } });
            m_told = Additives();
            m_toldNotifies = Notifies();
            process->Call("view", View());
            process->Call("place", { { "name", m_place.toStdString() } });
            process->Call("speed", { { "speed", m_speed } });
            if (again && !m_clip.isEmpty())
            {
                process->Call("clip", { { "name", m_clip.toStdString() }, { "loop", LoopsNow() } });
                process->Call("time", { { "time", m_time } });
            }
            if (again && camera.contains("position"))
                process->Call("camera", { { "position", camera["position"] }, { "target", camera["target"] } });
            if (IsTesting())
                process->Call("mode", { { "mode", m_mode.toStdString() }, { "strength", m_strength } });
            if (m_playing) process->Call("play");

            process->Call("state", Json::object(), [=, this](const Json& state) {
                if (!still()) return;
                m_clips.clear();
                for (const Json& clip : state.value("clips", Json::array()))
                    m_clips.push_back({ Text(clip, "name"), Number(clip, "length") });
                m_bones.clear();
                for (const Json& bone : state.value("bones", Json::array())) m_bones.push_back(Text(bone));
                m_places.clear();
                for (const Json& place : state.value("places", Json::array())) m_places.push_back(Text(place));
                m_clip = Text(state, "clip");
                m_length = Number(state, "length");
                m_time = Number(state, "time");
                m_trouble.clear();
                m_shown = true;
                m_changing = false;
                m_host.Promote(process);
                Collect();
                if (!m_wanted.isEmpty() && std::any_of(m_clips.begin(), m_clips.end(), [this](const Clip& clip) { return clip.name == m_wanted; })) SetClip(m_wanted);
                m_wanted.clear();
                if (m_screen == Screen::Clips && m_clip.isEmpty() && !m_clips.isEmpty()) SetClip(m_clips.first().name);
                Check();
                SendNextChange();
                emit Changed();
            });
        });
    };

    if (again && Preview() && Preview() != process) Preview()->Call("camera", Json::object(), finish);
    else finish(Json::object());
}

void Workspace::ApplyShown(PreviewProcess* process, std::function<void()> then)
{
    if (!process || !m_shown) return;
    m_told = Additives();
    m_toldNotifies = Notifies();
    process->Call("apply", { { "meta", Meta() } }, [this, then](const Json& answer) {
        if (!answer.value("ok", false)) emit Said(Text(answer, "error"));
        if (then) then();
    });
    if (Part(m_selected) == nullptr) m_selected.clear();
    m_checkSoon.start();
}

void Workspace::Tick()
{
    if (!Preview() || !m_shown) return;
    Preview()->CallLatest("now", "now", Json::object(), [this, begun = m_begun](const Json& now) {
        if (!m_clip.isEmpty() && Text(now, "clip") != m_clip) return;   // asked before another clip was chosen
        m_simulated = Number(now, "simulated");
        m_length = Number(now, "length");
        if (m_playing) m_time = Number(now, "time");

        QList<Mistake> warnings;
        for (const Json& warning : now.value("warnings", Json::array()))
        {
            const QString kind = Text(warning, "kind");
            warnings.push_back({ Text(warning, "part"), kind, kind == "jointApart" ? QString("pulled %1 cm out of its joint").arg(qRound(Number(warning, "worst") * 100))
                : kind == "shaking" ? QString("does not stop shaking") : QString("does not come to rest") });
        }
        const auto same = [](const QList<Mistake>& a, const QList<Mistake>& b) {
            return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](const Mistake& x, const Mistake& y) { return x.part == y.part && x.kind == y.kind; });
        };
        if (!same(warnings, m_warnings))
        {
            m_warnings = warnings;
            Collect();
            emit Changed();
        }
        if (m_playing && begun == m_begun && now.value("ended", false)) SetPlaying(false);

        if (m_repeats && m_hitAt >= 0.0 && m_playing && m_simulated - m_hitAt > RepeatSeconds) Repeat();
        emit Ticked();
    });
}

// ---------------------------------------------------------------------------------------------------------------------
// The body

Json Workspace::ShownParts() const
{
    return m_showsBefore ? m_before : m_file.Parts();
}

const Json* Workspace::Part(const QString& bone) const
{
    return m_showsBefore ? PartBefore(bone) : m_file.Part(bone);
}

QStringList Workspace::PartNames() const
{
    QStringList names;
    for (const Json& part : m_file.Parts()) names.push_back(Text(part, "boneName"));
    return names;
}

// The naming of the skeletons in use: thigh_l, LeftArm, leg_fl.
QString Workspace::OtherSide(const QString& bone)
{
    static const QRegularExpression end("^(.*[_.\\-][a-z]?)([lrLR])$");
    const QRegularExpressionMatch match = end.match(bone);
    if (match.hasMatch())
    {
        const QString side = match.captured(2);
        return match.captured(1) + (side == "l" ? "r" : side == "r" ? "l" : side == "L" ? "R" : "L");
    }
    for (const auto& [a, b] : { std::pair("Left", "Right"), std::pair("left", "right") })
    {
        if (bone.contains(a)) return QString(bone).replace(a, b);
        if (bone.contains(b)) return QString(bone).replace(b, a);
    }
    return QString();
}

bool Workspace::HasOtherSide(const QString& bone) const
{
    const QString other = OtherSide(bone);
    return !other.isEmpty() && m_file.Part(other) != nullptr;
}

const Workspace::Range* Workspace::RangeOf(const QString& bone) const
{
    const auto found = m_ranges.constFind(bone);
    return found == m_ranges.constEnd() ? nullptr : &*found;
}

double Workspace::TotalWeight() const
{
    double total = 0.0;
    for (const Json& part : ShownParts()) total += Number(part, "mass");
    return total;
}

void Workspace::Change(Json what, const QString& gesture)
{
    if (!m_shown || m_showsBefore) return;
    if (what.contains("part")) what["both"] = m_both;

    // Of a drag only the newest value matters.
    if (!gesture.isEmpty() && !m_asked.isEmpty() && m_asked.last().gesture == gesture) m_asked.last().what = std::move(what);
    else m_asked.push_back({ std::move(what), gesture });
    SendNextChange();
}

void Workspace::SendNextChange()
{
    if (m_changing || m_asked.isEmpty() || !Preview()) return;
    const Asked asked = m_asked.takeFirst();
    const QString model = m_model;
    m_changing = true;
    Preview()->Call("change", asked.what, [this, asked, model](const Json& answer) {
        if (model != m_model) return;
        m_changing = false;
        if (answer.value("ok", false))
        {
            m_file.SetParts(answer["hitboxes"], asked.gesture);
            if (Part(m_selected) == nullptr) m_selected.clear();
            if (Text(asked.what, "do") == "add") Select(Text(asked.what, "part"));
            m_checkSoon.start();
            if (IsTesting() && m_repeats && m_asked.isEmpty()) Repeat();
        }
        else emit Said(Text(answer, "error"));
        emit Changed();
        SendNextChange();
    });
}

void Workspace::Check()
{
    if (!Preview() || !m_shown) return;
    Preview()->CallLatest("check", "check", Json::object(), [this](const Json& answer) {
        if (!answer.value("ok", false)) return;
        m_ranges.clear();
        for (const Json& range : answer["ranges"])
            m_ranges.insert(Text(range, "part"), { range["twist"][0].get<double>(), range["twist"][1].get<double>(), Number(range, "swing"),
                Text(range, "twistClip"), Text(range, "swingClip") });
        m_joints.clear();
        for (const auto& [bone, joint] : answer["joints"].items()) m_joints.insert(QString::fromStdString(bone), Text(joint));
        m_found.clear();
        for (const Json& mistake : answer["mistakes"])
            m_found.push_back({ Text(mistake, "part"), Text(mistake, "kind"), Text(mistake, "message") });
        Collect();
        emit Changed();
    });
}

// All that is wrong: in the test that runs, in the body, and in the clips.
Json Workspace::Additives() const
{
    Json all = Json::object();
    for (const Json& clip : m_file.Root().value("animations", Json::array()))
        if (clip.contains("additive")) all[Text(clip, "animationName").toStdString()] = clip["additive"];
    return all;
}

Json Workspace::Notifies() const
{
    Json all = Json::object();
    for (const Json& clip : m_file.Root().value("animations", Json::array()))
        for (const char* key : { "animationEvents", "ranges" })
            if (clip.contains(key) && !clip[key].empty()) all[Text(clip, "animationName").toStdString()][key] = clip[key];
    return all;
}

void Workspace::TellAdditives()
{
    m_tellSoon.stop();
    if (Additives() != m_told) ApplyShown(Preview());
}

void Workspace::Collect()
{
    m_mistakes = m_warnings + m_found;
    for (const Clip& clip : m_clips)
    {
        const Json* data = m_file.Clip(clip.name);
        if (!data) continue;
        const Json& additive = Named(*data, "additive");
        if (const QString base = Text(additive, "clip"); Text(additive, "base").startsWith("Other") && std::none_of(m_clips.begin(), m_clips.end(), [&](const Clip& each) { return each.name == base; }))
            m_mistakes.push_back({ QString(), "no base", base.isEmpty() ? QString("choose the clip it is compared with") : QString("it is compared with \"%1\", which is not there").arg(base), clip.name });
        for (const Json& event : data->value("animationEvents", Json::array()))
            if (Number(event, "time") > clip.length + 0.001)
                m_mistakes.push_back({ QString(), "event after the end", QString("%1 is after the end of the clip").arg(Text(event, "eventName")), clip.name });
    }
}

Json Workspace::View() const
{
    const bool body = m_screen == Screen::Body;
    return { { "both", m_both }, { "boxes", body && m_boxes }, { "tool", m_tool.toStdString() }, { "select", body ? m_selected.toStdString() : std::string() } };
}

void Workspace::SetShown(Screen screen)
{
    if (m_screen == screen) return;
    if (IsTesting()) SetMode("animation");
    TellAdditives();
    if (screen == Screen::Graph && Notifies() != m_toldNotifies) ApplyShown(Preview());      // a graph and its montages tell them
    m_screen = screen;
    if (Preview() && m_shown)
    {
        Preview()->Call("view", View());
        Preview()->Call("loop", { { "on", LoopsNow() } });
        if (screen == Screen::Clips && m_clip.isEmpty() && !m_clips.isEmpty()) SetClip(m_clips.first().name);
    }
    emit Changed();
}

void Workspace::Select(const QString& bone)
{
    if (m_selected == bone || (!bone.isEmpty() && Part(bone) == nullptr)) return;
    m_selected = bone;
    if (Preview()) Preview()->Call("view", { { "select", bone.toStdString() } });
    emit Changed();
}

void Workspace::SetBothSides(bool both)
{
    m_both = both;
    if (Preview()) Preview()->Call("view", { { "both", both } });
    emit Changed();
}

void Workspace::SetBoxesShown(bool shown)
{
    m_boxes = shown;
    if (Preview()) Preview()->Call("view", View());
    emit Changed();
}

void Workspace::SetTool(const QString& tool)
{
    if (IsTesting()) m_testTool = tool;
    else
    {
        m_tool = tool;
        if (Preview()) Preview()->Call("view", { { "tool", tool.toStdString() } });
    }
    emit Changed();
}

void Workspace::FrameSelected()
{
    if (Preview() && m_shown) Preview()->Call("frame", { { "part", m_screen == Screen::Body ? m_selected.toStdString() : std::string() }, { "keep", true } });
}

// ---------------------------------------------------------------------------------------------------------------------
// Playing

void Workspace::SetClip(const QString& name)
{
    if (!Preview() || !m_shown) { m_wanted = name; return; }
    m_hit = Json();                                         // it was at a moment of the clip before
    m_hitAt = -1.0;
    if (name.isEmpty())
    {
        Preview()->Call("rest", { { "on", true } });
        m_playing = false;
        m_length = m_time = 0.0;
    }
    else
    {
        Preview()->Call("clip", { { "name", name.toStdString() }, { "loop", LoopsNow() } });
        if (m_playing) Preview()->Call("play");
        for (const Clip& clip : m_clips)
            if (clip.name == name) m_length = clip.length;
        m_time = 0.0;
    }
    m_clip = name;
    emit Changed();
}

void Workspace::SetPlace(const QString& name)
{
    if (!Preview() || !m_shown) return;
    m_place = name;
    Preview()->Call("place", { { "name", name.toStdString() } });
    emit Changed();
}

void Workspace::SetPlaying(bool playing)
{
    if (!Preview() || !m_shown) return;
    m_playing = playing;
    ++m_begun;
    Preview()->Call(playing ? "play" : "pause");
    emit Changed();
}

void Workspace::SetLoops(bool loops)
{
    m_loops = loops;
    if (Preview() && m_shown) Preview()->Call("loop", { { "on", LoopsNow() } });
    emit Changed();
}

void Workspace::SetClipData(const QString& clip, const Json& data, const QString& gesture)
{
    m_file.SetClip(clip, data, gesture);
    if (Additives() != m_told) m_tellSoon.start();
    Collect();
    emit Changed();
}

void Workspace::SetTime(double time)
{
    if (!Preview() || !m_shown || m_clip.isEmpty()) return;
    m_time = time;
    Preview()->CallLatest("time", "time", { { "time", time } });
    emit Ticked();
}

void Workspace::Step()
{
    if (!Preview() || !m_shown) return;
    if (m_playing) SetPlaying(false);
    Preview()->Call("step");
    Preview()->Call("now", Json::object(), [this](const Json& now) {
        m_time = Number(now, "time");
        emit Ticked();
    });
}

void Workspace::SetSpeed(double speed)
{
    m_speed = speed;
    if (Preview()) Preview()->Call("speed", { { "speed", speed } });
    emit Changed();
}

// ---------------------------------------------------------------------------------------------------------------------
// Testing

void Workspace::ForgetTest()
{
    m_before = m_file.Parts();
    m_showsBefore = false;
    m_hit = Json();
    m_hitAt = -1.0;
}

void Workspace::SetMode(const QString& mode)
{
    if (!Preview() || !m_shown || mode == m_mode) return;
    const bool wasTesting = IsTesting();

    if (m_showsBefore) ShowBefore(false);
    if (!wasTesting)
    {
        ForgetTest();
        m_playedBefore = m_playing;
    }
    m_mode = mode;
    Preview()->Call("mode", { { "mode", mode.toStdString() }, { "strength", m_strength } });

    if (IsTesting()) SetPlaying(true);   // a body that is let go falls at once
    else
    {
        SetPlaying(m_playedBefore);
        ForgetTest();
    }
    emit Changed();
}

void Workspace::SetStrength(double strength)
{
    m_strength = strength;
    if (Preview()) Preview()->CallLatest("strength", "mode", { { "mode", m_mode.toStdString() }, { "strength", strength } });
    emit Changed();
}

void Workspace::StartOver()
{
    if (!Preview() || !m_shown || !IsTesting()) return;
    Preview()->Call("reset");
    m_hitAt = -1.0;
}

void Workspace::Hit(const QString& kind, const QPointF& pixel)
{
    if (!Preview() || !m_shown) return;
    Json what = { { "screen", { pixel.x(), pixel.y() } }, { "impulse", HitImpulse(kind) } };
    if (kind == "shoot") what["damage"] = m_shotDamage;
    Preview()->Call(kind, what, [this](const Json& answer) {
        if (!answer.value("hit", false)) return;
        m_hit = answer;
        m_hitAt = m_simulated;
        Select(Text(answer, "part"));
        emit Changed();
    });
}

void Workspace::SetHitImpulse(const QString& kind, double impulse)
{
    (kind == "shoot" ? m_shotImpulse : m_pushImpulse) = impulse;
}

void Workspace::SetRepeats(bool repeats)
{
    m_repeats = repeats;
    if (repeats) Repeat();
    emit Changed();
}

void Workspace::Repeat()
{
    if (!Preview() || !m_hit.is_object()) return;
    m_hitAt = m_simulated;
    Preview()->CallLatest("repeat", "repeat", Json::object(), [this](const Json& answer) {
        if (!answer.value("hit", false)) return;
        m_hit = answer;
        emit Changed();
    });
}

const Json* Workspace::PartBefore(const QString& bone) const
{
    for (const Json& part : m_before)
        if (Text(part, "boneName") == bone) return &part;
    return nullptr;
}

bool Workspace::ChangedInTest() const
{
    return IsTesting() && m_file.Parts() != m_before;
}

void Workspace::ShowBefore(bool before)
{
    if (before == m_showsBefore) return;
    m_showsBefore = before;
    ApplyShown(Preview(), [this] { if (m_repeats) Repeat(); });
    emit Changed();
}
