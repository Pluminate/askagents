#pragma once

#include "AiAdapters.h"
#include "AiMockBackend.h"
#include <QJsonObject>
#include <QHash>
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
    // The answer to permissionAsked. Nothing is ever allowed without one.
    void answer(const QString &requestId, bool allow);
    bool isAsking(const QString &requestId) const { return m_asked.contains(requestId); }
    // You denied something in this run: no other agent may carry it on, as it would not ask.
    bool saidNo() const { return m_saidNo; }

signals:
    void permissionAsked(const QString &requestId, const QString &tool, const QJsonObject &input);
    void askWithdrawn();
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
    void handleControl(const QJsonObject &message);
    void write(const QJsonObject &message);
    QHash<QString, QJsonObject> m_asked; // by request id, what it asked about
    QStringList m_refused;               // tool uses refused here, by you or for want of a dialog
    bool m_saidNo = false;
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
