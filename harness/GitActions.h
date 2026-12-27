#pragma once

#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>

#include <functional>

class QProcess;

namespace AiAgent {

// Runs background git commit and push workflows asynchronously via QProcess so
// the UI thread never blocks. Only one action runs at a time; a different
// action requested while busy is queued behind it, while an exact duplicate of
// the last active/queued action is ignored.
class GitActions : public QObject {
    Q_OBJECT
public:
    using WriteMessage = std::function<void(const QString &cwd,
                                            const QString &diff,
                                            const QString &recentSubjects,
                                            std::function<void(const QString &)>)>;
    using Resolve = std::function<void(const QString &cwd,
                                       const QStringList &files,
                                       std::function<void(bool, const QString &)>)>;

    GitActions(WriteMessage writeMessage, Resolve resolve, QObject *parent = nullptr);
    ~GitActions() override;

    // Asked, with the folder the job was requested for, before a rejected push
    // pulls. Returning false fails the push instead. Unset means always allowed.
    void setCanModifyTree(std::function<bool(const QString &cwd)> canModifyTree);

    void pull(const QString &cwd);
    void commit(const QString &cwd);
    void push(const QString &cwd);
    bool busy() const;
    // True while the active job may rewrite the working tree: any Pull, or a
    // Push once it has fallen back to pulling. Queued jobs do not count.
    bool modifiesTree() const;
    void cancel();

signals:
    void progress(const QString &text);
    void finished(bool ok, const QString &summary);

private:
    enum class Kind { Pull, Commit, Push };

    struct Job {
        Kind kind = Kind::Commit;
        QString cwd;
        bool operator==(const Job &other) const { return kind == other.kind && cwd == other.cwd; }
    };

    struct ProcessResult {
        bool started = false;
        bool ok = false;
        int exitCode = -1;
        QString stdoutText;
        QString stderrText;
        QString errorString;
    };

    void enqueue(Kind kind, const QString &cwd);
    void startNext();
    void runPreflight();
    void checkBranch();

    // Commit flow
    void startCommit();
    void checkStagedChanges();
    void collectDiffAndSubjects();
    void requestCommitMessage(const QString &diffText, const QString &recentSubjects);
    void runGitCommit(const QString &message);

    // Push + pull + conflict-resolution flow
    void startPull();
    void startPush();
    void resolveRemoteForUpstream();
    void runPush();
    void checkTrackedChangesBeforePull();
    void runPull();
    void listConflictsAfterPull(const QString &pullError);
    void requestConflictResolution(const QStringList &files);
    void stageResolvedFiles();
    void commitResolvedMerge();
    void abortMergeAndFail(const QString &abortedReason, const QString &noMergeReason = {});

    void runGit(const QString &workingDir,
                const QStringList &args,
                std::function<void(const ProcessResult &)> onDone);
    void killProcess();
    void finishCurrent(bool ok, const QString &summary);
    void resetCurrentState();
    QString effectiveCallbackCwd() const;

    WriteMessage m_writeMessage;
    Resolve m_resolve;
    std::function<bool(const QString &cwd)> m_canModifyTree;

    bool m_active = false;
    bool m_startedMerge = false;
    bool m_aborting = false;
    bool m_pullFallback = false;
    quint64 m_generation = 0;

    Job m_current;
    QList<Job> m_queue;

    QString m_gitDir;
    QString m_repoRoot;
    QString m_branch;
    bool m_hasUpstream = false;
    QString m_remote;
    int m_pullRetries = 0;
    QStringList m_conflictedFiles;
    QString m_abortReasonOverride;

    QProcess *m_process = nullptr;
};

} // namespace AiAgent
