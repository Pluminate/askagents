#pragma once

#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>
#include <optional>

namespace AiAgent {

enum class CliAgent {
    Claude,
    Codex,
    Agy,
    OpenCode
};

enum class PermissionMode {
    Ask,
    AutoEdit,
    ReadOnly,
    FullAuto
};

enum class ReasoningEffort {
    Default,
    Low,
    Medium,
    High,
    XHigh,
    Max
};

struct AiRunOptions {
    QString prompt;
    QString appendSystemPrompt; // added to the agent's own; Claude only
    QString cwd;
    QString cliSessionId;
    PermissionMode permissionMode = PermissionMode::AutoEdit;
    QStringList allowedTools;
    QString model;
    ReasoningEffort reasoningEffort = ReasoningEffort::Default;
    QString apiKey;
    bool canAsk = false; // Claude only: approvals it needs are asked for over stdin, and the run waits
    bool showThinking = false; // asks the agents that keep their thinking to themselves
};

enum class AiEventType {
    Text,
    Reasoning,
    ToolUse,
    PermissionDenied,
    RateLimited,
    Session,
    Usage,
    Result,
    Unknown
};

struct AiUsage {
    qint64 inputTokens = -1;
    qint64 outputTokens = -1;
    double costUsd = -1.0;
    // Cache-read tokens (already included in contextTokens). -1 = not reported.
    qint64 cacheReadTokens = -1;
    // Total tokens the model had to look at this run (fresh input + cached input).
    // This is what grows with session length; -1 = not reported.
    qint64 contextTokens = -1;
};

struct AiEvent {
    AiEventType type = AiEventType::Unknown;
    QString text;
    QString tool;
    QString detail;
    QString display;
    QString cliSessionId;
    QString model; // Session: the model the CLI says it is running
    bool isError = false;
    AiUsage usage;
    qint64 resetsAt = 0;
    QString raw;
};

QString cliId(CliAgent cli);
QString cliLabel(CliAgent cli);
CliAgent cliFromId(const QString &id);
QList<CliAgent> allClis();

QString permissionModeString(PermissionMode mode);
PermissionMode permissionModeFromString(const QString &str);

// True when a CLI's error says the provider itself is unusable for a while
// (quota, rate limit, login), as opposed to one run failing.
bool isProviderUnavailableError(const QString &error);

QString reasoningEffortString(ReasoningEffort effort);
ReasoningEffort reasoningEffortFromString(const QString &str);

// AGY lists one model id per reasoning level ("gemini-4-neon-high"). The
// picker shows the base id and the selected effort is passed with --effort,
// matching AGY's own model picker. Returns "low", "medium", "high", "xhigh",
// "max", or an empty string when the id has no thinking-level suffix.
QString agyThinkingLevelForModel(const QString &modelId);
QString stripAgyThinkingSuffix(const QString &modelId);
// Decode `agy models` output ("id\tLabel (High)") into unique base model ids,
// preserving listing order.
QStringList parseAgyModelListing(const QString &output);

QString shellQuote(const QString &value);
QStringList buildCommandArgs(CliAgent cli, const AiRunOptions &opts);
QString buildCommandLine(CliAgent cli, const AiRunOptions &opts);

std::optional<AiEvent> parseLine(CliAgent cli, const QString &line);
std::optional<AiEvent> detectRateLimitFromExit(CliAgent cli, int exitCode, const QString &stderrStr);

} // namespace AiAgent
