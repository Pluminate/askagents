#include "WorktreeManager.h"
#include "AiDataPaths.h"

#include <QDir>
#include <QSet>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>

namespace AiAgent {

namespace {

struct CmdResult {
    int exitCode = -1;
    QString stdoutText;
    QString stderrText;
};

CmdResult runGit(const QString &cwd, const QStringList &args, int timeoutMs = 15000) {
    CmdResult res;
    if (cwd.isEmpty() || !QDir(cwd).exists()) {
        res.stderrText = QStringLiteral("Working directory does not exist.");
        return res;
    }
    QProcess proc;
    proc.setWorkingDirectory(cwd);
    proc.start(QStringLiteral("git"), args);
    if (!proc.waitForFinished(timeoutMs)) {
        proc.kill();
        res.stderrText = QStringLiteral("git command timed out.");
        return res;
    }
    res.exitCode = proc.exitCode();
    res.stdoutText = QString::fromUtf8(proc.readAllStandardOutput());
    res.stderrText = QString::fromUtf8(proc.readAllStandardError());
    return res;
}

// Whether `wtPath` is the top of a checkout that shares the repository of `projectPath`.
bool isWorktreeOf(const QString &projectPath, const QString &wtPath) {
    const auto dir = [](const QString &cwd, const QString &what) {
        const CmdResult r = runGit(cwd, {QStringLiteral("rev-parse"), what}, 4000);
        return r.exitCode != 0 ? QString() : QFileInfo(QDir(cwd), r.stdoutText.trimmed()).canonicalFilePath();
    };
    const QString common = dir(projectPath, QStringLiteral("--git-common-dir"));
    return !common.isEmpty() && dir(wtPath, QStringLiteral("--git-common-dir")) == common
        && dir(wtPath, QStringLiteral("--show-toplevel")) == QFileInfo(wtPath).canonicalFilePath();
}

} // namespace

bool WorktreeManager::isGitRepository(const QString &dir) {
    if (dir.isEmpty()) return false;
    const CmdResult r = runGit(dir, {QStringLiteral("rev-parse"), QStringLiteral("--is-inside-work-tree")}, 4000);
    return r.exitCode == 0 && r.stdoutText.trimmed() == QLatin1String("true");
}

bool WorktreeManager::isGhCliAvailable() {
    static int cached = -1;
    if (cached == -1) {
        cached = !QStandardPaths::findExecutable(QStringLiteral("gh")).isEmpty() ? 1 : 0;
    }
    return cached == 1;
}

WorktreeCreateResult WorktreeManager::createWorktree(const QString &projectPath, const QString &sessionId) {
    WorktreeCreateResult res;
    if (!isGitRepository(projectPath)) {
        res.error = QStringLiteral("Project is not a git repository.");
        return res;
    }

    const QFileInfo projInfo(projectPath);
    const QString safeId = QString(sessionId).replace(QRegularExpression(QStringLiteral("[^a-zA-Z0-9_-]")), QStringLiteral("-"));
    // Worktrees live in the per-user data directory instead of next to the
    // project, so a moved/re-cloned checkout doesn't lose them and they never
    // clutter the project's parent folder. The Git panel still discovers them
    // through `git worktree list`.
    const QString wtRoot = AiDataPaths::worktreesDir();
    QDir().mkpath(wtRoot);

    const QString wtPath = QDir(wtRoot).filePath(QStringLiteral("%1-%2").arg(projInfo.fileName(), safeId));
    const QString branch = QStringLiteral("pluminate/%1").arg(safeId);

    if (QDir(wtPath).exists()) {
        if (!isWorktreeOf(projectPath, wtPath)) {
            res.error = QStringLiteral("%1 exists but is not a worktree of this project. Move it away and try again.").arg(wtPath);
            return res;
        }
        res.ok = true;
        res.worktreePath = wtPath;
        res.branchName = branch;
        return res;
    }

    const CmdResult r = runGit(projectPath,
                               {QStringLiteral("worktree"), QStringLiteral("add"),
                                QStringLiteral("-b"), branch, wtPath, QStringLiteral("HEAD")},
                               20000);
    if (r.exitCode != 0) {
        // Branch may already exist; retry without -b
        const CmdResult r2 = runGit(projectPath,
                                    {QStringLiteral("worktree"), QStringLiteral("add"), wtPath, branch},
                                    20000);
        if (r2.exitCode != 0) {
            res.error = !r2.stderrText.trimmed().isEmpty() ? r2.stderrText.trimmed() : r.stderrText.trimmed();
            // A killed or failed checkout must not pass for a finished one next time. The folder
            // was not there before; the branch may have been, so it stays.
            runGit(projectPath, {QStringLiteral("worktree"), QStringLiteral("remove"), QStringLiteral("--force"),
                                 QStringLiteral("--force"), wtPath}, 20000);
            QDir(wtPath).removeRecursively();
            runGit(projectPath, {QStringLiteral("worktree"), QStringLiteral("prune")}, 20000);
            return res;
        }
    }

    res.ok = true;
    res.worktreePath = wtPath;
    res.branchName = branch;
    return res;
}

QString WorktreeManager::commitContext(const QString &cwd, const QString &rev, int maxBytes, QString *errorOut) {
    const QString trimmedRev = rev.trimmed();
    static const QRegularExpression revRe(QStringLiteral("^[0-9a-fA-F]{4,64}$"));
    if (cwd.isEmpty() || !QDir(cwd).exists() || !revRe.match(trimmedRev).hasMatch()) {
        if (errorOut) *errorOut = QStringLiteral("Invalid commit reference.");
        return QString();
    }
    if (!isGitRepository(cwd)) {
        if (errorOut) *errorOut = QStringLiteral("Project is not a git repository.");
        return QString();
    }

    // Compact header (hash, author/date, message) instead of `--format=fuller`,
    // which repeats author/committer/dates and costs tokens for no benefit.
    const CmdResult meta = runGit(cwd, {QStringLiteral("show"), QStringLiteral("--no-color"),
                                        QStringLiteral("--no-patch"), QStringLiteral("--date=short"),
                                        QStringLiteral("--format=commit %H%n%an, %ad%n%n%B"),
                                        trimmedRev}, 15000);
    if (meta.exitCode != 0) {
        if (errorOut) *errorOut = !meta.stderrText.trimmed().isEmpty() ? meta.stderrText.trimmed()
                                                                       : QStringLiteral("Could not read commit.");
        return QString();
    }

    // Only changed-file references (with +/- counts) are sent to the AI. Diffs for
    // large commits are expensive because the CLI replays the prompt on every tool
    // step; the file list gives the AI a scope without preloading the patch.
    // Merge commits compare with the first parent; root commits have no parent.
    const CmdResult parents = runGit(cwd, {QStringLiteral("rev-list"), QStringLiteral("--parents"),
                                           QStringLiteral("-n"), QStringLiteral("1"), trimmedRev}, 5000);
    const QStringList parts = parents.stdoutText.trimmed().split(QLatin1Char(' '), Qt::SkipEmptyParts);
    QString numstat;
    if (parts.size() >= 2) {
        numstat = runGit(cwd, {QStringLiteral("diff"), QStringLiteral("--no-color"), QStringLiteral("--numstat"),
                               parts.at(1), trimmedRev}, 15000).stdoutText;
    } else {
        numstat = runGit(cwd, {QStringLiteral("show"), QStringLiteral("--no-color"), QStringLiteral("--format="),
                               QStringLiteral("--numstat"), trimmedRev}, 15000).stdoutText;
    }

    static const QRegularExpression noiseRe(
        QStringLiteral(R"((^|/)(package-lock\.json|yarn\.lock|pnpm-lock\.yaml|Cargo\.lock|poetry\.lock|Podfile\.lock|gradle\.lockfile)$|\.min\.(js|css)$|\.lock$)"));
    QStringList changed;
    int noiseCount = 0;
    QSet<QString> seen;
    for (const QString &line : numstat.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        const QStringList cols = line.split(QLatin1Char('\t'));
        if (cols.size() < 3) continue;
        const QString name = cols.mid(2).join(QLatin1Char('\t')).trimmed();
        if (name.isEmpty() || seen.contains(name)) continue;
        seen.insert(name);
        if (noiseRe.match(name).hasMatch()) { ++noiseCount; continue; }
        const bool binary = cols.at(0) == QLatin1String("-");
        changed << (binary ? QStringLiteral("- %1 (binary)").arg(name)
                           : QStringLiteral("- %1 (+%2/-%3)").arg(name, cols.at(0), cols.at(1)));
    }

    QString head = meta.stdoutText.trimmed();
    head += QStringLiteral("\n\nChanged files (reference list; start here, related files may still be inspected). "
                           "For a file's diff run `git show %1 -- <path>` instead of reading whole files:")
                .arg(trimmedRev.left(12));
    if (changed.isEmpty()) changed << QStringLiteral("- (no file changes in this commit)");

    // Truncate on a line boundary and say how many entries were dropped.
    QString out = head;
    int shown = 0;
    for (const QString &entry : changed) {
        if (maxBytes > 0 && out.size() + 1 + entry.size() > maxBytes) break;
        out += QLatin1Char('\n') + entry;
        ++shown;
    }
    const int omitted = int(changed.size()) - shown;
    if (omitted > 0) {
        out += QStringLiteral("\n... [changed-file list truncated; %1 more file(s)]").arg(omitted);
    }
    if (noiseCount > 0) {
        out += QStringLiteral("\n(%1 lock/minified file(s) omitted)").arg(noiseCount);
    }
    if (maxBytes > 0 && shown == 0 && head.size() > maxBytes) {
        out = head.left(maxBytes) + QStringLiteral("\n... [changed-file list truncated]");
    }
    return out;
}

bool WorktreeManager::removeWorktree(const QString &projectPath, const QString &worktreePath, QString *errorOut) {
    if (projectPath.isEmpty() || worktreePath.isEmpty()) return false;
    const CmdResult r = runGit(projectPath,
                               {QStringLiteral("worktree"), QStringLiteral("remove"), QStringLiteral("--force"), worktreePath},
                               15000);
    if (r.exitCode != 0) {
        if (errorOut) *errorOut = r.stderrText.trimmed();
        return false;
    }
    return true;
}

WorkspaceDiffSummary WorktreeManager::collectDiff(const QString &cwd, int maxDiffBytes) {
    WorkspaceDiffSummary out;
    if (!isGitRepository(cwd)) return out;
    out.isGitRepo = true;

    const CmdResult statusRes = runGit(cwd, {QStringLiteral("status"), QStringLiteral("--porcelain"), QStringLiteral("-uall")});
    if (statusRes.exitCode != 0) return out;

    const CmdResult numstatRes = runGit(cwd, {QStringLiteral("diff"), QStringLiteral("HEAD"), QStringLiteral("--numstat")});
    QMap<QString, QPair<int, int>> numstats;
    for (const QString &line : numstatRes.stdoutText.split('\n', Qt::SkipEmptyParts)) {
        const QStringList parts = line.split('\t');
        if (parts.size() >= 3) {
            const int ins = parts[0].toInt();
            const int del = parts[1].toInt();
            numstats[parts[2].trimmed()] = {ins, del};
        }
    }

    const CmdResult statRes = runGit(cwd, {QStringLiteral("diff"), QStringLiteral("HEAD"), QStringLiteral("--stat")});
    out.diffStat = statRes.stdoutText.trimmed();

    const CmdResult diffRes = runGit(cwd, {QStringLiteral("diff"), QStringLiteral("HEAD")});
    out.fullUnifiedDiff = diffRes.stdoutText;
    if (out.fullUnifiedDiff.size() > maxDiffBytes) {
        out.fullUnifiedDiff = out.fullUnifiedDiff.left(maxDiffBytes) + QStringLiteral("\n... [diff truncated]");
    }

    for (const QString &rawLine : statusRes.stdoutText.split('\n', Qt::SkipEmptyParts)) {
        if (rawLine.size() < 4) continue;
        const QString xy = rawLine.left(2).trimmed();
        QString path = rawLine.mid(3).trimmed();
        if (path.contains(QStringLiteral(" -> "))) {
            path = path.section(QStringLiteral(" -> "), 1);
        }
        // Ignore internal pluminate metadata
        if (path.startsWith(QStringLiteral(".pluminate/"))) continue;

        FileDiffEntry entry;
        entry.path = path;
        entry.status = xy.isEmpty() ? QStringLiteral("M") : xy.left(1);
        if (numstats.contains(path)) {
            entry.insertions = numstats[path].first;
            entry.deletions = numstats[path].second;
        } else if (entry.status == QLatin1String("?")) {
            // Read untracked file and format as a proper unified diff hunk
            const QString absPath = QDir(cwd).filePath(path);
            QFile f(absPath);
            if (QFileInfo(absPath).isFile() && f.open(QIODevice::ReadOnly | QIODevice::Text)) {
                const QString content = QString::fromUtf8(f.read(32768));
                if (!content.isEmpty()) {
                    QStringList lines = content.split('\n');
                    if (content.endsWith('\n') && !lines.isEmpty()) {
                        lines.removeLast();
                    }
                    entry.insertions = lines.size();
                    QString diffBody;
                    diffBody.reserve(content.size() + lines.size() + 64);
                    diffBody += QStringLiteral("--- /dev/null\n+++ b/%1\n@@ -0,0 +1,%2 @@\n")
                                    .arg(path)
                                    .arg(lines.size());
                    for (const QString &ln : lines) {
                        diffBody += '+';
                        diffBody += ln;
                        diffBody += '\n';
                    }
                    entry.unifiedDiff = diffBody;
                }
            }
        }
        if (entry.unifiedDiff.isEmpty() && entry.status != QLatin1String("?")) {
            const CmdResult fileDiff = runGit(cwd, {QStringLiteral("diff"), QStringLiteral("HEAD"), QStringLiteral("--"), path}, 5000);
            entry.unifiedDiff = fileDiff.stdoutText.left(32768);
        }
        out.totalInsertions += entry.insertions;
        out.totalDeletions += entry.deletions;
        out.files.append(entry);
    }

    return out;
}

bool WorktreeManager::revertFile(const QString &cwd, const QString &relPath, QString *errorOut) {
    if (cwd.isEmpty() || relPath.isEmpty()) return false;
    // Check if untracked
    const CmdResult st = runGit(cwd, {QStringLiteral("status"), QStringLiteral("--porcelain"), QStringLiteral("--"), relPath});
    if (st.stdoutText.trimmed().startsWith(QLatin1String("??"))) {
        if (!QFile::remove(QDir(cwd).filePath(relPath))) {
            if (errorOut) *errorOut = QStringLiteral("Failed to remove untracked file %1").arg(relPath);
            return false;
        }
        return true;
    }
    const CmdResult r = runGit(cwd, {QStringLiteral("checkout"), QStringLiteral("HEAD"), QStringLiteral("--"), relPath});
    if (r.exitCode != 0) {
        if (errorOut) *errorOut = r.stderrText.trimmed();
        return false;
    }
    return true;
}

bool WorktreeManager::mergeWorktreeIntoProject(const QString &projectPath,
                                               const QString &worktreePath,
                                               const QString &branchName,
                                               QString *errorOut) {
    if (projectPath.isEmpty() || worktreePath.isEmpty() || branchName.isEmpty()) return false;
    // Stage & commit any uncommitted changes inside the worktree first
    const CmdResult st = runGit(worktreePath, {QStringLiteral("status"), QStringLiteral("--porcelain")});
    if (!st.stdoutText.trimmed().isEmpty()) {
        // A failed add/commit would leave the newest edits out of the merge while
        // still reporting success, so stop here instead.
        const CmdResult addRes = runGit(worktreePath, {QStringLiteral("add"), QStringLiteral("-A")});
        const CmdResult commitRes = addRes.exitCode == 0
            ? runGit(worktreePath, {QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("Pluminate AI session changes")})
            : addRes;
        if (commitRes.exitCode != 0) {
            if (errorOut) {
                const QString why = !commitRes.stderrText.trimmed().isEmpty() ? commitRes.stderrText.trimmed()
                                                                              : commitRes.stdoutText.trimmed();
                *errorOut = QStringLiteral("Could not commit the worktree changes before merging: %1").arg(why);
            }
            return false;
        }
    }
    const CmdResult mergeRes = runGit(projectPath, {QStringLiteral("merge"), QStringLiteral("--no-edit"), branchName}, 20000);
    if (mergeRes.exitCode != 0) {
        // Merge conflicts are reported on stdout, not stderr.
        if (errorOut) *errorOut = !mergeRes.stderrText.trimmed().isEmpty() ? mergeRes.stderrText.trimmed()
                                                                           : mergeRes.stdoutText.trimmed();
        return false;
    }
    return true;
}

} // namespace AiAgent
