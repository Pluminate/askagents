#include "InstructionComposer.h"

#include <QSet>

namespace AiAgent {

QList<InstructionPreset> InstructionComposer::allPresets(const HarnessConfig &cfg) {
    QList<InstructionPreset> list = HarnessConfig::builtInPresets();
    list.append(cfg.customPresets);
    return list;
}

QString InstructionComposer::composePreamble(const HarnessConfig &cfg,
                                             const QStringList &activePresetIds,
                                             bool worktreeActive,
                                             const QString &memory) {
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

    const QString custom = cfg.customGlobalInstructions.trimmed();
    if (lines.isEmpty() && custom.isEmpty() && memory.isEmpty()) {
        return QString();
    }

    QString out = QStringLiteral("<common_instructions>\n");
    if (!lines.isEmpty()) {
        out += lines.join('\n') + QStringLiteral("\n");
    }
    if (!custom.isEmpty()) {
        if (!lines.isEmpty()) out += QStringLiteral("\n");
        out += QStringLiteral("Additional workspace instructions:\n") + custom + QStringLiteral("\n");
    }
    if (!memory.isEmpty()) {
        if (!lines.isEmpty() || !custom.isEmpty()) out += QStringLiteral("\n");
        out += memory + QStringLiteral("\n");
    }
    out += QStringLiteral("</common_instructions>");
    return out;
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
