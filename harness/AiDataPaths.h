#pragma once

#include "../AiMockBackend.h"

#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>
#include <QtGlobal>
#include <QString>

namespace AiAgent {

// Central place for Pluminate's AI data. Everything that used to live in
// <project>/.pluminate (sessions, config, verify screenshots) and the sibling
// .pluminate-worktrees folder now lives in the per-user application data
// directory, so it survives moving/re-cloning a project and never shows up in
// the repository's git status.
namespace AiDataPaths {

inline QString rootDir() {
    // Mock runs keep their sessions and caches apart from the user's real ones.
    if (AiMockBackend::enabled()) return QDir::temp().filePath(QStringLiteral("pluminate-ai-mock"));
    const QString appData = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (!appData.isEmpty()) return appData;
    // AppDataLocation can be empty on a bare/non-standard platform; keep the
    // data outside the project in that case too.
    return QDir::home().filePath(QStringLiteral(".pluminate"));
}

inline QString sessionsDir() { return QDir(rootDir()).filePath(QStringLiteral("ai/sessions")); }
inline QString verifyDir() { return QDir(rootDir()).filePath(QStringLiteral("ai/verify")); }
inline QString worktreesDir() {
    const QString override = qEnvironmentVariable("PL_WORKTREES_DIR");
    if (!override.isEmpty()) return override;
    return QDir(rootDir()).filePath(QStringLiteral("worktrees"));
}
// One JSON object per finished run: who did it, for which session, and what it used.
inline QString runMetricsFile() { return QDir(rootDir()).filePath(QStringLiteral("ai/run_metrics.jsonl")); }
inline QString configFile() { return QDir(rootDir()).filePath(QStringLiteral("ai.json")); }

inline QString legacyProjectDir(const QString &projectPath) {
    return QDir(projectPath).filePath(QStringLiteral(".pluminate"));
}
inline QString legacyProjectSessionsDir(const QString &projectPath) {
    return QDir(legacyProjectDir(projectPath)).filePath(QStringLiteral("ai/sessions"));
}
inline QString legacyProjectConfigFile(const QString &projectPath) {
    return QDir(legacyProjectDir(projectPath)).filePath(QStringLiteral("ai.json"));
}

} // namespace AiDataPaths
} // namespace AiAgent
