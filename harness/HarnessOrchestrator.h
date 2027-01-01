#pragma once

#include "ComplexityClassifier.h"
#include "ContextPacketBuilder.h"
#include "HarnessSessionStore.h"
#include "HarnessTypes.h"
#include "InstructionComposer.h"
#include "TaskPlan.h"
#include "WorktreeManager.h"
#include "../AiRunner.h"
#include "../FastHttpClient.h"
#include "../GoalWorkflow.h"

#include <QJsonObject>
#include <QPointer>
#include <QFile>
#include <QLockFile>
#include <QMap>
#include <QObject>
#include <QSet>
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
    // The user's own instruction presets, shared with the IDE. Adding one that exists replaces its text;
    // a new one is on in new sessions. Removing returns false if there is no such preset.
    void setShowReasoning(bool show);
    void addCustomPreset(const QString &id, const QString &text);
    bool removeCustomPreset(const QString &id);

    // Session lifecycle (multi-session, parallel capable)
    QString createSession(const QString &title = QString());
    QString forkSession(const QString &sessionId);
    bool openSession(const QString &sessionId);
    // With replaceLast, closing the only tab opens a blank session in its place.
    void closeSessionTab(const QString &sessionId, bool replaceLast = true, bool suggest = true);
    void deleteSession(const QString &sessionId);
    bool softDeleteSession(const QString &sessionId);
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
    // The model the running CLI says it is using; empty when nothing runs or it does not say.
    QString reportedModel(const QString &sessionId) const { return m_activeRuns.value(sessionId).reportedModel; }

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

    // Splits larger requests into steps, for a front end that shows them (see TaskPlan).
    void setPlanningSupported(bool on) { m_planning = on; }
    void setPlanSteps(bool on); // the user's own switch
    // What new sessions start with: a preset id, or "autocompact".
    void setDefaultOption(const QString &id, bool on);
    // The steps of the request at work, or awaiting an answer; none while they are being thought up.
    const TaskPlan *plan(const QString &sessionId) const;
    bool isThinkingUpPlan(const QString &sessionId) const;

    // Task execution & orchestration. False when nothing was started.
    bool submitPrompt(const QString &sessionId, const QString &prompt, int contextChars = 0,
                      const QStringList &attachedPaths = {}, const QString &scopedCommit = {},
                      const QString &shownAs = {}); // what the user typed, if the prompt was made from it
    void confirmRoute(const QString &sessionId, const RouteProposal &proposal);
    void cancelPendingRoute(const QString &sessionId);
    void stopSession(const QString &sessionId);
    void continueInterrupted(const QString &sessionId);

    // Review, verify, fix, compaction, worktree actions
    void runReviewNow(const QString &sessionId, const QString &focus = {});
    void runVerifyNow(const QString &sessionId);
    void runUiVerifyNow(const QString &sessionId);
    void runAutoFix(const QString &sessionId);
    void runFixRemainingVerify(const QString &sessionId);
    void ignoreReviewFindings(const QString &sessionId);
    void compactNow(const QString &sessionId);
    // Cuts a long paste down to the lines a cheap model picks. Without a cli, the summarizer is asked.
    void compactPaste(const QString &cwd, const QString &text, std::optional<CliAgent> cli, const QString &model,
                      std::function<void(const QString &compacted, const QString &error)> done);
    // Has a cheap model put right the words that speech recognition misheard, going by the session's last
    // turns and what is already typed. `done` gets what was heard when there is no model, or no usable answer.
    void correctTranscript(const QString &sessionId, const QString &heard, const QString &draft,
                           std::function<void(const QString &text)> done);
    // Suggests a short follow-up prompt for the user based on the session's recent turns.
    void suggestNextMessage(const QString &sessionId, std::function<void(const QString &suggestion)> done);
    // Queues changes to what is remembered, from the user's own messages, for them to accept.
    void suggestMemories(const QString &sessionId, const QString &projectPath, qint64 since,
                         std::function<void(int added, const QString &error)> done);
    // Background git helpers: neither touches sessions, turns, timeline events, or chat output.
    void writeCommitMessage(const QString &cwd, const QString &diff, const QString &recentSubjects,
                            std::function<void(const QString &message)> done);
    void resolveConflicts(const QString &cwd, const QStringList &files,
                          std::function<void(bool ok, const QString &error)> done);
    void reinjectFullHistory(const QString &sessionId);
    bool revertFile(const QString &sessionId, const QString &relPath, QString *errorOut = nullptr);
    bool mergeWorktree(const QString &sessionId, QString *errorOut = nullptr);
    bool removeWorktree(const QString &sessionId, QString *errorOut = nullptr);
    // Drop a worktree reference that no longer exists on disk (moved/unmounted
    // checkout) without running git.
    bool forgetWorktree(const QString &sessionId);

    // The "/name args" that was typed, behind the prompt it was expanded into. Claude is given it as typed,
    // so that its own command runs, and with it any hook that watches for it. Call before submitPrompt.
    void setSlashCommand(const QString &sessionId, const QString &expanded, const QString &typed);
    // Whether the next prompt was spoken: the agent is then told that words may be misheard.
    void setDictated(const QString &sessionId, bool dictated);
    // Set by a UI that can put Claude's approval requests to you; without one they are refused, as before.
    void setCanAsk(bool can) { m_canAsk = can; }
    void answerPermission(const QString &requestId, bool allow);
    bool isAsking(const QString &requestId) const;

signals:
    void sessionsListChanged();
    void memoriesSuggested(int count);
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
    void permissionAsked(const QString &sessionId, const QString &requestId, const QString &tool, const QJsonObject &input);
    void askWithdrawn();

private:
    enum class RunPhase {
        Execute,
        Review,
        Fix,
        Verify,
        VerifyUi,
        Compact,
        Plan
    };

    // A session's claim to be writing in a checkout, for as long as anything holds it.
    struct WritingMark {
        QLockFile lock;
        QString shared; // exists once another session has written there too
        WritingMark(const QString &base) : lock(base + QStringLiteral(".writing")), shared(base + QStringLiteral(".shared")) {}
        ~WritingMark() { QFile::remove(shared); }
    };

    struct ActiveRun {
        AiProcess *process = nullptr;
        RunPhase phase = RunPhase::Execute;
        RouteProposal route;
        QString userPrompt;
        QString textAccum;
        bool toolSinceText = false; // the next words are a paragraph of their own
        QString reasoningAccum;
        QStringList toolsUsed;
        QStringList filesTouched;
        QStringList filesEdited;   // absolute paths its edit tools wrote to
        std::shared_ptr<WritingMark> writing; // held by a run that may write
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
        QString reportedModel; // what the CLI says it ran; empty if it does not say
        std::shared_ptr<void> hold;
    };

    // One step's agent at work.
    struct StepRun {
        ActiveRun run;
        bool cheap = false;
        bool live = false;       // its words are shown as they come
        bool native = false;     // carries on the session's own conversation with that agent
        QString headBefore;      // Git: what was checked out when the step first began
        QList<CliAgent> failed;  // agents that tried it already
        QString trouble;         // what went wrong for the last one
    };

    struct PlanRun {
        enum class Check { None, Step, BeforeCommit }; // what has to settle before the next step
        TaskPlan plan;
        QString prompt;  // with the context found for it
        QString request; // as typed
        QMap<int, StepRun> runs;
        std::shared_ptr<void> hold;
        QMap<QString, QString> dirty; // as of the last changes shown
        QStringList changed;
        QStringList tools;
        QStringList files;
        QStringList edited;        // as ActiveRun::filesEdited, since the last changes shown
        std::shared_ptr<WritingMark> writing; // from the start of the plan: its snapshot spans the steps
        QSet<QString> conversations; // native sessions this plan has used
        std::optional<CliAgent> main;
        bool started = false;
        bool unchecked = false; // changes that no review or verification has seen
        Check check = Check::None;
        int checkStep = -1;
        bool unverified = false; // the verification ran, and did not confirm everything
    };

    bool ensureWorktree(HarnessSession &s); // false: the run must not start
    static QMap<QString, QString> dirtyFiles(const QString &cwd);
    // Git cannot say who changed a file, so sessions writing in one checkout are noted on disk,
    // where other processes see it too.
    std::shared_ptr<WritingMark> beginWriting(const QString &sessionId);
    // Notes on both sides who else is writing in this checkout right now.
    void noteOtherWriters(const WritingMark &mine) const;
    void noteTool(HarnessSession &s, ActiveRun &r, const QString &tool, const QString &detail, const QString &display,
                  int step = -1, bool quiet = false);
    void noteRateLimit(HarnessSession &s, ActiveRun &r, const QString &detail, qint64 resetsAt);
    void noteDenied(HarnessSession &s, const ActiveRun &r, const QString &tool, const QString &detail);
    void recordRun(HarnessSession &s, const QString &phaseKey, const ActiveRun &run, const AiUsage &usage, bool isError);
    QStringList recordChanges(HarnessSession &s, const ActiveRun &run);
    bool startChecks(const QString &sessionId, bool changed, TaskComplexity complexity);
    QString checkObjective(const HarnessSession &s) const;

    void planOrRun(const QString &sessionId, const QString &prompt, int contextChars);
    void planAnswered(const QString &sessionId, const QString &answer);
    void proposePlan(const QString &sessionId);
    void startPlan(const QString &sessionId);
    void advancePlan(const QString &sessionId);
    void startStep(const QString &sessionId, int index, const StepRun &before);
    void stepFinished(const QString &sessionId, int index, const QString &resultText, bool isError, const AiUsage &usage);
    void checksDone(const QString &sessionId);
    void finishPlan(const QString &sessionId);
    void recordPlanTurn(HarnessSession &s, const PlanRun &run);
    bool stopPlan(const QString &sessionId);
    // The agent and model for a step; none if every candidate has failed at it.
    std::optional<RouteProposal> stepRoute(const HarnessSession &s, const PlanRun &run, const PlanStep &step,
                                           const QList<CliAgent> &failed, bool *cheap) const;
    QString stepPrompt(const PlanRun &run, int index, bool cheap, bool resumed, const StepRun &before) const;
    TimelineEvent stepEvent(TimelineEventKind kind, const QString &title, const QString &body, int step) const;

    void beginProposalOrRun(const QString &sessionId, const QString &prompt, int contextChars);
    void scoutTargetFilesIfNeeded(const QString &sessionId, const QString &prompt, int contextChars);
    void preSummarizeIfNeeded(const QString &sessionId, const QString &prompt, int contextChars,
                              const QStringList &attachedPaths = {}, const QString &scopedCommit = {});
    void runCheapSummarization(const QString &cwd, const QString &prompt,
                               std::function<void(const QString &summary, std::optional<CliAgent> usedCli)> done,
                               FastHttpClient *http = nullptr,
                               std::optional<CliAgent> only = std::nullopt, const QString &model = {},
                               int timeoutMs = 25000);
    void suggestMemoriesQuietly(const QString &sessionId);
    void summarizeSessionTitleAsync(const QString &sessionId, const QString &prompt, const QString &initialTitle);
    std::optional<CliAgent> resolveSummarizerCli() const;
    void startExecution(const QString &sessionId, const RouteProposal &proposal, const QString &prompt, RunPhase phase);
    void startCompaction(const QString &sessionId, const QString &resumePromptAfter, int resumeContextChars,
                         const QStringList &resumeAttachedPaths = {}, const QString &resumeScopedCommit = {},
                         int keepLastTurns = 0); // 0: the configured number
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
    // Counts the stops per session, so that work still under way for an earlier request starts nothing.
    QMap<QString, int> m_stops;
    void watchAsks(AiProcess *process, const QString &sessionId);
    bool m_canAsk = false;
    QMap<QString, QPointer<AiProcess>> m_asks; // by request id
    QString dictationNote(const QString &sessionId) const;
    QSet<QString> m_dictated;
    QMap<QString, std::pair<QString, QString>> m_slash; // by session: the expanded prompt, and the command
    std::shared_ptr<QMap<QString, int>> m_holds = std::make_shared<QMap<QString, int>>();
    std::map<QString, std::unique_ptr<QLockFile>> m_locks;
    std::map<QString, std::weak_ptr<WritingMark>> m_writing; // by session
    QMap<QString, ActiveRun> m_activeRuns;
    std::map<QString, PlanRun> m_plans;
    bool m_planning = false;
    QMap<QString, QPair<QString, int>> m_postCompactPrompt;
    FastHttpClient *m_compactHttp = nullptr;
    std::function<bool(const QString &)> m_windowCapture;
};

} // namespace AiAgent
