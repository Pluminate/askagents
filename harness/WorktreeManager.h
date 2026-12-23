#pragma once

#include <QList>
#include <QString>

namespace AiAgent {

struct FileDiffEntry {
    QString path;
    QString status; // "M", "A", "D", "R", "?"
    int insertions = 0;
    int deletions = 0;
    QString unifiedDiff;
};

struct WorkspaceDiffSummary {
    bool isGitRepo = false;
    QString diffStat;
    QString fullUnifiedDiff;
    QList<FileDiffEntry> files;
    int totalInsertions = 0;
    int totalDeletions = 0;

    bool hasChanges() const { return !files.isEmpty(); }
};

struct WorktreeCreateResult {
    bool ok = false;
    QString worktreePath;
    QString branchName;
    QString error;
};

class WorktreeManager {
public:
    static bool isGitRepository(const QString &dir);
    static bool isGhCliAvailable();

    // Create a new git worktree in the per-user data directory
    // (<AppData>/worktrees/<project>-<sessionId>) on branch pluminate/<sessionId>.
    static WorktreeCreateResult createWorktree(const QString &projectPath, const QString &sessionId);

    // Remove an existing worktree safely.
    static bool removeWorktree(const QString &projectPath, const QString &worktreePath, QString *errorOut = nullptr);

    // Commit header + changed-file list (with +/- counts; first parent for merges), capped
    // for prompt context. The patch itself is intentionally not included.
    static QString commitContext(const QString &cwd, const QString &rev, int maxBytes = 8000,
                                 QString *errorOut = nullptr);

    // Collect modified/untracked files and unified diff in cwd (project or worktree).
    static WorkspaceDiffSummary collectDiff(const QString &cwd, int maxDiffBytes = 120000);

    // Revert a single file back to HEAD (or remove if untracked).
    static bool revertFile(const QString &cwd, const QString &relPath, QString *errorOut = nullptr);

    // Apply uncommitted/committed diff from worktree onto the main project checkout.
    static bool mergeWorktreeIntoProject(const QString &projectPath,
                                         const QString &worktreePath,
                                         const QString &branchName,
                                         QString *errorOut = nullptr);
};

} // namespace AiAgent
