#include "AiAdapters.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

namespace AiAgent {

QString cliId(CliAgent cli) {
    switch (cli) {
    case CliAgent::Claude: return "claude";
    case CliAgent::Codex: return "codex";
    case CliAgent::Agy: return "agy";
    case CliAgent::OpenCode: return "opencode";
    }
    return "agy";
}

QString cliLabel(CliAgent cli) {
    switch (cli) {
    case CliAgent::Claude: return "Claude Code";
    case CliAgent::Codex: return "Codex";
    case CliAgent::Agy: return "AGY";
    case CliAgent::OpenCode: return "OpenCode";
    }
    return "AGY";
}

CliAgent cliFromId(const QString &id) {
    const QString lower = id.toLower().trimmed();
    if (lower == "claude") return CliAgent::Claude;
    if (lower == "codex") return CliAgent::Codex;
    if (lower == "opencode") return CliAgent::OpenCode;
    return CliAgent::Agy;
}

QList<CliAgent> allClis() {
    return {CliAgent::Agy, CliAgent::Claude, CliAgent::Codex, CliAgent::OpenCode};
}

QString permissionModeString(PermissionMode mode) {
    switch (mode) {
    case PermissionMode::Ask: return "ask";
    case PermissionMode::AutoEdit: return "autoEdit";
    case PermissionMode::ReadOnly: return "readOnly";
    case PermissionMode::FullAuto: return "fullAuto";
    }
    return "autoEdit";
}

PermissionMode permissionModeFromString(const QString &str) {
    if (str == "ask") return PermissionMode::Ask;
    if (str == "readOnly") return PermissionMode::ReadOnly;
    if (str == "fullAuto") return PermissionMode::FullAuto;
    return PermissionMode::AutoEdit;
}

bool isProviderUnavailableError(const QString &error) {
    static const QRegularExpression re(
        R"((?<![a-z0-9])(rate[ _-]?limit(ed|s)?|usage[ _-]limit|session limit|hit your (\w+ )?limit|quota|too many requests|429|)"
        R"(resource[ _]exhausted|credit balance|authentication|unauthorized|not logged in|please (log ?in|authenticate|run /login)|)"
        R"(invalid api[ _-]?key|no credentials|ineligibletier)(?![a-z0-9]))",
        QRegularExpression::CaseInsensitiveOption);
    return re.match(error).hasMatch();
}

QString reasoningEffortString(ReasoningEffort effort) {
    switch (effort) {
    case ReasoningEffort::Low: return "low";
    case ReasoningEffort::Medium: return "medium";
    case ReasoningEffort::High: return "high";
    case ReasoningEffort::XHigh: return "xhigh";
    case ReasoningEffort::Max: return "max";
    case ReasoningEffort::Default: return "default";
    }
    return "default";
}

ReasoningEffort reasoningEffortFromString(const QString &str) {
    const QString l = str.toLower().trimmed();
    if (l == "low") return ReasoningEffort::Low;
    if (l == "medium") return ReasoningEffort::Medium;
    if (l == "high") return ReasoningEffort::High;
    if (l == "xhigh") return ReasoningEffort::XHigh;
    if (l == "max") return ReasoningEffort::Max;
    return ReasoningEffort::Default;
}

namespace {

const QStringList &agyThinkingLevels() {
    static const QStringList levels = {
        QStringLiteral("low"), QStringLiteral("medium"), QStringLiteral("high"),
        QStringLiteral("xhigh"), QStringLiteral("max")
    };
    return levels;
}

} // namespace

QString agyThinkingLevelForModel(const QString &modelId) {
    const QString lower = modelId.trimmed().toLower();
    for (const QString &level : agyThinkingLevels()) {
        const QString suffix = QLatin1Char('-') + level;
        if (lower.size() > suffix.size() && lower.endsWith(suffix)) {
            return level;
        }
    }
    return {};
}

QString stripAgyThinkingSuffix(const QString &modelId) {
    const QString trimmed = modelId.trimmed();
    const QString level = agyThinkingLevelForModel(trimmed);
    if (level.isEmpty()) return trimmed;
    return trimmed.left(trimmed.size() - level.size() - 1);
}

QStringList parseAgyModelListing(const QString &output) {
    QStringList models;
    static const QRegularExpression labelLevel(
        QStringLiteral(R"(\((low|medium|high|xhigh|max)\)\s*$)"),
        QRegularExpression::CaseInsensitiveOption);
    const QStringList lines = output.split('\n', Qt::SkipEmptyParts);
    for (const QString &raw : lines) {
        const QString trimmed = raw.trimmed();
        if (trimmed.isEmpty()) continue;
        const QStringList parts = trimmed.split('\t');
        const QString id = parts.value(0).trimmed();
        if (id.isEmpty()) continue;

        // The label ("Gemini 4 Neon (High)") confirms a thinking-level variant;
        // require it when present so an ordinary id that happens to end in a
        // level word is never collapsed by accident.
        const QString label = parts.value(1).trimmed();
        const QString idLevel = agyThinkingLevelForModel(id);
        const auto match = labelLevel.match(label);
        QString canonical = id;
        if (!idLevel.isEmpty()
            && (label.isEmpty() || (match.hasMatch() && match.captured(1).toLower() == idLevel))) {
            canonical = stripAgyThinkingSuffix(id);
        }
        if (models.contains(canonical)) continue;
        models.append(canonical);
    }
    return models;
}

QString shellQuote(const QString &value) {
    QString escaped = value;
    escaped.replace("'", "'\\''");
    return "'" + escaped + "'";
}

// Every CLI runs headless, so nothing can answer a permission prompt: Ask is
// treated as ReadOnly, and only FullAuto drops the CLI's own safety checks.
// Note that agy and opencode write files when given no flag at all.
static QStringList permissionFlags(CliAgent cli, const AiRunOptions &opts) {
    const bool fullAuto = opts.permissionMode == PermissionMode::FullAuto;
    const bool readOnly = opts.permissionMode == PermissionMode::ReadOnly
                       || opts.permissionMode == PermissionMode::Ask;
    QStringList flags;
    switch (cli) {
    case CliAgent::Claude:
        if (fullAuto) {
            flags << "--dangerously-skip-permissions";
        } else if (readOnly) {
            // Not --permission-mode plan: that answers with a plan instead of the result.
            return {"--tools", "Read,Grep,Glob", "--strict-mcp-config"};
        } else {
            flags << "--permission-mode" << "acceptEdits";
        }
        if (!opts.allowedTools.isEmpty()) {
            flags << "--allowedTools" << opts.allowedTools.join(',');
        }
        break;
    case CliAgent::Codex: {
        if (fullAuto) {
            flags << "--dangerously-bypass-approvals-and-sandbox";
            break;
        }
        const QString sandbox = readOnly ? "read-only" : "workspace-write";
        // `codex exec resume` has no --sandbox option.
        if (opts.cliSessionId.isEmpty()) flags << "--sandbox" << sandbox;
        else flags << "-c" << QString("sandbox_mode=\"%1\"").arg(sandbox);
        break;
    }
    case CliAgent::Agy:
        if (fullAuto) flags << "--dangerously-skip-permissions";
        else if (readOnly) flags << "--mode" << "plan" << "--sandbox";
        else flags << "--mode" << "accept-edits";
        break;
    case CliAgent::OpenCode:
        if (fullAuto) flags << "--auto";
        else if (readOnly) flags << "--agent" << "plan";
        break;
    }
    return flags;
}

QStringList buildCommandArgs(CliAgent cli, const AiRunOptions &opts) {
    QStringList args;
    const QString effortStr = opts.reasoningEffort != ReasoningEffort::Default ? reasoningEffortString(opts.reasoningEffort) : QString();

    switch (cli) {
    case CliAgent::Claude: {
        args << "claude" << "-p" << opts.prompt << "--output-format" << "stream-json" << "--include-partial-messages" << "--verbose";
        if (!opts.cliSessionId.isEmpty()) {
            args << "--resume" << opts.cliSessionId;
        }
        if (!opts.model.isEmpty()) {
            args << "--model" << opts.model;
        }
        if (!effortStr.isEmpty()) {
            args << "--effort" << effortStr;
        }
        args.append(permissionFlags(CliAgent::Claude, opts));
        break;
    }
    case CliAgent::Codex: {
        const bool isResume = !opts.cliSessionId.isEmpty();
        if (isResume) {
            args << "codex" << "exec" << "resume" << opts.cliSessionId << "--json" << "--skip-git-repo-check" << opts.prompt;
        } else {
            args << "codex" << "exec" << "--json" << "--skip-git-repo-check" << opts.prompt;
        }
        if (!opts.model.isEmpty()) {
            args << "--model" << opts.model;
        }
        if (!effortStr.isEmpty()) {
            args << "-c" << QString("model_reasoning_effort=\"%1\"").arg(effortStr);
        }
        if (opts.showThinking) {
            args << "-c" << "model_reasoning_summary=\"auto\"";
        }
        args.append(permissionFlags(CliAgent::Codex, opts));
        break;
    }
    case CliAgent::Agy: {
        args << "agy" << "-p" << opts.prompt << "--output-format" << "stream-json";
        if (!opts.cliSessionId.isEmpty()) {
            args << "--conversation" << opts.cliSessionId;
        }
        if (!opts.model.isEmpty()) {
            args << "--model" << opts.model;
        }
        if (!effortStr.isEmpty()) {
            args << "--effort" << effortStr;
        }
        args.append(permissionFlags(CliAgent::Agy, opts));
        break;
    }
    case CliAgent::OpenCode: {
        args << "opencode" << "run" << opts.prompt << "--format" << "json";
        if (!opts.cliSessionId.isEmpty()) {
            args << "--session" << opts.cliSessionId;
        }
        if (!opts.model.isEmpty()) {
            // OpenCode 2.x spells the reasoning variant as a model suffix
            // (provider/model#variant); `--variant` is not a run flag.
            QString model = opts.model;
            if (!effortStr.isEmpty() && !model.contains('#') && model.contains('/')) {
                model += QLatin1Char('#') + effortStr;
            }
            args << "--model" << model;
        }
        if (!effortStr.isEmpty() || opts.showThinking) {
            args << "--thinking";
        }
        args.append(permissionFlags(CliAgent::OpenCode, opts));
        break;
    }
    }
    return args;
}

QString buildCommandLine(CliAgent cli, const AiRunOptions &opts) {
    const QStringList rawArgs = buildCommandArgs(cli, opts);
    QStringList quoted;
    for (int i = 0; i < rawArgs.size(); ++i) {
        if (i == 0) {
            quoted << rawArgs[i];
        } else {
            quoted << shellQuote(rawArgs[i]);
        }
    }
    return quoted.join(' ');
}

static QString describeOpenCodeTool(const QString &tool, const QJsonObject &state) {
    const QJsonObject input = state.value("input").toObject();
    const QJsonObject metadata = state.value("metadata").toObject();
    const QString status = state.value("status").toString("running");
    const QString verb = (status == "completed") ? "Done" : (status == "error") ? "Failed" : "Running";

    QString rawTarget;
    if (tool == "bash") {
        rawTarget = input.value("command").toString(input.value("cmd").toString());
    } else {
        if (state.contains("title")) rawTarget = state.value("title").toString();
        else if (metadata.contains("filepath")) rawTarget = metadata.value("filepath").toString();
        else if (input.contains("filePath")) rawTarget = input.value("filePath").toString();
        else if (input.contains("file_path")) rawTarget = input.value("file_path").toString();
        else if (input.contains("path")) rawTarget = input.value("path").toString();
        else if (input.contains("query")) rawTarget = input.value("query").toString();
    }
    const QString target = rawTarget.simplified().trimmed();
    const QString summary = !target.isEmpty() ? QString("%1: %2").arg(tool, target) : tool;
    const QString err = state.value("error").toString().simplified().trimmed();
    const QString result = !err.isEmpty() ? QString("%1: %2 — %3").arg(verb, summary, err) : QString("%1: %2").arg(verb, summary);
    return (result.length() > 220) ? result.left(217) + "…" : result;
}

std::optional<AiEvent> parseLine(CliAgent cli, const QString &line) {
    const QString trimmed = line.trimmed();
    if (trimmed.isEmpty()) return std::nullopt;

    // Codex plain text error line check before JSON parse
    if (cli == CliAgent::Codex) {
        static const QRegularExpression codexError(R"(^\S+Z ERROR )");
        static const QRegularExpression codexDenial(R"(rejected by user approval settings|sandbox)", QRegularExpression::CaseInsensitiveOption);
        if (codexError.match(trimmed).hasMatch() && codexDenial.match(trimmed).hasMatch()) {
            AiEvent ev;
            ev.type = AiEventType::PermissionDenied;
            ev.tool = "unknown";
            ev.detail = trimmed;
            return ev;
        }
    }

    QJsonParseError parseErr;
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8(), &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
        return std::nullopt;
    }
    const QJsonObject obj = doc.object();

    switch (cli) {
    case CliAgent::Claude: {
        const QString type = obj.value("type").toString();
        if (type == "stream_event") {
            const QJsonObject event = obj.value("event").toObject();
            if (event.value("type").toString() == "content_block_delta") {
                const QJsonObject delta = event.value("delta").toObject();
                if (delta.value("type").toString() == "thinking_delta") {
                    const QString thinking = delta.value("thinking").toString();
                    if (!thinking.isEmpty()) {
                        AiEvent ev;
                        ev.type = AiEventType::Reasoning;
                        ev.text = thinking;
                        return ev;
                    }
                }
            }
            return std::nullopt;
        }
        if (type == "assistant") {
            const QJsonObject msg = obj.value("message").toObject();
            const QJsonArray content = msg.value("content").toArray();
            QString fullText;
            for (const auto &c : content) {
                const QJsonObject co = c.toObject();
                if (co.value("type").toString() == "tool_use") {
                    AiEvent ev;
                    ev.type = AiEventType::ToolUse;
                    ev.tool = co.value("name").toString("unknown");
                    ev.detail = QString::fromUtf8(QJsonDocument(co.value("input").toObject()).toJson(QJsonDocument::Compact));
                    return ev;
                }
                if (co.value("type").toString() == "text") {
                    fullText += co.value("text").toString();
                }
            }
            if (!fullText.isEmpty()) {
                AiEvent ev;
                ev.type = AiEventType::Text;
                ev.text = fullText;
                return ev;
            }
            return std::nullopt;
        }
        if (type == "rate_limit_event") {
            const QJsonObject info = obj.value("rate_limit_info").toObject();
            if (info.value("status").toString() == "rejected") {
                AiEvent ev;
                ev.type = AiEventType::RateLimited;
                ev.detail = info.value("status").toString();
                ev.resetsAt = static_cast<qint64>(info.value("resetsAt").toDouble());
                return ev;
            }
            return std::nullopt;
        }
        if (type == "system" && obj.value("subtype").toString() == "init" && obj.contains("session_id")) {
            AiEvent ev;
            ev.type = AiEventType::Session;
            ev.cliSessionId = obj.value("session_id").toString();
            ev.model = obj.value("model").toString();
            return ev;
        }
        if (type == "result") {
            AiEvent ev;
            ev.type = AiEventType::Result;
            ev.text = obj.value("result").toString();
            ev.isError = obj.value("is_error").toBool(false);
            const QJsonArray denials = obj.value("permission_denials").toArray();
            if (!denials.isEmpty()) {
                const QJsonObject last = denials.last().toObject();
                ev.tool = last.value("tool_name").toString("unknown");
                ev.detail = QString::fromUtf8(QJsonDocument(last).toJson(QJsonDocument::Compact));
            }

            if (obj.contains("usage") && obj.value("usage").isObject()) {
                const QJsonObject usage = obj.value("usage").toObject();
                const qint64 baseInput = static_cast<qint64>(usage.value("input_tokens").toDouble(-1));
                const qint64 cacheCreate = static_cast<qint64>(usage.value("cache_creation_input_tokens").toDouble(0));
                const qint64 cacheRead = static_cast<qint64>(usage.value("cache_read_input_tokens").toDouble(0));
                ev.usage.inputTokens = (baseInput >= 0) ? (baseInput + cacheCreate + cacheRead) : -1;
                ev.usage.contextTokens = ev.usage.inputTokens;
                ev.usage.cacheReadTokens = cacheRead;
                ev.usage.outputTokens = static_cast<qint64>(usage.value("output_tokens").toDouble(-1));
            }
            if (obj.contains("total_cost_usd")) {
                ev.usage.costUsd = obj.value("total_cost_usd").toDouble(-1.0);
            }
            return ev;
        }
        break;
    }
    case CliAgent::Codex: {
        const QString type = obj.value("type").toString();
        if (type == "thread.started" && obj.contains("thread_id")) {
            AiEvent ev;
            ev.type = AiEventType::Session;
            ev.cliSessionId = obj.value("thread_id").toString();
            return ev;
        }
        if (type == "item.completed" && obj.value("item").isObject()) {
            const QJsonObject item = obj.value("item").toObject();
            const QString itemType = item.value("type").toString();
            if (itemType == "agent_message" && item.contains("text")) {
                AiEvent ev;
                ev.type = AiEventType::Text;
                ev.text = item.value("text").toString();
                return ev;
            }
            if (itemType == "reasoning" && !item.value("text").toString().isEmpty()) {
                AiEvent ev;
                ev.type = AiEventType::Reasoning;
                ev.text = item.value("text").toString();
                return ev;
            }
            if (itemType == "command_execution" || itemType == "file_change" || itemType == "mcp_tool_call") {
                AiEvent ev;
                ev.type = AiEventType::ToolUse;
                ev.tool = itemType;
                ev.detail = QString::fromUtf8(QJsonDocument(item).toJson(QJsonDocument::Compact));
                return ev;
            }
            return std::nullopt;
        }
        if (type == "error") {
            const QString msg = obj.value("message").toString();
            static const QRegularExpression rateLim(R"(rate.?limit|usage.?limit|429)", QRegularExpression::CaseInsensitiveOption);
            static const QRegularExpression denial(R"(denied|not approved|rejected)", QRegularExpression::CaseInsensitiveOption);
            if (rateLim.match(msg).hasMatch()) {
                AiEvent ev;
                ev.type = AiEventType::RateLimited;
                ev.detail = msg;
                return ev;
            }
            if (denial.match(msg).hasMatch()) {
                AiEvent ev;
                ev.type = AiEventType::PermissionDenied;
                ev.tool = "unknown";
                ev.detail = msg;
                return ev;
            }
            AiEvent ev;
            ev.type = AiEventType::Result;
            ev.text = msg;
            ev.isError = true;
            return ev;
        }
        if (type == "turn.failed") {
            const QJsonObject err = obj.value("error").toObject();
            AiEvent ev;
            ev.type = AiEventType::Result;
            ev.text = err.value("message").toString("turn failed");
            ev.isError = true;
            return ev;
        }
        if (type == "turn.completed") {
            AiEvent ev;
            ev.type = AiEventType::Result;
            ev.isError = false;
            if (obj.contains("usage") && obj.value("usage").isObject()) {
                const QJsonObject usage = obj.value("usage").toObject();
                ev.usage.inputTokens = static_cast<qint64>(usage.value("input_tokens").toDouble(-1));
                ev.usage.outputTokens = static_cast<qint64>(usage.value("output_tokens").toDouble(-1));
                if (usage.contains("cached_input_tokens")) {
                    ev.usage.cacheReadTokens = static_cast<qint64>(usage.value("cached_input_tokens").toDouble(-1));
                } else {
                    const QJsonObject details = usage.value("input_tokens_details").toObject();
                    if (details.contains("cached_tokens"))
                        ev.usage.cacheReadTokens = static_cast<qint64>(details.value("cached_tokens").toDouble(-1));
                }
                if (ev.usage.inputTokens >= 0) ev.usage.contextTokens = ev.usage.inputTokens;
            }
            return ev;
        }
        break;
    }
    case CliAgent::Agy: {
        const QString event = obj.value("event").toString();
        if (event == "init" && obj.contains("conversation_id")) {
            AiEvent ev;
            ev.type = AiEventType::Session;
            ev.cliSessionId = obj.value("conversation_id").toString();
            return ev;
        }
        if (event == "step_update" && obj.value("step_update").isObject()) {
            const QJsonObject step = obj.value("step_update").toObject();
            const QString stepType = step.value("step_type").toString();
            if (stepType == "agent_response" && step.contains("text_delta")) {
                const QString delta = step.value("text_delta").toString();
                if (!delta.isEmpty()) {
                    AiEvent ev;
                    ev.type = AiEventType::Text;
                    ev.text = delta;
                    return ev;
                }
            }
            if (stepType == "tool" && step.value("state").toString() == "DONE") {
                AiEvent ev;
                ev.type = AiEventType::ToolUse;
                ev.tool = step.value("tool_name").toString("unknown");
                const QJsonObject info = step.value("tool_info").toObject();
                ev.detail = QString::fromUtf8(QJsonDocument(info).toJson(QJsonDocument::Compact));
                const QJsonObject params = info.value("parameters").toObject();
                QStringList paramVals;
                for (auto it = params.begin(); it != params.end(); ++it) {
                    paramVals << it.value().toVariant().toString();
                }
                const QString paramSummary = paramVals.join(' ');
                ev.display = !paramSummary.isEmpty() ? QString("%1: %2").arg(ev.tool, paramSummary) : ev.tool;
                return ev;
            }
            return std::nullopt;
        }
        if (event == "result" && obj.value("result").isObject()) {
            const QJsonObject res = obj.value("result").toObject();
            const QString status = res.value("status").toString();
            const QJsonObject usageObj = res.value("usage").toObject();
            if (status == "SUCCESS") {
                AiEvent ev;
                ev.type = AiEventType::Result;
                ev.text = "";
                ev.isError = false;
                if (usageObj.contains("input_tokens")) ev.usage.inputTokens = usageObj.value("input_tokens").toInteger(-1);
                if (usageObj.contains("output_tokens")) ev.usage.outputTokens = usageObj.value("output_tokens").toInteger(-1);
                if (usageObj.contains("cache_read_tokens")) ev.usage.cacheReadTokens = usageObj.value("cache_read_tokens").toInteger(-1);
                if (ev.usage.inputTokens >= 0)
                    ev.usage.contextTokens = ev.usage.inputTokens + qMax<qint64>(0, ev.usage.cacheReadTokens);
                if (res.contains("cost_usd")) ev.usage.costUsd = res.value("cost_usd").toDouble(-1.0);
                return ev;
            }
            const QString errText = res.contains("error") && !res.value("error").toString().isEmpty() ? res.value("error").toString() : status;
            static const QRegularExpression rateLim(R"(rate.?limit|quota|429)", QRegularExpression::CaseInsensitiveOption);
            if (rateLim.match(errText).hasMatch()) {
                AiEvent ev;
                ev.type = AiEventType::RateLimited;
                ev.detail = errText;
                return ev;
            }
            AiEvent ev;
            ev.type = AiEventType::Result;
            ev.text = errText;
            ev.isError = true;
            return ev;
        }
        break;
    }
    case CliAgent::OpenCode: {
        if (obj.contains("sessionID") && obj.value("type").toString() == "step_start") {
            AiEvent ev;
            ev.type = AiEventType::Session;
            ev.cliSessionId = obj.value("sessionID").toString();
            return ev;
        }
        const QString type = obj.value("type").toString();
        const QJsonObject part = obj.value("part").toObject();
        if (type == "text" && part.contains("text")) {
            AiEvent ev;
            ev.type = AiEventType::Text;
            ev.text = part.value("text").toString();
            return ev;
        }
        if ((type == "reasoning" || type == "thinking") && part.contains("text")) {
            AiEvent ev;
            ev.type = AiEventType::Reasoning;
            ev.text = part.value("text").toString();
            return ev;
        }
        if (type == "tool_use" && !part.isEmpty()) {
            const QJsonObject state = part.value("state").toObject();
            const QString stateErr = state.value("error").toString();
            static const QRegularExpression perm(R"(permission|denied)", QRegularExpression::CaseInsensitiveOption);
            if (state.value("status").toString() == "error" && perm.match(stateErr).hasMatch()) {
                AiEvent ev;
                ev.type = AiEventType::PermissionDenied;
                ev.tool = part.value("tool").toString("unknown");
                ev.detail = stateErr;
                return ev;
            }
            AiEvent ev;
            ev.type = AiEventType::ToolUse;
            ev.tool = part.value("tool").toString("unknown");
            ev.detail = QString::fromUtf8(QJsonDocument(state).toJson(QJsonDocument::Compact));
            ev.display = describeOpenCodeTool(ev.tool, state);
            return ev;
        }
        if (type == "step_finish") {
            // OpenCode emits one step_finish per agentic step, each carrying that
            // step's tokens/cost. Accumulate intermediate steps and attach them to
            // the final Result so the session token counter reflects the whole run.
            auto applyStepUsage = [&part](AiUsage &usage) {
                const QJsonObject tokens = part.value("tokens").toObject();
                if (!tokens.isEmpty()) {
                    const QJsonObject cache = tokens.value("cache").toObject();
                    const qint64 cacheRead = cache.value("read").toInteger(0);
                    const qint64 input = tokens.value("input").toInteger(0)
                        + cacheRead
                        + cache.value("write").toInteger(0);
                    const qint64 output = tokens.value("output").toInteger(0)
                        + tokens.value("reasoning").toInteger(0);
                    if (input > 0) {
                        usage.inputTokens = input;
                        // This step's full context, not the accumulated run total.
                        usage.contextTokens = input;
                    }
                    if (output > 0) usage.outputTokens = output;
                    if (cacheRead > 0) usage.cacheReadTokens = cacheRead;
                }
                if (part.contains("cost")) usage.costUsd = part.value("cost").toDouble(0.0);
            };

            const QString reason = part.value("reason").toString();
            if (reason == "stop") {
                AiEvent ev;
                ev.type = AiEventType::Result;
                ev.text = "";
                ev.isError = false;
                applyStepUsage(ev.usage);
                return ev;
            }
            if (reason == "error") {
                AiEvent ev;
                ev.type = AiEventType::Result;
                ev.text = "OpenCode stopped after an error.";
                ev.isError = true;
                applyStepUsage(ev.usage);
                return ev;
            }
            AiEvent ev;
            ev.type = AiEventType::Usage;
            applyStepUsage(ev.usage);
            if (ev.usage.inputTokens < 0 && ev.usage.outputTokens < 0 && ev.usage.costUsd <= 0.0)
                return std::nullopt;
            return ev;
        }
        if (type == "error" || obj.contains("error")) {
            const QString detail = obj.value("error").isString() ? obj.value("error").toString() : QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
            static const QRegularExpression rateLim(R"(rate.?limit|429)", QRegularExpression::CaseInsensitiveOption);
            if (rateLim.match(detail).hasMatch()) {
                AiEvent ev;
                ev.type = AiEventType::RateLimited;
                ev.detail = detail;
                return ev;
            }
            AiEvent ev;
            ev.type = AiEventType::Result;
            ev.text = detail;
            ev.isError = true;
            return ev;
        }
        break;
    }
    }
    return std::nullopt;
}

std::optional<AiEvent> detectRateLimitFromExit(CliAgent cli, int exitCode, const QString &stderrStr) {
    const QString text = stderrStr.toLower();
    static const QRegularExpression rateLim(R"(rate limit|rate_limit|usage limit|429|too many requests)", QRegularExpression::CaseInsensitiveOption);
    if (rateLim.match(text).hasMatch()) {
        AiEvent ev;
        ev.type = AiEventType::RateLimited;
        ev.detail = stderrStr.trimmed();
        return ev;
    }
    if (cli == CliAgent::Codex && exitCode == 1 && text.contains("quota")) {
        AiEvent ev;
        ev.type = AiEventType::RateLimited;
        ev.detail = stderrStr.trimmed();
        return ev;
    }
    static const QRegularExpression authErr(R"(ineligibletier|not logged in|please authenticate|no credentials|auth.*required|unsupported for gemini code assist)", QRegularExpression::CaseInsensitiveOption);
    if (authErr.match(text).hasMatch()) {
        AiEvent ev;
        ev.type = AiEventType::RateLimited;
        ev.detail = !stderrStr.trimmed().isEmpty() ? stderrStr.trimmed() : "Authentication error — check this CLI's login status.";
        return ev;
    }
    return std::nullopt;
}

} // namespace AiAgent
