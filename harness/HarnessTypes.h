#pragma once

#include "../AiAdapters.h"
#include "../AiModelRouter.h"

#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>
#include <optional>

namespace AiAgent {

// The longest title given to a session automatically; tabs are made to fit it.
inline constexpr int kSessionTitleMax = 20;

// How long a session removed from history stays resumable before permanent deletion.
inline constexpr qint64 kDeletedSessionRetentionMs = 10LL * 24 * 60 * 60 * 1000;

enum class OrchestratorMode {
    Manual,
    Suggest,
    Auto
};

enum class TaskComplexity {
    Trivial,
    Low,
    Medium,
    High
};

enum class ImageProcessingMode {
    LocalOcr,  // Local OS OCR + code matching (0 vision tokens when text is recognized)
    Hybrid,    // Local OS OCR code hints + AI Vision inspection
    AiVision   // Full AI Vision processing
};

struct InstructionPreset {
    QString id;
    QString label;
    QString shortChip;
    QString promptText;
    bool defaultEnabled = false;
    bool builtIn = true;
    bool isWorktreeFlag = false;
    bool isPrFlag = false;
    bool isPlanFlag = false;
    // Workflow instructions are handled by the orchestrator (review/verify
    // stages) instead of being injected as prompt text.
    bool isReviewFlag = false;
    bool isVerifyFlag = false;
    bool isVerifyUiFlag = false;

    bool isWorkflowFlag() const { return isReviewFlag || isVerifyFlag || isVerifyUiFlag; }
};

// How one budget level spends: which agent is tried first, and the model each one runs.
struct BudgetProfile {
    QList<CliAgent> order;
    QMap<CliAgent, QString> models; // empty: the CLI's own default
    ReasoningEffort effort = ReasoningEffort::Default; // only for Codex; Agy's model names carry it
};

struct HarnessConfig {
    OrchestratorMode orchestratorMode = OrchestratorMode::Suggest;
    int autoRunDelaySec = 3;

    // Review settings (cost-optimized reliable defaults)
    bool reviewEnabledByDefault = false;
    bool reviewUseDifferentProvider = true;
    std::optional<CliAgent> preferredReviewer;
    ModelTier reviewTier = ModelTier::Fast;
    int maxReviewFixCycles = 2;
    TaskComplexity minReviewComplexity = TaskComplexity::Medium;

    // Verification settings (complete harness: Execute -> Review -> Verify -> Verify UI)
    bool verifyEnabledByDefault = false;
    bool verifyRunBuildCommand = true;
    QString verifyCustomCommand; // empty = auto-detect (cmake/ctest, cargo, npm, gradle, pytest)
    ModelTier verifyTier = ModelTier::Fast;

    // Visual UI Verification (ADB Android, Desktop, iOS, Web, or custom script)
    bool verifyUiEnabledByDefault = false;
    QString verifyUiTarget = QStringLiteral("auto"); // auto, android, desktop, ios, web
    QString verifyUiCustomCommand;

    // Context & auto-compact (compact early to keep per-turn input tokens low)
    bool autoCompactEnabled = true;
    int autoCompactThresholdPct = 55;
    int autoCompactKeepLastTurns = 4;
    int defaultContextWindowTokens = 128000;

    // Providers enabled/disabled
    QMap<CliAgent, bool> enabledProviders;

    // Budget: empty leaves routing by task difficulty, else saver, balanced or quality.
    QString budget;
    BudgetProfile budgetProfile; // of the level above

    // Common instructions
    QStringList enabledPresetIds;
    QList<InstructionPreset> customPresets;
    QString customGlobalInstructions;

    // Token-saving: cheap summarizer & split-task explorer (Scout -> Execute)
    std::optional<CliAgent> summarizerProvider; // defaults to Fast tier / opencode when unset
    QString summarizerModel;
    bool splitExploreEnabled = true; // default ON: use cheap AI to locate target files first
    bool preSummarizeLargeFiles = true;
    // Large attached files: send an exact-line outline (no extra LLM call) instead of an LLM summary.
    bool outlineLargeFiles = true;
    // Start a fresh CLI session with a compact handoff once the last run's context (input + cache
    // tokens) exceeds this many tokens. 0 disables.
    int freshHandoffContextTokens = 50000;
    int preSummarizeMinChars = 4000;
    ImageProcessingMode imageProcessingMode = ImageProcessingMode::Hybrid;

    // UI behaviour
    bool showReasoning = true;
    bool planSteps = true; // split larger requests into steps
    bool compactCards = false;

    bool isProviderEnabled(CliAgent cli) const {
        return enabledProviders.value(cli, true);
    }

    static QList<InstructionPreset> builtInPresets();
    static QStringList budgetLevels();
    // The defaults of a level, with what the user changed. These are saved on their own, not by saveGlobal.
    static BudgetProfile loadBudget(const QString &level);
    static void saveBudget(const QString &level); // empty switches budgets off
    static void saveBudgetOrder(const QString &level, const QList<CliAgent> &order);
    static void saveBudgetModel(const QString &level, CliAgent cli, const QString &model);
    static HarnessConfig load(const QString &projectPath = QString());
    static void saveGlobal(const HarnessConfig &cfg);
    // System-wide JSON overrides (AppData/ai.json); projectPath is only used by
    // load() to import a legacy project override once.
    static void saveOverrides(const HarnessConfig &cfg);
};

struct RouteProposal {
    TaskComplexity complexity = TaskComplexity::Medium;
    ModelTier tier = ModelTier::Balanced;
    CliAgent provider = CliAgent::Agy;
    QString model;
    ReasoningEffort effort = ReasoningEffort::Medium;
    QString reason;
    bool userOverridden = false;
    bool fellBack = false;
    bool isHandoff = false;
    std::optional<CliAgent> previousProvider;
    QList<CliAgent> failedReviewers;

};

enum class TimelineEventKind {
    UserMessage,
    RouteProposed,
    AssistantText,
    Reasoning,
    ToolCall,
    ChangesDiff,
    ReviewFindings,
    VerifyReport,
    CompactionMarker,
    SystemNotice,
    Error
};

struct TimelineEvent {
    QString id;
    qint64 timestampMs = 0;
    TimelineEventKind kind = TimelineEventKind::SystemNotice;
    std::optional<CliAgent> provider;
    QString model;
    QString title;
    QString body;
    QString detail;
    bool collapsed = false;
    QJsonObject meta;

    QJsonObject toJson() const;
    static TimelineEvent fromJson(const QJsonObject &obj);
};

struct SessionTurn {
    QString id;
    qint64 timestampMs = 0;
    QString role; // "user" or "assistant"
    std::optional<CliAgent> provider;
    QString model;
    QString text;
    QStringList toolsSummary;
    QStringList filesTouched;
    bool compacted = false;

    QJsonObject toJson() const;
    static SessionTurn fromJson(const QJsonObject &obj);
};

enum class SessionRunState {
    Idle,
    AwaitingRouteConfirm,
    Running,
    Reviewing,
    Fixing,
    Verifying,
    Compacting,
    Interrupted,
    Completed,
    Error
};

struct HarnessSession {
    QString id;
    QString title;
    bool titleIsManual = false; // renamed by the user: never replaced automatically
    qint64 createdMs = 0;
    qint64 updatedMs = 0;
    bool pinned = false;
    bool archived = false;
    bool isOpenTab = true;
    qint64 deletedAtMs = 0;

    QString projectPath;
    QString worktreePath;
    QString worktreeBranch;

    // Shared provider-neutral context + native session cache per CLI
    std::optional<CliAgent> lastProvider;
    QMap<CliAgent, QString> cliSessionIds;
    QMap<CliAgent, int> cliLastSyncedTurnIndex;
    QString rollingSummary;
    QList<SessionTurn> turns;
    QList<TimelineEvent> timeline;

    // Per-session overrides
    QStringList activePresetIds;
    bool reviewEnabled = false;
    bool verifyEnabled = false;
    bool verifyUiEnabled = false;
    bool autoCompactEnabled = true;
    bool worktreeEnabled = false;
    std::optional<CliAgent> manualProvider;
    QString manualModel;
    std::optional<ReasoningEffort> manualEffort;

    // Usage & context tracking
    qint64 totalInputTokens = 0;
    qint64 totalOutputTokens = 0;
    // Provider-reported usage split by harness phase (execute/review/fix/verify/compact).
    QMap<QString, qint64> phaseInputTokens;
    QMap<QString, qint64> phaseOutputTokens;
    double totalCostUsd = 0.0;
    int estimatedContextTokens = 0;
    // Provider-reported context size (input + cached tokens) of the last Execute/Fix run on the
    // native CLI session. Grows with session length; drives the proactive fresh-session handoff.
    qint64 lastContextTokens = 0;

    // Runtime state
    SessionRunState state = SessionRunState::Idle;
    bool hasUnread = false;
    QString pendingPrompt;
    std::optional<RouteProposal> pendingProposal;
    qint64 pendingRouteDeadlineMs = 0;   // auto-run countdown for an interactive proposal; 0 = none
    QStringList openReviewFindings;
    QStringList openVerifyRemaining;
    int reviewFixCycle = 0;

    QString effectiveCwd() const {
        return !worktreePath.isEmpty() ? worktreePath : projectPath;
    }

    QJsonObject toJson() const;
    static HarnessSession fromJson(const QJsonObject &obj);
};

struct SessionSummary {
    QString id;
    QString title;
    QString projectPath;
    qint64 createdMs = 0;
    qint64 updatedMs = 0;
    bool pinned = false;
    bool archived = false;
    bool isOpenTab = false;
    qint64 deletedAtMs = 0;
    std::optional<CliAgent> lastProvider;
    int turnCount = 0;
    QString worktreeBranch;
    SessionRunState state = SessionRunState::Idle;

    QJsonObject toJson() const;
    static SessionSummary fromJson(const QJsonObject &obj);
};

QString orchestratorModeId(OrchestratorMode mode);
QString orchestratorModeLabel(OrchestratorMode mode);
OrchestratorMode orchestratorModeFromId(const QString &id);

QString taskComplexityId(TaskComplexity c);
QString taskComplexityLabel(TaskComplexity c);
TaskComplexity taskComplexityFromId(const QString &id);

QString imageProcessingModeId(ImageProcessingMode mode);
QString imageProcessingModeLabel(ImageProcessingMode mode);
ImageProcessingMode imageProcessingModeFromId(const QString &id);

QString timelineEventKindId(TimelineEventKind kind);
TimelineEventKind timelineEventKindFromId(const QString &id);

QString sessionRunStateId(SessionRunState state);
QString sessionRunStateLabel(SessionRunState state);
SessionRunState sessionRunStateFromId(const QString &id);

QString generateShortId(const QString &prefix = QStringLiteral("s"));

} // namespace AiAgent
