#pragma once

#include "HarnessTypes.h"

#include <QList>
#include <QLockFile>
#include <QString>
#include <memory>
#include <optional>

namespace AiAgent {

class HarnessSessionStore {
public:
    explicit HarnessSessionStore(const QString &baseDir = QString());

    // Sessions live in a single per-user store; setProjectPath() selects which
    // project's sessions listSessions() returns and imports any legacy
    // <project>/.pluminate/ai/sessions data into the system store.
    void setProjectPath(const QString &projectPath);
    QString storageDir() const;

    // Lightweight listing from index.json for the current project (sorted:
    // pinned first, then updatedMs desc)
    QList<SessionSummary> listSessions() const;

    // Every session in the system store, across projects (used when updating
    // the shared index).
    QList<SessionSummary> listAllSessions() const;

    // Copy sessions from the old per-project .pluminate/ai/sessions directory
    // into the system store. Existing system sessions win.
    void migrateLegacyProjectSessions(const QString &projectPath);

    // Remove blank "New Session" entries that were persisted before any
    // project was known (they accumulate on every projectless launch).
    void pruneBlankOrphans();

    // Permanently remove soft-deleted sessions whose retention period has elapsed.
    int pruneExpiredDeleted(qint64 nowMs = 0) const;

    // Load full session from <id>.json
    std::optional<HarnessSession> loadSession(const QString &sessionId) const;

    // Save full session to <id>.json and update index.json
    bool saveSession(const HarnessSession &session) const;

    // Append a single event to <id>.events.jsonl
    bool appendEventLog(const QString &sessionId, const TimelineEvent &ev) const;

    // Delete session files and remove from index
    bool deleteSession(const QString &sessionId) const;

    // Hide a session from history while keeping it resumable for kDeletedSessionRetentionMs.
    bool softDeleteSession(const QString &sessionId, qint64 deletedAtMs = 0) const;

    // Ownership of a session while it runs, across processes (IDE, pluminate-ai).
    // Null when someone else holds it. A crashed holder's lock is taken over.
    std::unique_ptr<QLockFile> lockSession(const QString &sessionId, int waitMs = 0) const;
    bool isSessionLocked(const QString &sessionId) const;

    // Convenience mutations
    bool renameSession(const QString &sessionId, const QString &newTitle) const;
    bool setPinned(const QString &sessionId, bool pinned) const;
    bool setArchived(const QString &sessionId, bool archived) const;
    bool setOpenTab(const QString &sessionId, bool openTab) const;

private:
    QString indexFilePath() const;
    QString sessionFilePath(const QString &sessionId) const;
    QString eventsFilePath(const QString &sessionId) const;
    bool writeIndex(const QList<SessionSummary> &summaries) const;
    std::unique_ptr<QLockFile> lockIndex() const;
    static SessionSummary summarize(const HarnessSession &s);

    QString m_baseDirOverride;
    QString m_projectPath;
};

} // namespace AiAgent
