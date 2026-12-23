#pragma once

#include "MetaFile.h"

#include <QHash>
#include <QObject>
#include <QProcess>
#include <functional>
#include <memory>

class QLockFile;

// One running preview: the game started with -anim_preview, told what to do over its console. Every command is answered
// in order; the answer comes back to whoever asked.
class PreviewProcess : public QObject
{
    Q_OBJECT
public:
    using Answer = std::function<void(const Json&)>;        // "ok", and "error" when it is false

    explicit PreviewProcess(QObject* parent = nullptr);
    ~PreviewProcess() override;

    bool Start(const QString& exe, const QString& folder, QString* error);
    // The copy of the game it runs from: locked while it lives and deleted after it.
    void Own(const QString& copy, std::shared_ptr<QLockFile> lock) { m_copy = copy; m_lock = std::move(lock); }
    void Leave();                                           // ends it without waiting; it deletes itself when it is gone
    void Stop();                                            // ends it and waits

    bool IsReady() const { return m_ready; }
    qint64 Id() const { return m_process.processId(); }

    void Call(const QString& command, const Json& arguments = Json::object(), Answer answer = nullptr);
    // For what a moving mouse sends: while one of a kind is under way only the last of the next ones is kept.
    void CallLatest(const QString& kind, const QString& command, const Json& arguments, Answer answer = nullptr);
    void Forget(const QString& kind);                       // drops the kept one

    void Console(const QString& line);                      // any other command of the game's console

signals:
    void Ready();
    void Ended(const QString& lastLines);                   // on its own, not after Leave() or Stop()

private:
    struct Kept { QString command; Json arguments; Answer answer; bool waiting = false; };

    void Read();
    void Take(const Json& answer);

    QString m_copy;
    std::shared_ptr<QLockFile> m_lock;
    QProcess m_process;
    QByteArray m_buffer;
    QStringList m_lines;                                    // the last ones, for when it ends on its own
    QHash<int, Answer> m_answers;
    QHash<QString, Kept> m_latest;                          // by kind, while one is under way
    int m_next = 0;
    bool m_ready = false, m_leaving = false;
    void* m_job = nullptr;                                  // ends the game when the app goes in any way
};
