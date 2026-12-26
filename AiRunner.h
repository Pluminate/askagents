#pragma once

#include "AiAdapters.h"
#include "AiMockBackend.h"
#include <QObject>
#include <QProcess>
#include <QString>
#include <QStringList>
#include <functional>

class QTimer;

namespace AiAgent {

class AiProcess : public QObject {
    Q_OBJECT
public:
    explicit AiProcess(QObject *parent = nullptr);
    ~AiProcess() override;

    bool isRunning() const;
    CliAgent currentCli() const { return m_cli; }
    QString sessionId() const { return m_sessionId; }

    void start(CliAgent cli, const AiRunOptions &opts);
    void cancel();

signals:
    void textDelta(const QString &text);
    void reasoningDelta(const QString &text);
    void toolUsed(const QString &tool, const QString &detail, const QString &display);
    void permissionDenied(const QString &tool, const QString &detail);
    void rateLimited(const QString &detail, qint64 resetsAt);
    void sessionCaptured(const QString &sessionId, const QString &model);
    void finished(const QString &resultText, bool isError, const AiAgent::AiUsage &usage);

private slots:
    void handleReadyReadStandardOutput();
    void handleReadyReadStandardError();
    void handleProcessFinished(int exitCode, QProcess::ExitStatus exitStatus);
    void handleProcessError(QProcess::ProcessError error);

private:
    void processLine(const QString &line);
    void handleEvent(const AiEvent &ev);
    void startMock(const AiRunOptions &opts);
    void playMockStep();

    QProcess *m_process = nullptr;
    CliAgent m_cli = CliAgent::Agy;
    QString m_sessionId;
    QByteArray m_stdoutBuffer;
    QByteArray m_stderrBuffer;
    bool m_finished = false;
    AiUsage m_lastUsage;
    AiUsage m_pendingUsage;
    qint64 m_pgid = 0;

    // PL_AI_MOCK playback (no QProcess)
    QTimer *m_mockTimer = nullptr;
    QList<AiMockBackend::Step> m_mockSteps;
    AiRunOptions m_mockOpts;
};

class AiRunner {
public:
    static QString resolveLoginShell();
    static QList<CliAgent> detectInstalledClis(bool forceRefresh = false);
    static void listModelsForCli(CliAgent cli, QObject *context, std::function<void(const QStringList &)> callback);
};

} // namespace AiAgent
