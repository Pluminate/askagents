#pragma once

#include "AiAdapters.h"

#include <QList>
#include <QString>
#include <QtGlobal>

// Scripted stand-in for every model the AI module talks to, for tests and unattended screenshots.
// On only while PL_AI_MOCK=<fixtures dir> is set: nothing is sent over the network and no CLI is
// started. Never offered to users. Fixture format: .claude/workers/ai-pro.md.
namespace AiAgent::AiMockBackend {

inline bool enabled() { return !qEnvironmentVariableIsEmpty("PL_AI_MOCK"); }

struct Step {
    AiEvent event;        // Unknown for a step that only writes a file
    int delayMs = 0;      // wait before this step
    QString writePath;    // relative to the run's working directory
    QString writeContent;
};

// The scripted reply to `prompt`: the first fixture (files by name, then listed order) whose
// "match"/"regex" fits. Always ends with a Result event; no match or a bad fixture file makes
// it an error result, never a real request.
QList<Step> scriptFor(const QString &prompt);

// Writes a Step's file inside `cwd`. False (with `error`) for a path that would leave it.
bool writeFile(const Step &step, const QString &cwd, QString *error);

} // namespace AiAgent::AiMockBackend
