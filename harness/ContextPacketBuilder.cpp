#include "ContextPacketBuilder.h"

#include <QDateTime>
#include <QSet>

namespace AiAgent {

namespace {

int charsToTokens(int chars) {
    return qMax(0, (chars + 3) / 4);
}

QString formatTurnLine(const SessionTurn &t, int maxTextChars = 2500) {
    QString speaker;
    if (t.role == QLatin1String("user")) {
        speaker = QStringLiteral("User");
    } else if (t.provider.has_value()) {
        speaker = QStringLiteral("Assistant (%1)").arg(cliLabel(*t.provider));
    } else {
        speaker = QStringLiteral("Assistant");
    }

    QString body = t.text.trimmed();
    if (body.size() > maxTextChars) {
        body = QStringLiteral("[truncated] …\n") + body.right(maxTextChars);
    }

    QString out = QStringLiteral("### %1\n%2").arg(speaker, body);
    if (!t.filesTouched.isEmpty()) {
        out += QStringLiteral("\nFiles touched: %1").arg(t.filesTouched.join(QStringLiteral(", ")));
    }
    if (!t.toolsSummary.isEmpty()) {
        out += QStringLiteral("\nTools used: %1").arg(t.toolsSummary.mid(0, 8).join(QStringLiteral("; ")));
    }
    return out;
}

} // namespace

int ContextPacketBuilder::estimateContextTokens(const HarnessSession &session) {
    int chars = session.rollingSummary.size();
    for (const SessionTurn &t : session.turns) {
        if (t.compacted) continue;
        chars += t.text.size();
        for (const QString &tool : t.toolsSummary) chars += tool.size();
        for (const QString &f : t.filesTouched) chars += f.size();
    }
    return charsToTokens(chars);
}

int ContextPacketBuilder::contextUsagePercent(const HarnessSession &session, const HarnessConfig &cfg) {
    const int window = qMax(1000, cfg.defaultContextWindowTokens);
    const int est = session.estimatedContextTokens > 0
        ? session.estimatedContextTokens
        : estimateContextTokens(session);
    return qBound(0, static_cast<int>((static_cast<qint64>(est) * 100) / window), 100);
}

bool ContextPacketBuilder::needsAutoCompact(const HarnessSession &session, const HarnessConfig &cfg) {
    if (!session.autoCompactEnabled) return false;
    int uncompacted = 0;
    for (const SessionTurn &t : session.turns) {
        if (!t.compacted) ++uncompacted;
    }
    if (uncompacted <= cfg.autoCompactKeepLastTurns) return false;
    return contextUsagePercent(session, cfg) >= cfg.autoCompactThresholdPct;
}

QString ContextPacketBuilder::buildForProvider(const HarnessSession &session,
                                               CliAgent targetCli,
                                               const QString &gitDiffStat,
                                               int maxPacketChars) {
    const bool hasNativeSession = !session.cliSessionIds.value(targetCli).trimmed().isEmpty();
    const int lastSynced = session.cliLastSyncedTurnIndex.value(targetCli, 0);
    const int totalTurns = session.turns.size();

    // Case 1: Native CLI session is already up-to-date with all turns (same provider, no handoff needed)
    if (hasNativeSession && lastSynced >= totalTurns) {
        return QString();
    }

    // Case 2: No prior turns and no summary (brand new session)
    if (totalTurns == 0 && session.rollingSummary.trimmed().isEmpty() && session.openReviewFindings.isEmpty()) {
        return QString();
    }

    // Case 3: Native CLI session exists, but another provider ran turns in between -> send delta only
    if (hasNativeSession && lastSynced > 0 && lastSynced < totalTurns) {
        QString out = QStringLiteral("<shared_context_delta>\n");
        out += QStringLiteral("Another AI provider worked on this session since your last turn. Here is what happened in between:\n\n");
        const int deltaCount = totalTurns - lastSynced;
        const int startIdx = deltaCount > 4 ? (totalTurns - 4) : lastSynced;
        if (startIdx > lastSynced) {
            out += QStringLiteral("(%1 earlier intervening turn(s) omitted; workspace files contain their edits.)\n\n")
                       .arg(startIdx - lastSynced);
        }
        for (int i = startIdx; i < totalTurns; ++i) {
            out += formatTurnLine(session.turns[i], 900) + QStringLiteral("\n\n");
        }
        if (!gitDiffStat.trimmed().isEmpty()) {
            out += QStringLiteral("Current workspace diff summary:\n```\n%1\n```\n").arg(gitDiffStat.trimmed().left(800));
        }
        if (!session.openReviewFindings.isEmpty()) {
            out += QStringLiteral("Open review findings:\n- %1\n").arg(session.openReviewFindings.join(QStringLiteral("\n- ")));
        }
        out += QStringLiteral("</shared_context_delta>");
        if (out.size() > maxPacketChars) {
            out = out.left(maxPacketChars - 64) + QStringLiteral("\n… [delta truncated]\n</shared_context_delta>");
        }
        return out;
    }

    // Case 4: Fresh CLI session on targetCli (provider switch / handoff or post-compaction).
    // Keep it compact: summarize older uncompacted turns locally and include only the last 2 turns
    // trimmed, so switching providers mid-session doesn't dump thousands of stale tokens.
    QString out = QStringLiteral("<shared_session_context>\n");
    out += QStringLiteral("You are continuing an existing Pluminate IDE session");
    if (session.lastProvider.has_value() && *session.lastProvider != targetCli) {
        out += QStringLiteral(" (handed off from %1)").arg(cliLabel(*session.lastProvider));
    }
    out += QStringLiteral(". The workspace files already contain all prior edits.\n\n");

    QList<int> uncompactedIdx;
    for (int i = 0; i < session.turns.size(); ++i) {
        if (!session.turns[i].compacted) uncompactedIdx.append(i);
    }

    const int keepRecent = 2;
    QString summary = (uncompactedIdx.size() > keepRecent)
        ? buildLocalFallbackSummary(session, keepRecent).trimmed()
        : session.rollingSummary.trimmed();
    if (summary.size() > 1800) {
        summary = summary.left(1800) + QStringLiteral("\n… [summary truncated]");
    }
    if (!summary.isEmpty()) {
        out += QStringLiteral("## Session Summary\n%1\n\n").arg(summary);
    }

    // Collect files touched across turns
    QStringList allFiles;
    QSet<QString> seenFiles;
    for (const SessionTurn &t : session.turns) {
        for (const QString &f : t.filesTouched) {
            if (!seenFiles.contains(f)) {
                seenFiles.insert(f);
                allFiles.append(f);
            }
        }
    }
    if (!allFiles.isEmpty()) {
        const int extra = qMax(0, int(allFiles.size()) - 20);
        out += QStringLiteral("## Files Touched So Far\n- %1%2\n\n")
                   .arg(allFiles.mid(0, 20).join(QStringLiteral("\n- ")),
                        extra > 0 ? QStringLiteral("\n- … and %1 more").arg(extra) : QString());
    }

    if (!gitDiffStat.trimmed().isEmpty()) {
        out += QStringLiteral("## Current Git Diff Summary\n```\n%1\n```\n\n").arg(gitDiffStat.trimmed().left(800));
    }

    if (!session.openReviewFindings.isEmpty()) {
        out += QStringLiteral("## Open Code Review Findings\n- %1\n\n").arg(session.openReviewFindings.join(QStringLiteral("\n- ")));
    }

    // Include only the most recent uncompacted turns (older ones are in Session Summary above)
    QStringList recentBlocks;
    const int recentStart = qMax(0, int(uncompactedIdx.size()) - keepRecent);
    for (int k = recentStart; k < uncompactedIdx.size(); ++k) {
        recentBlocks << formatTurnLine(session.turns[uncompactedIdx[k]], 900);
    }
    if (!recentBlocks.isEmpty()) {
        out += QStringLiteral("## Recent Conversation Turns\n%1\n").arg(recentBlocks.join(QStringLiteral("\n\n")));
    }

    out += QStringLiteral("</shared_session_context>");
    if (out.size() > maxPacketChars) {
        out = out.left(maxPacketChars - 80) + QStringLiteral("\n… [context packet truncated]\n</shared_session_context>");
    }
    return out;
}

QString ContextPacketBuilder::buildCompactHandoff(const HarnessSession &session,
                                                  CliAgent targetCli,
                                                  const QString &gitDiffStat,
                                                  int maxChars) {
    Q_UNUSED(targetCli);
    QString out = QStringLiteral("<session_handoff>\n"
                                 "You are continuing earlier work in this workspace. Files already contain all prior edits; "
                                 "the conversation was reset to save tokens, so rely on the notes below and read code only as needed.\n\n");

    QList<int> idx;
    for (int i = 0; i < session.turns.size(); ++i) {
        if (!session.turns[i].compacted) idx.append(i);
    }
    const int keepRecent = 2;
    QString summary = buildLocalFallbackSummary(session, keepRecent).trimmed();
    if (summary.size() > 1800) summary = summary.left(1800) + QStringLiteral("\n… [summary truncated]");
    if (!summary.isEmpty()) out += QStringLiteral("## Earlier work\n%1\n\n").arg(summary);

    QStringList recent;
    for (int k = qMax(0, int(idx.size()) - keepRecent); k < idx.size(); ++k) {
        recent << formatTurnLine(session.turns[idx[k]], 600);
    }
    if (!recent.isEmpty()) out += QStringLiteral("## Latest turns\n%1\n\n").arg(recent.join(QStringLiteral("\n\n")));

    QStringList files;
    QSet<QString> seen;
    for (const SessionTurn &t : session.turns) {
        for (const QString &f : t.filesTouched) {
            if (!seen.contains(f)) { seen.insert(f); files << f; }
        }
    }
    if (!files.isEmpty()) {
        const int extra = qMax(0, int(files.size()) - 15);
        out += QStringLiteral("## Files touched\n- %1%2\n\n")
                   .arg(files.mid(0, 15).join(QStringLiteral("\n- ")),
                        extra > 0 ? QStringLiteral("\n- … and %1 more").arg(extra) : QString());
    }
    if (!gitDiffStat.trimmed().isEmpty()) {
        out += QStringLiteral("## Uncommitted changes\n```\n%1\n```\n\n").arg(gitDiffStat.trimmed().left(600));
    }
    if (!session.openReviewFindings.isEmpty()) {
        out += QStringLiteral("## Open review findings\n- %1\n\n").arg(session.openReviewFindings.join(QStringLiteral("\n- ")));
    }
    out += QStringLiteral("</session_handoff>");
    if (out.size() > maxChars) {
        out = out.left(maxChars - 40) + QStringLiteral("\n… [handoff truncated]\n</session_handoff>");
    }
    return out;
}

QString ContextPacketBuilder::buildCompactionPrompt(const HarnessSession &session, int keepLastTurns) {
    QList<int> uncompactedIdx;
    for (int i = 0; i < session.turns.size(); ++i) {
        if (!session.turns[i].compacted) uncompactedIdx.append(i);
    }
    const int toCompactCount = uncompactedIdx.size() - qMax(1, keepLastTurns);
    if (toCompactCount <= 0) return QString();

    QString out = QStringLiteral(
        "Summarize the following conversation history into a concise, information-dense engineering summary "
        "so another AI coding agent can seamlessly continue the work.\n"
        "Preserve: (1) user goals & constraints, (2) architectural decisions, (3) files created/modified, "
        "(4) test/build status, and (5) open issues or next steps.\n"
        "Respond with ONLY the concise markdown summary (no preamble).\n\n");

    if (!session.rollingSummary.trimmed().isEmpty()) {
        out += QStringLiteral("## Existing Summary\n%1\n\n").arg(session.rollingSummary.trimmed());
    }

    out += QStringLiteral("## Turns to Compact\n");
    for (int k = 0; k < toCompactCount; ++k) {
        out += formatTurnLine(session.turns[uncompactedIdx[k]], 1500) + QStringLiteral("\n\n");
    }
    return out;
}

QString ContextPacketBuilder::buildLocalFallbackSummary(const HarnessSession &session, int keepLastTurns) {
    QList<int> uncompactedIdx;
    for (int i = 0; i < session.turns.size(); ++i) {
        if (!session.turns[i].compacted) uncompactedIdx.append(i);
    }
    const int toCompactCount = uncompactedIdx.size() - qMax(1, keepLastTurns);
    if (toCompactCount <= 0) return session.rollingSummary;

    QStringList bullets;
    if (!session.rollingSummary.trimmed().isEmpty()) {
        bullets << session.rollingSummary.trimmed();
    }
    QSet<QString> files;
    for (int k = 0; k < toCompactCount; ++k) {
        const SessionTurn &t = session.turns[uncompactedIdx[k]];
        const QString snippet = t.text.simplified().left(180);
        const QString who = (t.role == QLatin1String("user"))
            ? QStringLiteral("User")
            : (t.provider.has_value() ? cliLabel(*t.provider) : QStringLiteral("Assistant"));
        bullets << QStringLiteral("- **%1**: %2").arg(who, snippet);
        for (const QString &f : t.filesTouched) files.insert(f);
    }
    if (!files.isEmpty()) {
        QStringList sorted = files.values();
        sorted.sort();
        bullets << QStringLiteral("- **Files touched**: %1").arg(sorted.join(QStringLiteral(", ")));
    }
    return bullets.join('\n');
}

int ContextPacketBuilder::applyCompaction(HarnessSession &session, const QString &newSummary, int keepLastTurns) {
    QList<int> uncompactedIdx;
    for (int i = 0; i < session.turns.size(); ++i) {
        if (!session.turns[i].compacted) uncompactedIdx.append(i);
    }
    const int toCompactCount = uncompactedIdx.size() - qMax(1, keepLastTurns);
    if (toCompactCount <= 0) return 0;

    for (int k = 0; k < toCompactCount; ++k) {
        session.turns[uncompactedIdx[k]].compacted = true;
    }

    session.rollingSummary = newSummary.trimmed();
    // Reset native CLI session IDs so the next turn starts cleanly with the compacted summary
    session.cliSessionIds.clear();
    session.cliLastSyncedTurnIndex.clear();
    session.estimatedContextTokens = estimateContextTokens(session);

    TimelineEvent marker;
    marker.id = generateShortId(QStringLiteral("cmp"));
    marker.timestampMs = QDateTime::currentMSecsSinceEpoch();
    marker.kind = TimelineEventKind::CompactionMarker;
    marker.title = QStringLiteral("Context compacted · %1 earlier turns summarized").arg(toCompactCount);
    marker.body = session.rollingSummary;
    marker.collapsed = true;
    session.timeline.append(marker);

    return toCompactCount;
}

void ContextPacketBuilder::reinjectFullHistory(HarnessSession &session) {
    for (SessionTurn &t : session.turns) {
        t.compacted = false;
    }
    session.cliSessionIds.clear();
    session.cliLastSyncedTurnIndex.clear();
    session.estimatedContextTokens = estimateContextTokens(session);
}

} // namespace AiAgent
