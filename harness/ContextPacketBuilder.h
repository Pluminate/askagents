#pragma once

#include "HarnessTypes.h"

#include <QString>

namespace AiAgent {

class ContextPacketBuilder {
public:
    // Estimate active context tokens (rolling summary + uncompacted turns).
    // Uses ~4 chars/token heuristic when CLI token counts are not exact.
    static int estimateContextTokens(const HarnessSession &session);

    // Returns usage percentage [0..100] of the configured context window.
    static int contextUsagePercent(const HarnessSession &session, const HarnessConfig &cfg);

    // True if auto-compact is enabled and context usage exceeds threshold and there are enough turns to compact.
    static bool needsAutoCompact(const HarnessSession &session, const HarnessConfig &cfg);

    // Build a provider-neutral context packet for targetCli.
    // - If resuming the same provider with a native session ID and no intervening turns from other providers, returns empty.
    // - If resuming a provider that has a native session ID but another provider ran since, returns a concise delta packet.
    // - If starting a fresh CLI session on a different provider (or after compaction), returns a full handoff packet.
    static QString buildForProvider(const HarnessSession &session,
                                    CliAgent targetCli,
                                    const QString &gitDiffStat = QString(),
                                    int maxPacketChars = 9000);

    // Small packet (<= ~4000 chars, more when it carries a model-written summary) for a *proactive* fresh-session handoff: summary of earlier
    // work, the last two turns trimmed, files touched and open findings. Measured: resuming a
    // 5-turn CLI session cost ~4x the input of a fresh session seeded with a short summary.
    static QString buildCompactHandoff(const HarnessSession &session,
                                       CliAgent targetCli,
                                       const QString &gitDiffStat = QString(),
                                       int maxChars = 6500);

    // Build a prompt asking a Fast-tier model to summarize older turns into a rolling summary.
    // Returns empty string if there are not enough uncompacted turns beyond keepLastTurns.
    static QString buildCompactionPrompt(const HarnessSession &session, int keepLastTurns);

    // Apply a generated summary to the session: marks older turns compacted, updates rollingSummary,
    // invalidates native CLI session IDs (so next run starts clean with compact summary),
    // and appends a CompactionMarker timeline event. Returns the number of turns compacted.
    static int applyCompaction(HarnessSession &session, const QString &newSummary, int keepLastTurns,
                               bool excerptsOnly = false); // no model answered: the marker says so

    // Fallback deterministic local summary when no LLM is available for compaction.
    static QString buildLocalFallbackSummary(const HarnessSession &session, int keepLastTurns);

    // A long paste, each line numbered, for a cheap model to choose from. Past maxChars the middle is left out.
    static QString buildPastePrompt(const QString &text, int maxChars);
    // The lines of text named in reply ("1-4, 9"), exactly as they were, with a note where others were.
    // Empty when the reply names none, or nothing would be saved.
    static QString keepPastedLines(const QString &text, const QString &reply);

    // Restore all compacted turns back into active context (for "Reinject full history").
    static void reinjectFullHistory(HarnessSession &session);
};

} // namespace AiAgent
