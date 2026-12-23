#pragma once

#include "PreviewProcess.h"

#include <QDateTime>
#include <QTimer>

// Keeps a preview running. It runs from a copy of the game, so building the game is never blocked; after a build the
// new one starts in the background and takes over once it shows the same thing.
class PreviewHost : public QObject
{
    Q_OBJECT
public:
    explicit PreviewHost(QObject* parent = nullptr);

    void Run(const QString& exe, const QString& folder);    // of the game; what runs already for them stays
    void Restart();
    PreviewProcess* Current() const { return m_current; }   // null while none is ready

    // The one that was ready now shows what it should: it takes over.
    void Promote(PreviewProcess* process);

signals:
    void Prepare(PreviewProcess* process);                  // it is ready: tell it what to show, then Promote() it
    void Promoted(PreviewProcess* process);
    void Lost(const QString& message);                      // nothing runs, and starting it again did not help

private:
    void Begin();
    void Watch();
    QString Copy(std::shared_ptr<QLockFile>* lock, QString* error);

    QString m_exe, m_folder;
    PreviewProcess* m_current = nullptr;
    PreviewProcess* m_next = nullptr;
    QDateTime m_copied;                                     // the build that runs
    QDateTime m_seen;                                       // a newer one, until it is written to the end
    QDateTime m_lastEnd;
    QTimer m_watch;
};
