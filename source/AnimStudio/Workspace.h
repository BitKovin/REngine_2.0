#pragma once

#include "MetaFile.h"
#include "PreviewHost.h"

#include <QObject>
#include <QStringList>
#include <QTimer>

// What is open and what is done to it: the file, the preview that shows it, the selection and the test that runs. The
// screens show this and call it; it knows nothing about them.
class Workspace : public QObject
{
    Q_OBJECT
public:
    struct Clip { QString name; double length = 0.0; };
    struct Range { double twistLow = 0.0, twistHigh = 0.0, swing = 0.0; QString twistClip, swingClip; };
    struct Mistake { QString part, kind, message, clip; };                    // of a part, or of a clip
    struct Model { QString path, name, game; bool hasMeta = false; };        // path is absolute

    explicit Workspace(QObject* parent = nullptr);

    // --- the screen that is open: Clips mode shows no boxes and tests nothing
    enum class Screen { Clips, Body, Graph };
    Screen Shown() const { return m_screen; }
    void SetShown(Screen screen);

    // --- the file
    static QStringList Programs(const QString& game);                         // where Visual Studio and CMake build the game of this folder
    static QStringList Games();                                               // the folders of those that are built, in this source tree
    static QString GameOf(const QString& path);                               // the folder with GameData that a file is in; empty: none
    static QList<Model> FindModels();                                         // of all games in this source tree
    bool Open(const QString& path, QString* error);                           // a model or its .skmm
    bool Save(QString* error);
    bool Reload(QString* error);
    MetaFile& File() { return m_file; }
    const MetaFile& File() const { return m_file; }
    QString ModelPath() const { return m_model; }
    QString GameProgram() const;                                              // that runs the preview: the build made last
    QString GameFolder() const { return m_folder; }
    QString Name() const;
    void Undo();
    void Redo();

    // --- the preview
    PreviewHost& Host() { return m_host; }
    PreviewProcess* Preview() const { return m_host.Current(); }
    bool IsShown() const { return m_shown; }                                  // the preview has the model
    QString Trouble() const { return m_trouble; }                             // why nothing is shown

    // --- the body
    const Json* Part(const QString& bone) const;                              // as it is shown: before or now
    QStringList PartNames() const;
    const QStringList& Bones() const { return m_bones; }
    static QString OtherSide(const QString& bone);
    bool HasOtherSide(const QString& bone) const;
    QString JointOf(const QString& bone) const { return m_joints.value(bone, "ball"); }
    const Range* RangeOf(const QString& bone) const;
    const QList<Mistake>& Mistakes() const { return m_mistakes; }
    double TotalWeight() const;

    // Changes the body as the preview's `change` command does ("part", "set", "joint", "do"). Both sides, when they are linked.
    void Change(Json what, const QString& gesture = QString());

    QString Selected() const { return m_selected; }
    void Select(const QString& bone);
    bool BothSides() const { return m_both; }
    void SetBothSides(bool both);
    bool BoxesShown() const { return m_boxes; }
    void SetBoxesShown(bool shown);
    QString Tool() const { return IsTesting() ? m_testTool : m_tool; }
    void SetTool(const QString& tool);
    void FrameSelected();

    // --- playing
    const QList<Clip>& Clips() const { return m_clips; }
    const QStringList& Places() const { return m_places; }
    QString ClipName() const { return m_clip; }
    QString Place() const { return m_place; }
    double Time() const { return m_time; }
    double Length() const { return m_length; }
    bool IsPlaying() const { return m_playing; }
    double Speed() const { return m_speed; }
    void SetClip(const QString& name);                                        // empty: the rest pose
    void SetPlace(const QString& name);
    void SetPlaying(bool playing);
    bool Loops() const { return m_loops; }                                    // in Clips mode; else a clip always goes on
    void SetLoops(bool loops);
    void SetTime(double time);
    void SetSpeed(double speed);
    void Step();                                                              // pauses, and goes one frame on

    // What the file has for a clip. Nothing of it is needed in the picture.
    Json Additives() const;                                                   // which clips are additive, and how
    Json Notifies() const;                                                    // the events and ranges of all clips
    void SetClipData(const QString& clip, const Json& data, const QString& gesture = QString());

    // --- testing
    QString Mode() const { return m_mode; }                                   // animation, limp, following
    bool IsTesting() const { return m_mode != "animation"; }
    void SetMode(const QString& mode);
    double Strength() const { return m_strength; }
    void SetStrength(double strength);
    void StartOver();                                                         // stands up again, in the pose of the clip
    void Hit(const QString& kind, const QPointF& pixel);                      // push or shoot
    const Json& LastHit() const { return m_hit; }                             // null before the first
    double HitImpulse(const QString& kind) const { return kind == "shoot" ? m_shotImpulse : m_pushImpulse; }
    void SetHitImpulse(const QString& kind, double impulse);
    double ShotDamage() const { return m_shotDamage; }
    void SetShotDamage(double damage) { m_shotDamage = damage; }
    bool Repeats() const { return m_repeats; }
    void SetRepeats(bool repeats);

    const Json* PartBefore(const QString& bone) const;                        // as it was when the test began
    bool ChangedInTest() const;
    bool ShowsBefore() const { return m_showsBefore; }
    void ShowBefore(bool before);

signals:
    void Changed();                                                           // anything but the time
    void Ticked();
    void Said(const QString& message);                                        // what could not be done

private:
    struct Asked { Json what; QString gesture; };

    void Prepare(PreviewProcess* process);
    void ApplyShown(PreviewProcess* process, std::function<void()> then = nullptr);
    void SendNextChange();
    void Check();
    void Tick();
    void Repeat();
    void ForgetTest();
    void Collect();
    void TellAdditives();
    bool LoopsNow() const { return m_loops || m_screen != Screen::Clips; }
    Json View() const;
    Json ShownParts() const;
    Json Meta() const;

    MetaFile m_file;
    PreviewHost m_host;
    QString m_model, m_folder;                                                // the model file, the folder of its game
    QString m_trouble;
    bool m_shown = false;

    QList<Clip> m_clips;
    QStringList m_bones, m_places;
    QHash<QString, QString> m_joints;
    QHash<QString, Range> m_ranges;
    QList<Mistake> m_mistakes, m_warnings, m_found;                           // all, of the test that runs, of the body

    QString m_selected, m_tool = "size", m_testTool = "shoot";
    bool m_both = true, m_boxes = true;

    QString m_clip, m_wanted, m_place = "flat";                               // wanted: to be shown once the model is there
    Json m_told, m_toldNotifies;                                              // the additive clips and the events the preview knows of
    double m_time = 0.0, m_length = 0.0, m_speed = 1.0;
    bool m_playing = false, m_loops = true;
    int m_begun = 0;                                                          // an answer from before it was started again is old
    Screen m_screen = Screen::Body;

    QString m_mode = "animation";
    double m_strength = 0.6;
    bool m_playedBefore = false, m_repeats = false, m_showsBefore = false;
    Json m_before = Json::array(), m_hit;
    double m_simulated = 0.0, m_hitAt = -1.0;
    double m_pushImpulse = 40.0, m_shotImpulse = 15.0, m_shotDamage = 10.0;

    QList<Asked> m_asked;
    bool m_changing = false;
    QTimer m_checkSoon, m_tellSoon, m_tick;
};
