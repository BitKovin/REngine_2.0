#include "PreviewProcess.h"

#include <QFile>
#include <QLockFile>
#include <QTimer>

#ifdef Q_OS_WIN
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace
{
    const QByteArray Mark = "[anim_preview] ";
}

PreviewProcess::PreviewProcess(QObject* parent) : QObject(parent)
{
    m_process.setProcessChannelMode(QProcess::MergedChannels);
    connect(&m_process, &QProcess::readyReadStandardOutput, this, &PreviewProcess::Read);
    connect(&m_process, &QProcess::finished, this, [this] {
        m_ready = false;
        m_answers.clear();
        m_latest.clear();
        if (m_leaving) deleteLater();
        else emit Ended(m_lines.join('\n'));
    });
}

PreviewProcess::~PreviewProcess()
{
    disconnect(&m_process, nullptr, this, nullptr);
    Stop();
    if (!m_copy.isEmpty()) QFile::remove(m_copy);
#ifdef Q_OS_WIN
    if (m_job) CloseHandle(m_job);
#endif
}

bool PreviewProcess::Start(const QString& exe, const QString& folder, QString* error)
{
    m_process.setWorkingDirectory(folder);
    // -headless: a hidden window, no sound, no hold of the mouse. -lock_window: the game's settings leave the window alone.
    m_process.start(exe, { "-headless", "-console_stdin", "-anim_preview", "-no_map", "-free_cursor", "-lock_window" });
    if (!m_process.waitForStarted(8000))
    {
        if (error) *error = m_process.errorString();
        return false;
    }
#ifdef Q_OS_WIN
    m_job = CreateJobObjectW(nullptr, nullptr);
    if (m_job)
    {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(m_job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
        if (HANDLE process = OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE, FALSE, DWORD(m_process.processId())))
        {
            AssignProcessToJobObject(m_job, process);
            CloseHandle(process);
        }
    }
#endif
    return true;
}

void PreviewProcess::Leave()
{
    m_leaving = true;
    m_answers.clear();
    m_latest.clear();
    if (m_process.state() == QProcess::NotRunning) { deleteLater(); return; }
    Console("anim quit");
    QTimer::singleShot(5000, this, [this] { m_process.kill(); });   // our own child
}

void PreviewProcess::Stop()
{
    if (m_process.state() == QProcess::NotRunning) return;
    m_leaving = true;
    Console("anim quit");
    if (!m_process.waitForFinished(3000))
    {
        m_process.kill();
        m_process.waitForFinished(2000);
    }
}

void PreviewProcess::Console(const QString& line)
{
    if (m_process.state() == QProcess::Running) m_process.write(line.toUtf8() + "\n");
}

void PreviewProcess::Call(const QString& command, const Json& arguments, Answer answer)
{
    if (!m_ready) return;
    Json sent = arguments;
    sent["id"] = ++m_next;
    if (answer) m_answers.insert(m_next, std::move(answer));
    Console("anim " + command + " " + QString::fromStdString(sent.dump(-1, ' ', true, Json::error_handler_t::replace)));
}

void PreviewProcess::CallLatest(const QString& kind, const QString& command, const Json& arguments, Answer answer)
{
    const auto under = m_latest.find(kind);
    if (under != m_latest.end())
    {
        *under = { command, arguments, std::move(answer), true };
        return;
    }
    if (!m_ready) return;

    m_latest.insert(kind, {});
    Call(command, arguments, [this, kind, answer](const Json& given) {
        const Kept next = m_latest.take(kind);
        if (answer) answer(given);
        if (next.waiting) CallLatest(kind, next.command, next.arguments, next.answer);
    });
}

void PreviewProcess::Forget(const QString& kind)
{
    const auto under = m_latest.find(kind);
    if (under != m_latest.end()) *under = {};
}

void PreviewProcess::Read()
{
    m_buffer += m_process.readAllStandardOutput();
    for (qsizetype end; (end = m_buffer.indexOf('\n')) >= 0;)
    {
        const QByteArray line = m_buffer.left(end).trimmed();
        m_buffer.remove(0, end + 1);

        const qsizetype at = line.indexOf(Mark);
        if (at < 0)
        {
            m_lines.push_back(QString::fromUtf8(line));
            if (m_lines.size() > 30) m_lines.removeFirst();
            continue;
        }
        const QByteArray text = line.mid(at + Mark.size());
        const Json answer = Json::parse(text.constBegin(), text.constEnd(), nullptr, false);
        if (answer.is_object()) Take(answer);
        if (m_leaving) return;
    }
}

void PreviewProcess::Take(const Json& answer)
{
    if (Text(answer, "cmd") == "ready")
    {
        m_ready = true;
        emit Ready();
        return;
    }
    const Answer give = m_answers.take(int(Number(answer, "id", -1)));
    if (give) give(answer);
}
