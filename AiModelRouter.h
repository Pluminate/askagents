#pragma once

#include "AiAdapters.h"

#include <QList>
#include <QMap>
#include <QString>
#include <optional>

namespace AiAgent {

enum class ModelTier {
    Auto,
    Fast,
    Balanced,
    Reasoning
};

enum class AiTaskKind {
    InlineEdit,
    QuickAssist,
    DirectChat,
    PlanDraft,
    PlanExecute,
    GoalExecute,
    GoalReview,
    GoalFix,
    GoalVerify
};

enum class ExecutionBackend {
    Cli,
    Http
};

struct TierProfile {
    CliAgent cli = CliAgent::Agy;
    QString cliModel;
    ReasoningEffort effort = ReasoningEffort::Default;
};

struct FastHttpConfig {
    bool enabled = false;
    QString endpoint = QStringLiteral("https://openrouter.ai/api/v1/chat/completions");
    QString model = QStringLiteral("anthropic/claude-haiku-4.5");
    QString apiKey;
};

struct ActionOverride {
    QString provider; // "agy", "claude", "codex", "opencode", "fastHttp", "apiKey", or empty (default)
    QString model;    // optional model override
};

struct RouterConfig {
    ModelTier defaultTier = ModelTier::Auto;
    FastHttpConfig fastHttp;
    QMap<ModelTier, TierProfile> tiers;
    QMap<QString, ActionOverride> actionOverrides;
};

struct RouteRequest {
    AiTaskKind task = AiTaskKind::DirectChat;
    ModelTier requestedTier = ModelTier::Auto;
    QString prompt;
    int contextChars = 0;
    // Active CLI session provider: kept sticky when not rate-limited to preserve prompt caching.
    std::optional<CliAgent> lockedCli;
    // Explicit manual override (bypasses tier defaults when set).
    std::optional<CliAgent> manualCli;
    QString manualModel;
    std::optional<ReasoningEffort> manualEffort;
};

struct RouteDecision {
    ModelTier resolvedTier = ModelTier::Balanced;
    ExecutionBackend backend = ExecutionBackend::Cli;
    CliAgent cli = CliAgent::Agy;
    QString model;
    ReasoningEffort effort = ReasoningEffort::Default;
    QString httpEndpoint;
    QString httpApiKey;
    bool fellBack = false;
    bool cacheSticky = false;
    QString reason;
};

QString modelTierId(ModelTier tier);
QString modelTierLabel(ModelTier tier);
ModelTier modelTierFromId(const QString &id);

class AiModelRouter {
public:
    static RouterConfig loadConfig();
    static void saveConfig(const RouterConfig &cfg);
    static RouterConfig defaultConfig();

    // Pure classification: never returns ModelTier::Auto.
    static ModelTier classifyTask(AiTaskKind task, const QString &prompt, int contextChars = 0);

    // Maps a Pro task kind to its Settings > AI action override ID.
    static QString actionIdForTask(AiTaskKind task);

    // Rate-limit / exhaustion tracking (persisted cooldowns with manual re-enable).
    static void recordRateLimit(CliAgent cli, qint64 resetsAtEpochMs = 0, qint64 nowMs = 0);
    static bool isRateLimited(CliAgent cli, qint64 nowMs = 0);
    static qint64 rateLimitRemainingMs(CliAgent cli, qint64 nowMs = 0);
    static void clearRateLimit(CliAgent cli);
    static void clearRateLimits();

    // Resolve a request against explicit config, installed CLIs, and current time (for testing).
    static RouteDecision resolve(const RouteRequest &req,
                                 const RouterConfig &cfg,
                                 const QList<CliAgent> &installedClis,
                                 qint64 nowMs = 0);

    // Convenience overload loading config and detecting installed CLIs.
    static RouteDecision resolve(const RouteRequest &req);
};

} // namespace AiAgent
