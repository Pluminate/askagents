#pragma once

#include "ComplexityClassifier.h"
#include "ContextPacketBuilder.h"
#include "HarnessSessionStore.h"
#include "HarnessTypes.h"
#include "InstructionComposer.h"
#include "WorktreeManager.h"
#include "../AiRunner.h"
#include "../FastHttpClient.h"
#include "../GoalWorkflow.h"

#include <QMap>
#include <QObject>
#include <QString>
#include <QStringList>
#include <functional>
#include <map>
#include <memory>

namespace AiAgent {

struct AiFileEditEvent {
    QString sessionId;
    QString filePath;       // absolute path resolved against run cwd (worktree or project)
    QString relPath;        // path relative to run cwd
    QString cwd;            // run working directory
    QString toolName;
    QString providerLabel;  // e.g. "Claude", "Codex", "OpenCode"
    QString oldText;        // optional: extracted from tool input JSON
    QString newText;        // optional: extracted from tool input JSON
    bool isWorktree = false;
    bool isValid() const { return !filePath.isEmpty(); }
};

class HarnessOrchestrator : public QObject {
    Q_OBJECT
public:
    explicit HarnessOrchestrator(QObject *parent = nullptr);
    ~HarnessOrchestrator() override;

    void setProjectPath(const QString &projectPath);
    QString projectPath() const { return m_projectPath; }

    // Optional: captures the current application's main window for UI verification.
    // Supplied by the panel so the desktop verifier audits this app (not the whole desktop).
    void setWindowCaptureCallback(std::function<bool(const QString &)> cb) { m_windowCapture = std::move(cb); }

    HarnessConfig config() const;
    void reloadConfig();
    void reenableProvider(CliAgent cli);
    void setProviderEnabled(CliAgent cli, bool enabled);

    // Session lifecycle (multi-session, parallel capable)
    QString createSession(const QString &title = QString());
    bool openSession(const QString &sessionId);
    void closeSessionTab(const QString &sessionId);
    void deleteSession(const QString &sessionId);
    void renameSession(const QString &sessionId, const QString &newTitle);
    void setSessionPinned(const QString &sessionId, bool pinned);
    void setSessionArchived(const QString &sessionId, bool archived);

    QList<SessionSummary> listAllSessions() const;
    static AiFileEditEvent extractFileEditFromTool(const QString &tool, const QString &detail,
                                                   const QString &cwd, const QString &sessionId = QString(),
                                                   const QString &providerLabel = QString(),
                                                   bool isWorktree = false);
    QStringList openTabIds() const;
    const HarnessSession *session(const QString &sessionId) const;
    HarnessSession *mutableSession(const QString &sessionId);
    int runningSessionCount() const;
    bool isSessionRunning(const QString &sessionId) const;

    // Session settings & toggles
    void setSessionPresetActive(const QString &sessionId, const QString &presetId, bool active);
    void setSessionReviewEnabled(const QString &sessionId, bool enabled);
    void setSessionVerifyEnabled(const QString &sessionId, bool enabled);
    void setSessionVerifyUiEnabled(const QString &sessionId, bool enabled);
    void setSessionAutoCompactEnabled(const QString &sessionId, bool enabled);
    void setSessionWorktreeEnabled(const QString &sessionId, bool enabled);
    void setSessionManualOverride(const QString &sessionId,
                                  std::optional<CliAgent> cli,
                                  const QString &model,
                                  std::optional<ReasoningEffort> effort);
    void markSessionRead(const QString &sessionId);

    // True from a request until everything it started is over: scouting, the run itself,
    // review, verification and a pending route. sessionSettled() marks the end.
    bool isSessionBusy(const QString &sessionId) const;
    // Sessions with an agent or a build working; one that only awaits a route does not count.
    int busySessionCount() const;
    void stopAllSessions();

    // Task execution & orchestration. False when nothing was started.
    bool submitPrompt(const QString &sessionId, const QString &prompt, int contextChars = 0,
                      const QStringList &attachedPaths = {}, const QString &scopedCommit = {});
    void confirmRoute(const QString &sessionId, const RouteProposal &proposal);
    void cancelPendingRoute(const QString &sessionId);
    void stopSession(const QString &sessionId);
    void continueInterrupted(const QString &sessionId);

    // Review, verify, fix, compaction, worktree actions
    void runReviewNow(const QString &sessionId);
    void runVerifyNow(const QString &sessionId);
    void runUiVerifyNow(const QString &sessionId);
    void runAutoFix(const QString &sessionId);
    void runFixRemainingVerify(const QString &sessionId);
    void ignoreReviewFindings(const QString &sessionId);
    void compactNow(const QString &sessionId);
    void reinjectFullHistory(const QString &sessionId);
    bool revertFile(const QString &sessionId, const QString &relPath, QString *errorOut = nullptr);
    bool mergeWorktree(const QString &sessionId, QString *errorOut = nullptr);
    bool removeWorktree(const QString &sessionId, QString *errorOut = nullptr);
    // Drop a worktree reference that no longer exists on disk (moved/unmounted
    // checkout) without running git.
    bool forgetWorktree(const QString &sessionId);

signals:
    void sessionsListChanged();
    void sessionUpdated(const QString &sessionId);
    void timelineEventAdded(const QString &sessionId, const AiAgent::TimelineEvent &event);
    void liveTextDelta(const QString &sessionId, const QString &delta);
    void liveReasoningDelta(const QString &sessionId, const QString &delta);
    void routeProposed(const QString &sessionId, const AiAgent::RouteProposal &proposal);
    void runningCountChanged(int count);
    void providerStatusChanged();
    void fileEditDetected(const AiAgent::AiFileEditEvent &event);
    void runFinished(const QString &sessionId);
    void sessionSettled(const QString &sessionId);

private:
    enum class RunPhase {
        Execute,
        Review,
        Fix,
        Verify,
        VerifyUi,
        Compact
    };

    struct ActiveRun {
        AiProcess *process = nullptr;
        RunPhase phase = RunPhase::Execute;
        RouteProposal route;
        QString userPrompt;
        QString textAccum;
        QString reasoningAccum;
        QStringList toolsUsed;
        QStringList filesTouched;
        QMap<QString, QString> preRunDirtyStatus; // path -> porcelain+diff fingerprint before run
        QString verifyScreenshotPath;
        QString verifyTargetLabel;
        qint64 startedMs = 0;
        bool rateLimitedTriggered = false;
        // Prompt composition (chars) recorded for token-usage comparison logs.
        int promptChars = 0;
        int preambleChars = 0;
        int packetChars = 0;
        int commitBlockChars = 0;
        bool freshCliSession = true;
        std::shared_ptr<void> hold;
    };

    void beginProposalOrRun(const QString &sessionId, const QString &prompt, int contextChars);
    void scoutTargetFilesIfNeeded(const QString &sessionId, const QString &prompt, int contextChars);
    void preSummarizeIfNeeded(const QString &sessionId, const QString &prompt, int contextChars,
                              const QStringList &attachedPaths = {}, const QString &scopedCommit = {});
    void runCheapSummarization(const QString &cwd, const QString &prompt,
                               std::function<void(const QString &summary, std::optional<CliAgent> usedCli)> done);
    void summarizeSessionTitleAsync(const QString &sessionId, const QString &prompt, const QString &initialTitle);
    std::optional<CliAgent> resolveSummarizerCli() const;
    void startExecution(const QString &sessionId, const RouteProposal &proposal, const QString &prompt, RunPhase phase);
    void startCompaction(const QString &sessionId, const QString &resumePromptAfter, int resumeContextChars,
                         const QStringList &resumeAttachedPaths = {}, const QString &resumeScopedCommit = {});
    void handleProcessFinished(const QString &sessionId, const QString &resultText, bool isError, const AiUsage &usage);
    void appendEvent(HarnessSession &s, const TimelineEvent &ev);
    void persistSession(const HarnessSession &s);
    void notifyRunningCount();

    // Keeps the session busy until the returned token (and its copies) are gone.
    std::shared_ptr<void> holdSession(const QString &sessionId);
    void settleIfDone(const QString &sessionId);
    // Takes the cross-process lock and picks up changes another process saved.
    bool claimSession(const QString &sessionId);
    void refreshFromDisk(const QString &sessionId);

    QString m_projectPath;
    HarnessConfig m_config;
    HarnessSessionStore m_store;
    QMap<QString, HarnessSession> m_sessions;
    QStringList m_openTabs;
    // Shared with the hold tokens, which can outlive this object's members.
    std::shared_ptr<QMap<QString, int>> m_holds = std::make_shared<QMap<QString, int>>();
    std::map<QString, std::unique_ptr<QLockFile>> m_locks;
    QMap<QString, ActiveRun> m_activeRuns;
    QMap<QString, QPair<QString, int>> m_postCompactPrompt;
    FastHttpClient *m_compactHttp = nullptr;
    std::function<bool(const QString &)> m_windowCapture;
};

} // namespace AiAgent
