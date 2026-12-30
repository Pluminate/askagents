#include "AiRunner.h"

#include <QJsonDocument>
#include <QDir>
#include <QFileInfo>
#include <QMutex>
#include <QMutexLocker>
#include <QPointer>
#include <QStandardPaths>
#include <QTimer>

#if defined(Q_OS_UNIX)
#include <signal.h>
#include <unistd.h>
#endif

namespace AiAgent {

static QList<CliAgent> s_cachedClis;
static bool s_hasCachedClis = false;
static QMutex s_cacheMutex;

QString AiRunner::resolveLoginShell() {
#if defined(Q_OS_WIN)
    return "powershell.exe";
#else
    const QString envShell = qEnvironmentVariable("SHELL");
    if (!envShell.isEmpty() && QFileInfo::exists(envShell)) return envShell;
    if (QFileInfo::exists("/bin/zsh")) return "/bin/zsh";
    if (QFileInfo::exists("/bin/bash")) return "/bin/bash";
    return "/bin/sh";
#endif
}

QList<CliAgent> AiRunner::detectInstalledClis(bool forceRefresh) {
    // Every agent "is installed" under the mock, so routing is the same on any machine.
    if (AiMockBackend::enabled()) return allClis();

    QMutexLocker locker(&s_cacheMutex);
    if (s_hasCachedClis && !forceRefresh) {
        return s_cachedClis;
    }

    QList<CliAgent> detected;
#if !defined(Q_OS_WIN)
    const QString shell = resolveLoginShell();
#endif

    for (CliAgent cli : allClis()) {
        const QString name = cliId(cli);
        // Fast path: findExecutable
        if (!QStandardPaths::findExecutable(name).isEmpty()) {
            detected.append(cli);
            continue;
        }

#if !defined(Q_OS_WIN)
        // Subprocess login shell check. Not on Windows, where an agent has to be on PATH to be started.
        QProcess proc;
        proc.start(shell, {QStringLiteral("-lc"), QString("command -v %1").arg(name)});
        if (proc.waitForFinished(1500)) {
            if (proc.exitCode() == 0) detected.append(cli);
        } else {
            // Destroying it while it runs logs a warning; the chat's handler for that repaints, which
            // comes back here and waits for s_cacheMutex forever.
            proc.kill();
            proc.waitForFinished(500);
        }
#endif
    }

    s_cachedClis = detected;
    s_hasCachedClis = true;
    return detected;
}

void AiRunner::listModelsForCli(CliAgent cli, QObject *context, std::function<void(const QStringList &)> callback) {
    if (AiMockBackend::enabled()) {
        if (callback) callback({QStringLiteral("mock-model")});
        return;
    }
    if (cli == CliAgent::Claude) {
        // Claude Code has no model-listing subcommand (v2.1.x). These are the
        // documented --model aliases; full model IDs can still be typed.
        if (callback) callback({QStringLiteral("fable"), QStringLiteral("opus"),
                                QStringLiteral("sonnet"), QStringLiteral("haiku")});
        return;
    }
    if (cli != CliAgent::Agy && cli != CliAgent::OpenCode) {
        if (callback) callback({});
        return;
    }

    const QString shell = resolveLoginShell();
    const QString cmd = QString("%1 models").arg(cliId(cli));

    // Self-owned process so destroying `context` (e.g. switching tabs) never destroys a running QProcess
    auto *proc = new QProcess(nullptr);
    QStringList args;
#if defined(Q_OS_WIN)
    args << "-Command" << cmd;
#else
    args << "-lc" << cmd;
#endif

    QPointer<QObject> guard(context);
    QObject::connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
                     proc, [proc, cli, callback, guard](int exitCode, QProcess::ExitStatus) {
        QStringList models;
        if (exitCode == 0) {
            const QString out = QString::fromUtf8(proc->readAllStandardOutput());
            if (cli == CliAgent::Agy) {
                // agy prints tab-separated "id\tlabel" and repeats the base model
                // once per thinking level; collapse those to the base model.
                models = parseAgyModelListing(out);
            } else {
                const QStringList lines = out.split('\n', Qt::SkipEmptyParts);
                for (const QString &raw : lines) {
                    const QString trimmed = raw.trimmed();
                    if (trimmed.isEmpty()) continue;
                    // opencode prints one bare model per line
                    models << trimmed;
                }
            }
        }
        proc->deleteLater();
        if (guard && callback) {
            callback(models);
        }
    });
    QObject::connect(proc, &QProcess::errorOccurred, proc, [proc](QProcess::ProcessError) {
        if (proc->state() == QProcess::NotRunning) {
            proc->deleteLater();
        }
    });

    proc->start(shell, args);
}

// ---------------------------------------------------------------------------
// AiProcess implementation

namespace {
void accumulateUsage(AiUsage &total, const AiUsage &part) {
    if (part.inputTokens > 0)
        total.inputTokens = (total.inputTokens > 0 ? total.inputTokens : 0) + part.inputTokens;
    if (part.outputTokens > 0)
        total.outputTokens = (total.outputTokens > 0 ? total.outputTokens : 0) + part.outputTokens;
    if (part.costUsd > 0.0)
        total.costUsd = (total.costUsd > 0.0 ? total.costUsd : 0.0) + part.costUsd;
    // Context size is a snapshot of the latest step, not a running sum.
    if (part.contextTokens > 0) total.contextTokens = part.contextTokens;
    if (part.cacheReadTokens >= 0) total.cacheReadTokens = part.cacheReadTokens;
}
} // namespace

AiProcess::AiProcess(QObject *parent)
    : QObject(parent)
{
}

AiProcess::~AiProcess() {
    cancel();
}

bool AiProcess::isRunning() const {
    if (m_mockTimer) return true;
    return m_process && m_process->state() != QProcess::NotRunning;
}

void AiProcess::start(CliAgent cli, const AiRunOptions &opts) {
    cancel();

    m_cli = cli;
    m_sessionId = opts.cliSessionId;
    m_stdoutBuffer.clear();
    m_stderrBuffer.clear();
    m_finished = false;
    m_lastUsage = AiUsage();
    m_pendingUsage = AiUsage();
    m_asked.clear();
    m_refused.clear();
    m_saidNo = false;

    if (AiMockBackend::enabled()) {
        startMock(opts);
        return;
    }

#if defined(Q_OS_WIN)
    // No shell in between: PowerShell reads shellQuote's Unix quoting differently, so parts of a
    // prompt would run as commands. A .cmd or .ps1 launcher brings a shell back, so it is refused.
    const QString program = QStandardPaths::findExecutable(cliId(cli));
    if (!program.endsWith(QLatin1String(".exe"), Qt::CaseInsensitive)) {
        const QString problem = program.isEmpty()
            ? QStringLiteral("%1 was not found on PATH").arg(cliId(cli))
            : QStringLiteral("%1 is a script; on Windows only an .exe can be given a prompt safely").arg(program);
        QTimer::singleShot(0, this, [this, problem] {
            if (m_finished) return;
            m_finished = true;
            emit finished(problem, true, AiUsage());
        });
        return;
    }
#endif

    m_process = new QProcess(this);
    if (!opts.cwd.isEmpty()) {
        m_process->setWorkingDirectory(opts.cwd);
    }
    // CLI agents receive the prompt as an argument; they must never block on
    // interactive stdin. `opencode run` reads stdin to EOF even when the prompt
    // is passed on the command line, so an open QProcess stdin pipe makes it
    // hang forever at 0% CPU with no output.
    // Claude asking for approvals is the exception: the prompt and the answers go over that pipe.
    const bool asks = opts.canAsk && cli == CliAgent::Claude;
    if (!asks) m_process->setStandardInputFile(QProcess::nullDevice());

#if defined(Q_OS_UNIX)
    m_process->setChildProcessModifier([] {
        ::setpgid(0, 0);
    });
#endif

    connect(m_process, &QProcess::readyReadStandardOutput, this, &AiProcess::handleReadyReadStandardOutput);
    connect(m_process, &QProcess::readyReadStandardError, this, &AiProcess::handleReadyReadStandardError);
    connect(m_process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, &AiProcess::handleProcessFinished);
    connect(m_process, &QProcess::errorOccurred, this, &AiProcess::handleProcessError);

#if defined(Q_OS_WIN)
    m_process->start(program, buildCommandArgs(cli, opts).mid(1));
#else
    m_process->start(AiRunner::resolveLoginShell(), {QStringLiteral("-lc"), buildCommandLine(cli, opts)});
#endif
    m_pgid = m_process->processId();
    if (asks) write({{"type", "user"}, {"message", QJsonObject{{"role", "user"}, {"content", opts.prompt}}}});
}

void AiProcess::write(const QJsonObject &message) {
    if (m_process) m_process->write(QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n');
}

void AiProcess::answer(const QString &requestId, bool allow) {
    if (!m_asked.contains(requestId)) return;
    const QJsonObject request = m_asked.take(requestId);
    if (!allow) {
        m_refused << request.value("tool_use_id").toString();
        m_saidNo = true;
    }
    const QJsonObject response = allow ? QJsonObject{{"behavior", "allow"}, {"updatedInput", request.value("input")}}
                                       : QJsonObject{{"behavior", "deny"}, {"message", "The user said no."}};
    write({{"type", "control_response"},
           {"response", QJsonObject{{"subtype", "success"}, {"request_id", requestId}, {"response", response}}}});
}

void AiProcess::handleControl(const QJsonObject &message) {
    const QString type = message.value("type").toString(), id = message.value("request_id").toString();
    if (type == "control_cancel_request") {
        if (m_asked.remove(id)) emit askWithdrawn();
        return;
    }
    const QJsonObject request = message.value("request").toObject();
    const QString tool = request.value("tool_name").toString();
    const auto refuse = [this, id](const QString &why) {
        const QJsonObject response{{"behavior", "deny"}, {"message", why}};
        const QJsonObject body{{"subtype", "success"}, {"request_id", id}, {"response", response}};
        write({{"type", "control_response"}, {"response", body}});
    };
    if (request.value("subtype").toString() != "can_use_tool") {
        write({{"type", "control_response"},
               {"response", QJsonObject{{"subtype", "error"}, {"request_id", id}, {"error", "Not supported."}}}});
    } else if (tool == "AskUserQuestion") {
        m_refused << request.value("tool_use_id").toString(); // not worth a note
        refuse("There is no question dialog here. Ask in plain text and wait for the reply.");
    } else {
        m_asked.insert(id, request);
        emit permissionAsked(id, tool, request.value("input").toObject());
    }
}

void AiProcess::startMock(const AiRunOptions &opts) {
    m_mockOpts = opts;
    m_mockSteps = AiMockBackend::scriptFor(opts.prompt);
    m_mockTimer = new QTimer(this);
    m_mockTimer->setSingleShot(true);
    connect(m_mockTimer, &QTimer::timeout, this, &AiProcess::playMockStep);
    m_mockTimer->start(m_mockSteps.first().delayMs);
}

// One step per timer shot, so a run is asynchronous like a real process even with no delays.
void AiProcess::playMockStep() {
    const AiMockBackend::Step step = m_mockSteps.takeFirst();
    if (m_mockSteps.isEmpty()) {
        m_mockTimer->deleteLater();
        m_mockTimer = nullptr;
    } else {
        m_mockTimer->start(m_mockSteps.first().delayMs);
    }

    if (step.writePath.isEmpty()) {
        handleEvent(step.event);
        return;
    }
    QString error;
    if (m_mockOpts.permissionMode == PermissionMode::ReadOnly) {
        emit permissionDenied(QStringLiteral("Write"), step.writePath);
    } else if (AiMockBackend::writeFile(step, m_mockOpts.cwd, &error)) {
        emit toolUsed(QStringLiteral("Write"), step.writePath, QStringLiteral("Write %1").arg(step.writePath));
    } else {
        emit permissionDenied(QStringLiteral("Write"), error);
    }
}

void AiProcess::cancel() {
    if (m_mockTimer) {
        m_mockTimer->stop();
        m_mockTimer->deleteLater();
        m_mockTimer = nullptr;
        m_mockSteps.clear();
        // Like a killed CLI, which still reports that it finished.
        m_finished = true;
        emit finished(QStringLiteral("Cancelled"), true, AiUsage());
    }
    m_asked.clear();
    if (!m_process) return;

    if (m_process->state() != QProcess::NotRunning) {
#if defined(Q_OS_UNIX)
        if (m_pgid > 0) {
            ::kill(-static_cast<pid_t>(m_pgid), SIGTERM);
        }
#endif
        m_process->terminate();
        if (!m_process->waitForFinished(500)) {
#if defined(Q_OS_UNIX)
            if (m_pgid > 0) {
                ::kill(-static_cast<pid_t>(m_pgid), SIGKILL);
            }
#endif
            m_process->kill();
            m_process->waitForFinished(200);
        }
    }
    m_process->deleteLater();
    m_process = nullptr;
    m_pgid = 0;
}

void AiProcess::handleReadyReadStandardOutput() {
    if (!m_process) return;
    m_stdoutBuffer.append(m_process->readAllStandardOutput());

    int newlineIdx = -1;
    while ((newlineIdx = m_stdoutBuffer.indexOf('\n')) != -1) {
        const QByteArray lineBytes = m_stdoutBuffer.left(newlineIdx);
        m_stdoutBuffer.remove(0, newlineIdx + 1);
        processLine(QString::fromUtf8(lineBytes));
    }
}

void AiProcess::handleReadyReadStandardError() {
    if (!m_process) return;
    m_stderrBuffer.append(m_process->readAllStandardError());
}

void AiProcess::processLine(const QString &line) {
    if (m_cli == CliAgent::Claude && line.startsWith(QLatin1String("{\"type\":\"control_"))) {
        return handleControl(QJsonDocument::fromJson(line.toUtf8()).object());
    }
    const auto evOpt = parseLine(m_cli, line);
    if (evOpt.has_value()) handleEvent(evOpt.value());
}

void AiProcess::handleEvent(const AiEvent &ev) {
    switch (ev.type) {
    case AiEventType::Text:
        emit textDelta(ev.text);
        break;
    case AiEventType::Reasoning:
        // Codex and OpenCode report whole thoughts; each starts on its own line.
        emit reasoningDelta(m_cli == CliAgent::Codex || m_cli == CliAgent::OpenCode ? ev.text + QLatin1Char('\n') : ev.text);
        break;
    case AiEventType::ToolUse:
        emit toolUsed(ev.tool, ev.detail, ev.display);
        break;
    case AiEventType::PermissionDenied:
        emit permissionDenied(ev.tool, ev.detail);
        break;
    case AiEventType::RateLimited:
        emit rateLimited(ev.detail, ev.resetsAt);
        break;
    case AiEventType::Session:
        m_sessionId = ev.cliSessionId;
        emit sessionCaptured(ev.cliSessionId, ev.model);
        break;
    case AiEventType::Usage:
        accumulateUsage(m_pendingUsage, ev.usage);
        break;
    case AiEventType::Result: {
        // Start from intermediate steps (OpenCode emits one usage event per
        // step), then add the final step's totals. Its context snapshot wins.
        AiUsage usage = m_pendingUsage;
        accumulateUsage(usage, ev.usage);
        m_pendingUsage = AiUsage();
        m_finished = true;
        m_lastUsage = usage;
        // What was refused here is not news.
        const bool known = std::any_of(m_refused.begin(), m_refused.end(),
                                       [&ev](const QString &use) { return !use.isEmpty() && ev.detail.contains(use); });
        if (!ev.tool.isEmpty() && !known) emit permissionDenied(ev.tool, ev.detail);
        m_asked.clear();
        if (m_process) m_process->closeWriteChannel(); // or it waits for another message
        emit finished(ev.text, ev.isError, usage);
        break;
    }
    case AiEventType::Unknown:
        break;
    }
}

void AiProcess::handleProcessFinished(int exitCode, QProcess::ExitStatus) {
    // Process any remaining bytes in stdout
    if (!m_stdoutBuffer.isEmpty()) {
        processLine(QString::fromUtf8(m_stdoutBuffer));
        m_stdoutBuffer.clear();
    }

    const QString stderrStr = QString::fromUtf8(m_stderrBuffer);
    const auto rateLimitEv = detectRateLimitFromExit(m_cli, exitCode, stderrStr);
    if (rateLimitEv.has_value()) {
        emit rateLimited(rateLimitEv->detail, rateLimitEv->resetsAt);
    }

    if (!m_finished) {
        m_finished = true;
        const bool isError = (exitCode != 0);
        const QString errResult = isError ? (!stderrStr.trimmed().isEmpty() ? stderrStr.trimmed() : QString("Process exited with code %1").arg(exitCode)) : QString();
        AiUsage usage = m_lastUsage;
        accumulateUsage(usage, m_pendingUsage);
        m_pendingUsage = AiUsage();
        emit finished(errResult, isError, usage);
    }
}

void AiProcess::handleProcessError(QProcess::ProcessError error) {
    if (error == QProcess::FailedToStart) {
        m_finished = true;
        emit finished("Failed to start AI CLI process. Make sure it is installed and on your PATH.", true, m_lastUsage);
    }
}

} // namespace AiAgent
