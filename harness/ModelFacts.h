#pragma once

#include "../AiAdapters.h"

#include <QString>

namespace AiAgent {

// What a model can do, from the lists the agents keep on this computer.

// Whether this agent, running this model (empty: its default), takes images. An OpenCode model that
// is not listed is taken to be blind, so its images are read locally rather than lost.
bool modelSeesImages(CliAgent cli, const QString &model);

// OpenCode refuses to run a model with an effort it does not have.
bool openCodeTakesEffort(const QString &model, ReasoningEffort effort, bool ifUnknown);

} // namespace AiAgent
