#include "PreviewHost.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLockFile>

PreviewHost::PreviewHost(QObject* parent) : QObject(parent)
{
    m_watch.setInterval(1500);
    connect(&m_watch, &QTimer::timeout, this, &PreviewHost::Watch);
}

QString PreviewHost::Newest(const QStringList& exes)
{
    QFileInfo newest;
    for (const QString& exe : exes)
    {
        const QFileInfo file(exe);
        if (file.exists() && (newest.filePath().isEmpty() || file.lastModified() > newest.lastModified())) newest = file;
    }
    return newest.filePath();
}

void PreviewHost::Run(const QStringList& exes, const QString& folder)
{
    if (exes == m_exes && folder == m_folder && (m_current || m_next)) return;
    m_exes = exes;
    m_folder = folder;
    Restart();
    m_watch.start();
}

void PreviewHost::Restart()
{
    if (m_current) m_current->Leave();
    if (m_next) m_next->Leave();
    m_current = m_next = nullptr;
    Begin();
}

// Beside the original, where its libraries are. A copy that another preview runs from is locked, and left to it.
QString PreviewHost::Copy(const QString& exe, std::shared_ptr<QLockFile>* lock, QString* error)
{
    const QFileInfo original(exe);
    for (int i = 1; i <= 8; ++i)
    {
        const QString copy = QString("%1/%2.preview%3.exe").arg(original.path(), original.completeBaseName()).arg(i);
        const QByteArray name = QCryptographicHash::hash(copy.toLower().toUtf8(), QCryptographicHash::Md5).toHex();
        *lock = std::make_shared<QLockFile>(QDir::temp().filePath("anim_studio_" + name + ".lock"));
        (*lock)->setStaleLockTime(0);   // only a lock of a program that is gone is stale
        if (!(*lock)->tryLock(0)) continue;
        if (QFile::exists(copy) && !QFile::remove(copy)) continue;
        if (QFile::copy(exe, copy)) return copy;
        *error = QString("The game cannot be copied to %1").arg(copy);
        return QString();
    }
    *error = "Too many previews of this game are running.";
    return QString();
}

void PreviewHost::Begin()
{
    QString error;
    const QFileInfo original(Newest(m_exes));
    if (!original.exists())
    {
        m_copied = QDateTime();
        emit Lost(QString("%1 is not built yet").arg(QFileInfo(m_exes.first()).completeBaseName()));
        return;
    }

    m_copied = original.lastModified();
    std::shared_ptr<QLockFile> lock;
    const QString copy = Copy(original.filePath(), &lock, &error);
    auto* process = new PreviewProcess(this);
    if (!copy.isEmpty()) process->Own(copy, lock);
    if (copy.isEmpty() || !process->Start(copy, m_folder, &error))
    {
        delete process;
        emit Lost(error);
        return;
    }

    if (m_next) m_next->Leave();
    m_next = process;
    // A game that knows nothing of the preview runs on without a word.
    QTimer::singleShot(60000, process, [this, process] {
        if (process != m_next || process->IsReady()) return;
        m_next = nullptr;
        process->Leave();
        if (!m_current) emit Lost("This game does not start its preview.");
    });
    connect(process, &PreviewProcess::Ready, this, [this, process] { if (process == m_next) emit Prepare(process); });
    connect(process, &PreviewProcess::Ended, this, [this, process](const QString& lines) {
        const bool shown = process == m_current;
        if (shown) m_current = nullptr;
        if (process == m_next) m_next = nullptr;
        process->deleteLater();
        if (m_current || m_next) return;   // a new build that does not run leaves the old one in place

        // Once it is only started again; when that does not last either, someone has to look.
        const QDateTime now = QDateTime::currentDateTime();
        const bool again = shown && (!m_lastEnd.isValid() || m_lastEnd.secsTo(now) > 20);
        m_lastEnd = now;
        if (again) Begin();
        else emit Lost("The preview ended:\n" + lines.section('\n', -6));
    });
}

void PreviewHost::Promote(PreviewProcess* process)
{
    if (process != m_next) return;
    PreviewProcess* old = m_current;
    m_current = process;
    m_next = nullptr;
    emit Promoted(process);
    if (old) old->Leave();
}

void PreviewHost::Watch()
{
    // While a build replaces the newest one, the other place may have an older one: that is no reason to go back to it.
    const QFileInfo original(Newest(m_exes));
    if (!original.exists() || (m_copied.isValid() && original.lastModified() <= m_copied)) { m_seen = QDateTime(); return; }

    // Written to the end: it stays as it is and nobody has it open for writing.
    if (m_seen != original.lastModified()) { m_seen = original.lastModified(); return; }
    QFile file(original.filePath());
    if (original.size() < 1024 || !file.open(QIODevice::ReadOnly)) return;
    file.close();
    Begin();
}
