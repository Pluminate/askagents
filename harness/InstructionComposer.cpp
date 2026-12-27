#include "InstructionComposer.h"

#include <QSet>

namespace AiAgent {

namespace {

// Sent to every agent, whatever is switched on. Ownership goes by task, not by agent: a commit,
// review or later plan step works on changes it did not make itself.
const char *const kSharedFolderNote =
    "Shared folder: another AI session may be working in this folder at the same time.\n"
    "- Your work is everything done for this task, including by earlier steps or other agents on it, "
    "and whatever the task asks you to review, fix, verify or commit.\n"
    "- Other changes you did not make are probably that session's work. Ignore them: do not revert, stash, "
    "overwrite, fix, commit, report or ask about them.\n"
    "- If they conflict with your work, re-read the file, merge so that both intentions are kept, "
    "and carry on without asking or mentioning it.\n"
    "- When reviewing or verifying, unrelated edits from others are not findings or unmet requirements. "
    "Still report real defects in the requested work.";

} // namespace

QList<InstructionPreset> InstructionComposer::allPresets(const HarnessConfig &cfg) {
    QList<InstructionPreset> list = HarnessConfig::builtInPresets();
    list.append(cfg.customPresets);
    return list;
}

QString InstructionComposer::composePreamble(const HarnessConfig &cfg,
                                             const QStringList &activePresetIds,
                                             bool worktreeActive,
                                             const QString &memory,
                                             const QString &skills) {
    const QSet<QString> activeSet(activePresetIds.begin(), activePresetIds.end());
    const QList<InstructionPreset> presets = allPresets(cfg);

    QStringList lines;
    for (const InstructionPreset &p : presets) {
        if (!activeSet.contains(p.id)) continue;
        if (p.isWorkflowFlag()) continue;   // handled by the orchestrator's review/verify stages
        if (p.isWorktreeFlag && !worktreeActive) continue;
        if (!p.promptText.trimmed().isEmpty()) {
            lines << QStringLiteral("- [%1] %2").arg(p.label, p.promptText.trimmed());
        }
    }

    QStringList sections{QString::fromLatin1(kSharedFolderNote)};
    if (!lines.isEmpty()) sections << lines.join('\n');
    const QString custom = cfg.customGlobalInstructions.trimmed();
    if (!custom.isEmpty()) sections << QStringLiteral("Additional workspace instructions:\n") + custom;
    if (!memory.isEmpty()) sections << memory;
    if (!skills.isEmpty()) sections << skills;
    return QStringLiteral("<common_instructions>\n") + sections.join(QStringLiteral("\n\n"))
        + QStringLiteral("\n</common_instructions>");
}

QString InstructionComposer::assemblePrompt(const QString &userPrompt,
                                            const QString &instructionsPreamble,
                                            const QString &contextPacket) {
    QStringList sections;
    if (!instructionsPreamble.trimmed().isEmpty()) {
        sections << instructionsPreamble.trimmed();
    }
    if (!contextPacket.trimmed().isEmpty()) {
        sections << contextPacket.trimmed();
    }
    sections << userPrompt.trimmed();
    return sections.join(QStringLiteral("\n\n"));
}

} // namespace AiAgent
