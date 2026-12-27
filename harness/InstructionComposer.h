#pragma once

#include "HarnessTypes.h"

#include <QString>
#include <QStringList>

namespace AiAgent {

class InstructionComposer {
public:
    // Return all available presets (built-in + custom from config).
    static QList<InstructionPreset> allPresets(const HarnessConfig &cfg);

    // Build the common instructions preamble block for the enabled preset IDs and custom text.
    // It always holds the note that other AI sessions may be working in the folder.
    static QString composePreamble(const HarnessConfig &cfg,
                                   const QStringList &activePresetIds,
                                   bool worktreeActive = false,
                                   const QString &memory = QString(),
                                   const QString &skills = QString());

    // Combine optional context packet, common instructions, and user prompt into the final CLI prompt.
    static QString assemblePrompt(const QString &userPrompt,
                                  const QString &instructionsPreamble,
                                  const QString &contextPacket = QString());
};

} // namespace AiAgent
