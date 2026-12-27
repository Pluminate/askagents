#include "GitActions.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QPointer>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QTimer>

#include <memory>

namespace AiAgent {

namespace {

constexpr int kMaxDiffChars = 24000;
constexpr int kMaxPullRetries = 2;

QProcessEnvironment gitEnvironment() {
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("GIT_TERMINAL_PROMPT"), QStringLiteral("0"));
    env.insert(QStringLiteral("LC_ALL"), QStringLiteral("C"));
    env.insert(QStringLiteral("GIT_PAGER"), QStringLiteral("cat"));

    const QString existingSsh = env.value(QStringLiteral("GIT_SSH_COMMAND")).trimmed();
    if (existingSsh.isEmpty()) {
        env.insert(QStringLiteral("GIT_SSH_COMMAND"), QStringLiteral("ssh -o BatchMode=yes"));
    } else if (!existingSsh.contains(QStringLiteral("BatchMode"), Qt::CaseInsensitive)) {
        env.insert(QStringLiteral("GIT_SSH_COMMAND"),
                   existingSsh + QStringLiteral(" -o BatchMode=yes"));
    }
    return env;
}

QString combineOutput(const QString &stderrText, const QString &stdoutText, const QString &fallback) {
    const QString err = stderrText.trimmed();
    const QString out = stdoutText.trimmed();
    if (!err.isEmpty() && !out.isEmpty() && err != out)
        return err + QLatin1Char('\n') + out;
    if (!err.isEmpty()) return err;
    if (!out.isEmpty()) return out;
    return fallback.trimmed();
}

QString formatError(const QString &prefix, const QString &detail) {
    const QString clean = detail.trimmed();
    if (clean.isEmpty()) return prefix + QLatin1Char('.');
    return QStringLiteral("%1: %2").arg(prefix, clean);
}

QString truncateDiff(const QString &diff) {
    if (diff.size() <= kMaxDiffChars) return diff;
    int cut = diff.lastIndexOf(QLatin1Char('\n'), kMaxDiffChars);
    if (cut < kMaxDiffChars / 2) cut = kMaxDiffChars;
    return diff.left(cut) + QStringLiteral("\n... [diff truncated]\n");
}

QString sanitizeCommitMessage(QString raw) {
    raw = raw.trimmed();
    if (raw.startsWith(QLatin1String("```"))) {
        const int firstNewline = raw.indexOf(QLatin1Char('\n'));
        if (firstNewline > 0 && raw.endsWith(QLatin1String("```"))) {
            raw = raw.mid(firstNewline + 1, raw.size() - firstNewline - 4).trimmed();
        }
    }
    return raw;
}

// Plain fallback commit message derived from the --stat header when the model
// returns nothing. Contains no AI attribution.
QString fallbackCommitMessage(const QString &diffWithStat) {
    QStringList files;
    const QStringList lines = diffWithStat.split(QLatin1Char('\n'));
    for (const QString &line : lines) {
        if (line.startsWith(QLatin1String("diff --git "))) break;
        const int bar = line.indexOf(QLatin1String(" | "));
        if (bar > 0) {
            const QString name = line.left(bar).trimmed();
            if (!name.isEmpty()) files.append(name);
        }
    }
    if (files.size() == 1) return QStringLiteral("Update %1").arg(files.first());
    if (files.size() > 1) return QStringLiteral("Update %1 files").arg(files.size());
    return QStringLiteral("Update files");
}

// Only matches client-side non-fast-forward / fetch-first rejections.
// Auth failures, local pre-push hooks, and [remote rejected] server/protected-branch
// hooks must NOT trigger an automatic pull.
bool isPullRequiredPushError(const QString &output) {
    if (output.contains(QLatin1String("[remote rejected]"), Qt::CaseInsensitive))
        return false;
    static const QRegularExpression re(
        QStringLiteral(R"(^\s*!\s+\[rejected\]\s+.*\((?:non-fast-forward|fetch first)\))"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::MultilineOption);
    return re.match(output).hasMatch();
}

bool fileHasConflictMarkers(const QString &filePath) {
    QFile file(filePath);
    if (!file.exists()) return false; // resolver deleted the file (e.g. delete/modify conflict)
    if (!file.open(QIODevice::ReadOnly)) return true;
    while (!file.atEnd()) {
        QByteArray line = file.readLine();
        while (line.endsWith('\n') || line.endsWith('\r')) line.chop(1);
        if (line == "<<<<<<<" || line.startsWith("<<<<<<< ")
            || line == "|||||||" || line.startsWith("||||||| ")
            || line == "======="
            || line == ">>>>>>>" || line.startsWith(">>>>>>> ")) {
            return true;
        }
    }
    return false;
}

QString firstLineOf(const QString &text) {
    const QString trimmed = text.trimmed();
    const int nl = trimmed.indexOf(QLatin1Char('\n'));
    return nl >= 0 ? trimmed.left(nl).trimmed() : trimmed;
}

QStringList splitNonEmptyLines(const QString &text) {
    QStringList out;
    for (QString line : text.split(QLatin1Char('\n'))) {
        if (line.endsWith(QLatin1Char('\r'))) line.chop(1);
        if (!line.isEmpty()) out.append(line);
    }
    return out;
}

} // namespace

GitActions::GitActions(WriteMessage writeMessage, Resolve resolve, QObject *parent)
    : QObject(parent)
    , m_writeMessage(std::move(writeMessage))
    , m_resolve(std::move(resolve)) {}

GitActions::~GitActions() {
    ++m_generation;
    m_queue.clear();
    m_active = false;
    m_startedMerge = false;
    m_aborting = false;
    if (m_process) {
        m_process->disconnect(this);
        if (m_process->state() != QProcess::NotRunning) {
            m_process->kill();
        }
        m_process = nullptr; // owned as QObject child of this
    }
}

void GitActions::pull(const QString &cwd) { enqueue(Kind::Pull, cwd); }

void GitActions::commit(const QString &cwd) { enqueue(Kind::Commit, cwd); }

void GitActions::push(const QString &cwd) { enqueue(Kind::Push, cwd); }

bool GitActions::busy() const { return m_active || !m_queue.isEmpty() || m_aborting; }

void GitActions::setCanModifyTree(std::function<bool(const QString &cwd)> canModifyTree) {
    m_canModifyTree = std::move(canModifyTree);
}

bool GitActions::modifiesTree() const {
    return (m_active || m_aborting) && (m_current.kind == Kind::Pull || m_pullFallback);
}

void GitActions::cancel() {
    m_queue.clear();
    if (!m_active && !m_aborting) return;

    if (m_aborting) {
        // Let the in-flight `git merge --abort` finish cleanly instead of killing it.
        m_abortReasonOverride = QStringLiteral("Cancelled; merge aborted.");
        return;
    }

    ++m_generation;

    if (!m_startedMerge) {
        killProcess();
        finishCurrent(false, QStringLiteral("Cancelled."));
        return;
    }

    // We started a merge: abort it cleanly once any active git child has exited
    // so we don't collide with `.git/index.lock`.
    m_aborting = true;
    const QString repoRoot = m_repoRoot;
    const QString gitDir = m_gitDir;
    const QString abortedMsg = QStringLiteral("Cancelled; merge aborted.");
    const QString noMergeMsg = QStringLiteral("Cancelled.");

    if (m_process && m_process->state() != QProcess::NotRunning) {
        QProcess *proc = m_process;
        m_process = nullptr;
        proc->disconnect(this);
        auto fired = std::make_shared<bool>(false);
        const quint64 gen = m_generation;
        auto afterKill = [this, proc, fired, gen, repoRoot, gitDir, abortedMsg, noMergeMsg]() {
            if (*fired) return;
            *fired = true;
            proc->disconnect(this);
            proc->deleteLater();
            if (gen != m_generation) return;
            m_repoRoot = repoRoot;
            m_gitDir = gitDir;
            abortMergeAndFail(abortedMsg, noMergeMsg);
        };
        connect(proc, &QProcess::finished, this, [afterKill]() { afterKill(); });
        connect(proc, &QProcess::errorOccurred, this, [afterKill](QProcess::ProcessError err) {
            if (err == QProcess::FailedToStart) afterKill();
        });
        proc->kill();
        return;
    }

    killProcess();
    abortMergeAndFail(abortedMsg, noMergeMsg);
}

void GitActions::enqueue(Kind kind, const QString &cwd) {
    const QString normalized = cwd.trimmed().isEmpty() ? QString() : QDir::cleanPath(cwd.trimmed());
    const Job job{kind, normalized};

    if (m_active || m_aborting) {
        const Job &last = m_queue.isEmpty() ? m_current : m_queue.last();
        if (job == last) return;
        m_queue.append(job);
        return;
    }

    m_queue.append(job);
    startNext();
}

void GitActions::startNext() {
    if (m_active || m_aborting || m_queue.isEmpty()) return;

    resetCurrentState();
    m_current = m_queue.takeFirst();
    m_active = true;
    ++m_generation;

    if (m_current.cwd.isEmpty() || !QDir(m_current.cwd).exists()) {
        const quint64 gen = m_generation;
        QTimer::singleShot(0, this, [this, gen] {
            if (gen != m_generation) return;
            finishCurrent(false, QStringLiteral("Working directory does not exist."));
        });
        return;
    }

    runPreflight();
}

void GitActions::runPreflight() {
    emit progress(m_current.kind == Kind::Pull       ? QStringLiteral("Checking repository before pull…")
                  : m_current.kind == Kind::Commit   ? QStringLiteral("Checking repository before commit…")
                                                     : QStringLiteral("Checking repository before push…"));

    runGit(m_current.cwd,
           {QStringLiteral("rev-parse"),
            QStringLiteral("--git-dir"),
            QStringLiteral("--is-inside-work-tree"),
            QStringLiteral("--show-toplevel")},
           [this](const ProcessResult &res) {
               if (!res.ok) {
                   const QString detail = combineOutput(res.stderrText, res.stdoutText, res.errorString);
                   if (detail.contains(QLatin1String("not a git repository"), Qt::CaseInsensitive))
                       finishCurrent(false, QStringLiteral("Not a git repository."));
                   else
                       finishCurrent(false, formatError(QStringLiteral("Git check failed"), detail));
                   return;
               }
               const QStringList lines = splitNonEmptyLines(res.stdoutText);
               if (lines.size() < 3 || lines.at(1).trimmed() != QLatin1String("true")) {
                   finishCurrent(false, QStringLiteral("Not inside a git working tree."));
                   return;
               }
               m_gitDir = QDir(m_current.cwd).absoluteFilePath(lines.at(0).trimmed());
               m_repoRoot = QDir::cleanPath(lines.at(2).trimmed());

               const QDir gitDir(m_gitDir);
               if (QFileInfo::exists(gitDir.filePath(QStringLiteral("MERGE_HEAD")))) {
                   finishCurrent(false,
                                 QStringLiteral("A merge is already in progress. Resolve or abort it first."));
                   return;
               }
               if (QFileInfo::exists(gitDir.filePath(QStringLiteral("rebase-merge")))
                   || QFileInfo::exists(gitDir.filePath(QStringLiteral("rebase-apply")))) {
                   finishCurrent(false,
                                 QStringLiteral("A rebase is already in progress. Finish or abort it first."));
                   return;
               }

               checkBranch();
           });
}

void GitActions::checkBranch() {
    runGit(m_repoRoot,
           {QStringLiteral("symbolic-ref"), QStringLiteral("-q"), QStringLiteral("--short"), QStringLiteral("HEAD")},
           [this](const ProcessResult &res) {
               const QString branch = res.stdoutText.trimmed();
               if (!res.ok || branch.isEmpty()) {
                   finishCurrent(false,
                                 QStringLiteral("HEAD is detached. Check out a branch before running this action."));
                   return;
               }
               m_branch = branch;

               if (m_current.kind == Kind::Commit) {
                   startCommit();
               } else if (m_current.kind == Kind::Pull) {
                   startPull();
               } else {
                   startPush();
               }
           });
}

// ---- Commit flow ----

void GitActions::startCommit() {
    emit progress(QStringLiteral("Staging changes…"));
    runGit(m_repoRoot, {QStringLiteral("add"), QStringLiteral("-A")}, [this](const ProcessResult &res) {
        if (!res.ok) {
            finishCurrent(false,
                          formatError(QStringLiteral("Failed to stage changes"),
                                      combineOutput(res.stderrText, res.stdoutText, res.errorString)));
            return;
        }
        checkStagedChanges();
    });
}

void GitActions::checkStagedChanges() {
    runGit(m_repoRoot,
           {QStringLiteral("diff"), QStringLiteral("--cached"), QStringLiteral("--quiet")},
           [this](const ProcessResult &res) {
               if (!res.started) {
                   finishCurrent(false, formatError(QStringLiteral("Git diff failed"), res.errorString));
                   return;
               }
               if (res.exitCode == 0) {
                   finishCurrent(true, QStringLiteral("Nothing to commit"));
                   return;
               }
               if (res.exitCode != 1) {
                   finishCurrent(false,
                                 formatError(QStringLiteral("Failed to inspect staged changes"),
                                             combineOutput(res.stderrText, res.stdoutText, res.errorString)));
                   return;
               }
               collectDiffAndSubjects();
           });
}

void GitActions::collectDiffAndSubjects() {
    runGit(m_repoRoot,
           {QStringLiteral("-c"),
            QStringLiteral("core.quotepath=false"),
            QStringLiteral("diff"),
            QStringLiteral("--cached"),
            QStringLiteral("--stat"),
            QStringLiteral("--patch")},
           [this](const ProcessResult &diffRes) {
               if (!diffRes.ok) {
                   finishCurrent(false,
                                 formatError(QStringLiteral("Failed to read staged diff"),
                                             combineOutput(diffRes.stderrText, diffRes.stdoutText, diffRes.errorString)));
                   return;
               }
               const QString diffText = truncateDiff(diffRes.stdoutText);
               runGit(m_repoRoot,
                      {QStringLiteral("log"), QStringLiteral("-n"), QStringLiteral("10"), QStringLiteral("--format=%s")},
                      [this, diffText](const ProcessResult &logRes) {
                          // Unborn branches (no commits yet) return non-zero; treat as no recent subjects.
                          const QString recentSubjects = logRes.ok ? logRes.stdoutText.trimmed() : QString();
                          requestCommitMessage(diffText, recentSubjects);
                      });
           });
}

void GitActions::requestCommitMessage(const QString &diffText, const QString &recentSubjects) {
    emit progress(QStringLiteral("Generating commit message…"));

    if (!m_writeMessage) {
        runGitCommit(fallbackCommitMessage(diffText));
        return;
    }

    const quint64 gen = m_generation;
    const QPointer<GitActions> self(this);
    auto called = std::make_shared<bool>(false);
    const QString cwd = effectiveCallbackCwd();

    m_writeMessage(cwd, diffText, recentSubjects, [self, gen, called, diffText](const QString &rawMessage) {
        if (!self || *called || gen != self->m_generation) return;
        *called = true;
        QString message = sanitizeCommitMessage(rawMessage);
        if (message.isEmpty()) message = fallbackCommitMessage(diffText);
        self->runGitCommit(message);
    });
}

void GitActions::runGitCommit(const QString &message) {
    emit progress(QStringLiteral("Committing…"));
    // Use the repository's configured git identity and run all hooks (never --no-verify or --amend).
    runGit(m_repoRoot,
           {QStringLiteral("commit"), QStringLiteral("-m"), message},
           [this, message](const ProcessResult &res) {
               if (!res.ok) {
                   finishCurrent(false,
                                 formatError(QStringLiteral("Commit failed"),
                                             combineOutput(res.stderrText, res.stdoutText, res.errorString)));
                   return;
               }
               const QString headline = firstLineOf(res.stdoutText);
               const QString summary = headline.isEmpty()
                                           ? QStringLiteral("Committed: %1").arg(firstLineOf(message))
                                           : QStringLiteral("Committed %1").arg(headline);
               finishCurrent(true, summary);
           });
}

// ---- Pull / Push flow ----

void GitActions::startPull() {
    runGit(m_repoRoot,
           {QStringLiteral("rev-parse"),
            QStringLiteral("--abbrev-ref"),
            QStringLiteral("--symbolic-full-name"),
            QStringLiteral("@{u}")},
           [this](const ProcessResult &res) {
               if (res.ok && !res.stdoutText.trimmed().isEmpty()) {
                   m_hasUpstream = true;
                   checkTrackedChangesBeforePull();
               } else {
                   m_hasUpstream = false;
                   resolveRemoteForUpstream();
               }
           });
}

void GitActions::startPush() {
    runGit(m_repoRoot,
           {QStringLiteral("rev-parse"),
            QStringLiteral("--abbrev-ref"),
            QStringLiteral("--symbolic-full-name"),
            QStringLiteral("@{u}")},
           [this](const ProcessResult &res) {
               if (res.ok && !res.stdoutText.trimmed().isEmpty()) {
                   m_hasUpstream = true;
                   runPush();
               } else {
                   m_hasUpstream = false;
                   resolveRemoteForUpstream();
               }
           });
}

void GitActions::resolveRemoteForUpstream() {
    runGit(m_repoRoot, {QStringLiteral("remote")}, [this](const ProcessResult &res) {
        if (!res.ok) {
            finishCurrent(false,
                          formatError(QStringLiteral("Failed to list git remotes"),
                                      combineOutput(res.stderrText, res.stdoutText, res.errorString)));
            return;
        }
        const QStringList remotes = splitNonEmptyLines(res.stdoutText);
        if (remotes.isEmpty()) {
            finishCurrent(false, QStringLiteral("No git remote configured."));
            return;
        }
        if (remotes.contains(QStringLiteral("origin"))) {
            m_remote = QStringLiteral("origin");
        } else if (remotes.size() == 1) {
            m_remote = remotes.first().trimmed();
        } else {
            finishCurrent(false,
                          QStringLiteral("Branch '%1' has no upstream and multiple remotes exist.")
                              .arg(m_branch));
            return;
        }
        if (m_current.kind == Kind::Pull) {
            checkTrackedChangesBeforePull();
        } else {
            runPush();
        }
    });
}

void GitActions::runPush() {
    emit progress(m_pullRetries == 0 ? QStringLiteral("Pushing %1…").arg(m_branch)
                                     : QStringLiteral("Pushing %1 (retry %2)…").arg(m_branch).arg(m_pullRetries));

    QStringList args{QStringLiteral("push")};
    if (!m_hasUpstream) {
        args << QStringLiteral("--set-upstream") << m_remote << m_branch;
    }

    runGit(m_repoRoot, args, [this](const ProcessResult &res) {
        const QString output = combineOutput(res.stderrText, res.stdoutText, res.errorString);
        if (res.ok) {
            if (output.contains(QLatin1String("Everything up-to-date"), Qt::CaseInsensitive))
                finishCurrent(true, QStringLiteral("Everything up-to-date."));
            else
                finishCurrent(true, QStringLiteral("Pushed %1.").arg(m_branch));
            return;
        }

        if (!isPullRequiredPushError(output)) {
            // Auth, pre-push hook, remote hook, protected-branch, or network error: report as-is.
            finishCurrent(false, formatError(QStringLiteral("Push failed"), output));
            return;
        }

        if (m_pullRetries >= kMaxPullRetries) {
            finishCurrent(false,
                          QStringLiteral("Push rejected after %1 pull attempt(s): %2")
                              .arg(m_pullRetries)
                              .arg(output));
            return;
        }

        if (m_canModifyTree && !m_canModifyTree(m_current.cwd)) {
            finishCurrent(false, QStringLiteral("Remote has newer commits; push again when the agent finishes."));
            return;
        }

        ++m_pullRetries;
        m_pullFallback = true; // before the async status check, so nothing starts in between
        checkTrackedChangesBeforePull();
    });
}

void GitActions::checkTrackedChangesBeforePull() {
    runGit(m_repoRoot,
           {QStringLiteral("status"), QStringLiteral("--porcelain"), QStringLiteral("--untracked-files=no")},
           [this](const ProcessResult &res) {
               if (!res.ok) {
                   finishCurrent(false,
                                 formatError(QStringLiteral("Failed to inspect working tree"),
                                             combineOutput(res.stderrText, res.stdoutText, res.errorString)));
                   return;
               }
               if (!res.stdoutText.trimmed().isEmpty()) {
                   finishCurrent(
                       false,
                       m_current.kind == Kind::Pull
                           ? QStringLiteral("Tracked files have uncommitted changes. Commit first.")
                           : QStringLiteral("Remote has newer commits and tracked files have uncommitted changes. Commit first."));
                   return;
               }
               runPull();
           });
}

void GitActions::runPull() {
    emit progress(QStringLiteral("Pulling remote changes…"));
    m_startedMerge = true;

    QStringList args{QStringLiteral("-c"),
                     QStringLiteral("pull.ff=true"),
                     QStringLiteral("pull"),
                     QStringLiteral("--no-rebase"),
                     QStringLiteral("--no-edit")};
    if (!m_hasUpstream) {
        args << m_remote << m_branch;
    }

    runGit(m_repoRoot, args, [this](const ProcessResult &res) {
        if (res.ok) {
            m_startedMerge = false;
            if (m_current.kind == Kind::Pull) {
                const QString output = combineOutput(res.stderrText, res.stdoutText, res.errorString);
                if (output.contains(QLatin1String("Already up to date"), Qt::CaseInsensitive)
                    || output.contains(QLatin1String("Already up-to-date"), Qt::CaseInsensitive)) {
                    finishCurrent(true, QStringLiteral("Already up to date."));
                } else {
                    finishCurrent(true, QStringLiteral("Pulled %1.").arg(m_branch));
                }
            } else {
                runPush();
            }
            return;
        }
        const QString pullError = combineOutput(res.stderrText, res.stdoutText, res.errorString);
        listConflictsAfterPull(pullError);
    });
}

void GitActions::listConflictsAfterPull(const QString &pullError) {
    runGit(m_repoRoot,
           {QStringLiteral("-c"),
            QStringLiteral("core.quotepath=false"),
            QStringLiteral("diff"),
            QStringLiteral("--name-only"),
            QStringLiteral("--diff-filter=U")},
           [this, pullError](const ProcessResult &res) {
               const QStringList files = res.ok ? splitNonEmptyLines(res.stdoutText) : QStringList{};
               if (files.isEmpty()) {
                   const QString reason = formatError(QStringLiteral("Pull failed"), pullError);
                   abortMergeAndFail(reason + QStringLiteral(" Merge aborted."), reason);
                   return;
               }
               requestConflictResolution(files);
           });
}

void GitActions::requestConflictResolution(const QStringList &files) {
    m_conflictedFiles = files;
    emit progress(QStringLiteral("Resolving %1 merge conflict(s)…").arg(files.size()));

    if (!m_resolve) {
        abortMergeAndFail(QStringLiteral("Merge conflicts occurred and no resolver is configured. Merge aborted."));
        return;
    }

    const quint64 gen = m_generation;
    const QPointer<GitActions> self(this);
    auto called = std::make_shared<bool>(false);
    const QString cwd = effectiveCallbackCwd();

    m_resolve(cwd, files, [self, gen, called](bool ok, const QString &message) {
        if (!self || *called || gen != self->m_generation) return;
        *called = true;

        if (!ok) {
            const QString detail = message.trimmed();
            const QString reason = detail.isEmpty()
                                       ? QStringLiteral("Conflict resolution failed. Merge aborted.")
                                       : QStringLiteral("Conflict resolution failed: %1. Merge aborted.").arg(detail);
            self->abortMergeAndFail(reason);
            return;
        }

        // Verify no conflict markers remain in any conflicted file.
        QStringList marked;
        const QDir root(self->m_repoRoot);
        for (const QString &rel : self->m_conflictedFiles) {
            if (fileHasConflictMarkers(root.filePath(rel))) {
                marked.append(rel);
            }
        }
        if (!marked.isEmpty()) {
            self->abortMergeAndFail(
                QStringLiteral("Conflict markers remain in %1. Merge aborted.")
                    .arg(marked.join(QStringLiteral(", "))));
            return;
        }

        self->stageResolvedFiles();
    });
}

void GitActions::stageResolvedFiles() {
    emit progress(QStringLiteral("Staging resolved files…"));
    QStringList args{QStringLiteral("add"), QStringLiteral("--")};
    args.append(m_conflictedFiles);

    runGit(m_repoRoot, args, [this](const ProcessResult &res) {
        if (!res.ok) {
            const QString reason = formatError(QStringLiteral("Failed to stage resolved files"),
                                               combineOutput(res.stderrText, res.stdoutText, res.errorString));
            abortMergeAndFail(reason + QStringLiteral(" Merge aborted."));
            return;
        }
        commitResolvedMerge();
    });
}

void GitActions::commitResolvedMerge() {
    emit progress(QStringLiteral("Completing merge commit…"));
    runGit(m_repoRoot,
           {QStringLiteral("commit"), QStringLiteral("--no-edit")},
           [this](const ProcessResult &res) {
               if (!res.ok) {
                   const QString reason = formatError(QStringLiteral("Merge commit failed"),
                                                      combineOutput(res.stderrText, res.stdoutText, res.errorString));
                   abortMergeAndFail(reason + QStringLiteral(" Merge aborted."));
                   return;
               }
               m_startedMerge = false;
               m_conflictedFiles.clear();
               if (m_current.kind == Kind::Pull) {
                   finishCurrent(true, QStringLiteral("Pulled %1 (resolved conflicts).").arg(m_branch));
               } else {
                   runPush();
               }
           });
}

void GitActions::abortMergeAndFail(const QString &abortedReason, const QString &noMergeReason) {
    const QString fallbackReason = noMergeReason.isEmpty() ? abortedReason : noMergeReason;
    if (!m_startedMerge) {
        m_aborting = false;
        finishCurrent(false, fallbackReason);
        return;
    }

    const QString mergeHead = QDir(m_gitDir).filePath(QStringLiteral("MERGE_HEAD"));
    if (!QFileInfo::exists(mergeHead)) {
        m_startedMerge = false;
        m_aborting = false;
        finishCurrent(false, fallbackReason);
        return;
    }

    m_aborting = true;
    emit progress(QStringLiteral("Aborting merge…"));

    runGit(m_repoRoot, {QStringLiteral("merge"), QStringLiteral("--abort")}, [this, abortedReason](const ProcessResult &res) {
        m_startedMerge = false;
        m_aborting = false;
        const QString baseReason = m_abortReasonOverride.isEmpty() ? abortedReason : m_abortReasonOverride;
        if (res.ok) {
            finishCurrent(false, baseReason);
        } else {
            const QString detail = combineOutput(res.stderrText, res.stdoutText, res.errorString);
            finishCurrent(false, QStringLiteral("%1 (merge --abort failed: %2)").arg(baseReason, detail));
        }
    });
}

// ---- Process & lifecycle helpers ----

void GitActions::runGit(const QString &workingDir,
                        const QStringList &args,
                        std::function<void(const ProcessResult &)> onDone) {
    QProcess *proc = new QProcess(this);
    m_process = proc;
    proc->setWorkingDirectory(workingDir);
    proc->setProcessEnvironment(gitEnvironment());
    proc->setStandardInputFile(QProcess::nullDevice());

    const quint64 gen = m_generation;
    auto done = std::make_shared<bool>(false);
    auto callback = std::make_shared<std::function<void(const ProcessResult &)>>(std::move(onDone));

    auto complete = [this, proc, gen, done, callback]() {
        if (*done) return;
        *done = true;
        if (m_process == proc) m_process = nullptr;
        proc->disconnect(this);

        ProcessResult res;
        res.started = proc->error() != QProcess::FailedToStart;
        res.exitCode = proc->exitCode();
        res.ok = res.started && proc->exitStatus() == QProcess::NormalExit && res.exitCode == 0;
        res.stdoutText = QString::fromUtf8(proc->readAllStandardOutput());
        res.stderrText = QString::fromUtf8(proc->readAllStandardError());
        res.errorString = proc->errorString();
        proc->deleteLater();

        if (gen != m_generation) return;
        if (*callback) (*callback)(res);
    };

    connect(proc, &QProcess::finished, this, [complete]() { complete(); });
    connect(proc, &QProcess::errorOccurred, this, [complete](QProcess::ProcessError err) {
        if (err == QProcess::FailedToStart) complete();
    });

    proc->start(QStringLiteral("git"), args);
}

void GitActions::killProcess() {
    if (!m_process) return;
    QProcess *proc = m_process;
    m_process = nullptr;
    proc->disconnect(this);
    if (proc->state() != QProcess::NotRunning) {
        connect(proc, &QProcess::finished, proc, &QObject::deleteLater);
        proc->kill();
    } else {
        proc->deleteLater();
    }
}

void GitActions::finishCurrent(bool ok, const QString &summary) {
    const QPointer<GitActions> guard(this);
    resetCurrentState();
    emit finished(ok, summary);
    if (!guard) return;
    if (!m_active && !m_aborting && !m_queue.isEmpty()) {
        startNext();
    }
}

void GitActions::resetCurrentState() {
    m_active = false;
    m_startedMerge = false;
    m_aborting = false;
    m_pullFallback = false;
    m_current = {};
    m_gitDir.clear();
    m_repoRoot.clear();
    m_branch.clear();
    m_hasUpstream = false;
    m_remote.clear();
    m_pullRetries = 0;
    m_conflictedFiles.clear();
    m_abortReasonOverride.clear();
}

QString GitActions::effectiveCallbackCwd() const {
    if (!m_repoRoot.isEmpty()) {
        const QString canonCurrent = QFileInfo(m_current.cwd).canonicalFilePath();
        const QString canonRoot = QFileInfo(m_repoRoot).canonicalFilePath();
        if (!canonCurrent.isEmpty() && canonCurrent == canonRoot) {
            return m_current.cwd;
        }
        return m_repoRoot;
    }
    return m_current.cwd;
}

} // namespace AiAgent
