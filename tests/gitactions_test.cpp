#include <QtTest>

#include "GitActions.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTimer>

using namespace AiAgent;

namespace {

struct CmdResult {
    bool ok = false;
    int exitCode = -1;
    QString out;
    QString err;
};

CmdResult runGitSync(const QString &cwd, const QStringList &args) {
    QProcess proc;
    proc.setWorkingDirectory(cwd);
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("LC_ALL"), QStringLiteral("C"));
    env.insert(QStringLiteral("GIT_TERMINAL_PROMPT"), QStringLiteral("0"));
    proc.setProcessEnvironment(env);
    proc.setStandardInputFile(QProcess::nullDevice());
    proc.start(QStringLiteral("git"), args);
    const bool finished = proc.waitForFinished(15000);
    CmdResult res;
    res.exitCode = proc.exitCode();
    res.ok = finished && proc.exitStatus() == QProcess::NormalExit && res.exitCode == 0;
    res.out = QString::fromUtf8(proc.readAllStandardOutput());
    res.err = QString::fromUtf8(proc.readAllStandardError());
    return res;
}

bool writeText(const QString &path, const QString &text) {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    const QByteArray bytes = text.toUtf8();
    return file.write(bytes) == bytes.size();
}

QString readText(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
}

void configureRepoIdentity(const QString &repoDir) {
    QVERIFY(runGitSync(repoDir, {QStringLiteral("config"), QStringLiteral("user.name"), QStringLiteral("Test Author")}).ok);
    QVERIFY(runGitSync(repoDir, {QStringLiteral("config"), QStringLiteral("user.email"), QStringLiteral("author@example.com")}).ok);
    QVERIFY(runGitSync(repoDir, {QStringLiteral("config"), QStringLiteral("commit.gpgsign"), QStringLiteral("false")}).ok);
    // Isolate from any global hooksPath on the host machine.
    QVERIFY(runGitSync(repoDir, {QStringLiteral("config"), QStringLiteral("core.hooksPath"), QStringLiteral(".git/hooks")}).ok);
}

struct RepoFixture {
    QTemporaryDir root;
    QString bareDir;
    QString localDir;
    QString peerDir;

    bool init(bool setLocalUpstream = true) {
        if (!root.isValid()) return false;
        bareDir = root.filePath(QStringLiteral("remote.git"));
        localDir = root.filePath(QStringLiteral("local"));
        peerDir = root.filePath(QStringLiteral("peer"));

        if (!QDir().mkpath(bareDir)) return false;
        if (!runGitSync(bareDir, {QStringLiteral("init"), QStringLiteral("--bare"), QStringLiteral("-b"), QStringLiteral("main")}).ok)
            return false;

        if (!QDir().mkpath(localDir)) return false;
        if (!runGitSync(localDir, {QStringLiteral("init"), QStringLiteral("-b"), QStringLiteral("main")}).ok)
            return false;
        configureRepoIdentity(localDir);
        if (!runGitSync(localDir, {QStringLiteral("remote"), QStringLiteral("add"), QStringLiteral("origin"), bareDir}).ok)
            return false;

        if (!writeText(QDir(localDir).filePath(QStringLiteral("README.md")), QStringLiteral("initial line\n")))
            return false;
        if (!runGitSync(localDir, {QStringLiteral("add"), QStringLiteral("-A")}).ok) return false;
        if (!runGitSync(localDir, {QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("Initial commit")}).ok)
            return false;

        if (setLocalUpstream) {
            if (!runGitSync(localDir, {QStringLiteral("push"), QStringLiteral("-u"), QStringLiteral("origin"), QStringLiteral("main")}).ok)
                return false;
        }
        return true;
    }

    bool initPeer() {
        if (!runGitSync(root.path(), {QStringLiteral("clone"), bareDir, peerDir}).ok) return false;
        configureRepoIdentity(peerDir);
        return true;
    }
};

} // namespace

class GitActionsTest : public QObject {
    Q_OBJECT

private slots:
    void commitGeneratesMessageAndUsesConfiguredIdentity() {
        RepoFixture fx;
        QVERIFY(fx.init());

        QVERIFY(writeText(QDir(fx.localDir).filePath(QStringLiteral("hello.txt")), QStringLiteral("hello world\n")));

        QString seenCwd;
        QString seenDiff;
        QString seenSubjects;

        GitActions actions(
            [&](const QString &cwd, const QString &diff, const QString &recentSubjects,
                std::function<void(const QString &)> done) {
                seenCwd = cwd;
                seenDiff = diff;
                seenSubjects = recentSubjects;
                QTimer::singleShot(10, [done = std::move(done)] {
                    done(QStringLiteral("Add hello greeting file"));
                });
            },
            nullptr);

        QSignalSpy finished(&actions, &GitActions::finished);
        QSignalSpy progress(&actions, &GitActions::progress);

        actions.commit(fx.localDir);
        QVERIFY(actions.busy());
        QVERIFY(finished.wait(15000));
        QVERIFY(!actions.busy());
        QVERIFY(progress.count() >= 1);

        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.at(0).at(0).toBool(), true);
        QCOMPARE(seenCwd, QDir::cleanPath(fx.localDir));
        QVERIFY(seenDiff.contains(QStringLiteral("hello.txt")));
        QVERIFY(seenDiff.contains(QStringLiteral("1 file changed"))); // --stat included
        QVERIFY(seenDiff.contains(QStringLiteral("+hello world")));
        QCOMPARE(seenSubjects, QStringLiteral("Initial commit"));

        const CmdResult log = runGitSync(fx.localDir, {QStringLiteral("log"), QStringLiteral("-1"), QStringLiteral("--format=%an <%ae>%n%B")});
        QVERIFY(log.ok);
        QVERIFY(log.out.startsWith(QStringLiteral("Test Author <author@example.com>\nAdd hello greeting file")));
        QVERIFY(!log.out.contains(QStringLiteral("Co-Authored-By"), Qt::CaseInsensitive));
        QVERIFY(!log.out.contains(QStringLiteral("Generated"), Qt::CaseInsensitive));
    }

    void commitFallsBackToPlainMessageWhenEmpty() {
        RepoFixture fx;
        QVERIFY(fx.init());

        QVERIFY(writeText(QDir(fx.localDir).filePath(QStringLiteral("notes.txt")), QStringLiteral("some note\n")));

        GitActions actions(
            [](const QString &, const QString &, const QString &, std::function<void(const QString &)> done) {
                done(QStringLiteral("   \n  "));
            },
            nullptr);

        QSignalSpy finished(&actions, &GitActions::finished);
        actions.commit(fx.localDir);
        QVERIFY(finished.wait(15000));
        QCOMPARE(finished.at(0).at(0).toBool(), true);

        const CmdResult subject = runGitSync(fx.localDir, {QStringLiteral("log"), QStringLiteral("-1"), QStringLiteral("--format=%s")});
        QVERIFY(subject.ok);
        QVERIFY(!subject.out.trimmed().isEmpty());
        QVERIFY(!subject.out.contains(QStringLiteral("AI"), Qt::CaseInsensitive));
    }

    void commitReportsNothingToCommit() {
        RepoFixture fx;
        QVERIFY(fx.init());

        bool writerCalled = false;
        GitActions actions(
            [&](const QString &, const QString &, const QString &, std::function<void(const QString &)> done) {
                writerCalled = true;
                done(QStringLiteral("Should not happen"));
            },
            nullptr);

        QSignalSpy finished(&actions, &GitActions::finished);
        actions.commit(fx.localDir);
        QVERIFY(finished.wait(15000));

        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.at(0).at(0).toBool(), true);
        QCOMPARE(finished.at(0).at(1).toString(), QStringLiteral("Nothing to commit"));
        QVERIFY(!writerCalled);
    }

    void commitReportsHookFailureWithoutSkippingHooks() {
#ifdef Q_OS_WIN
        QSKIP("POSIX shell hook");
#endif
        RepoFixture fx;
        QVERIFY(fx.init());

        const QString hookPath = QDir(fx.localDir).filePath(QStringLiteral(".git/hooks/pre-commit"));
        QVERIFY(QDir().mkpath(QFileInfo(hookPath).absolutePath()));
        QVERIFY(writeText(hookPath, QStringLiteral("#!/bin/sh\necho 'lint check failed' >&2\nexit 1\n")));
        QVERIFY(QFile::setPermissions(hookPath, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));

        QVERIFY(writeText(QDir(fx.localDir).filePath(QStringLiteral("bad.txt")), QStringLiteral("oops\n")));

        GitActions actions(
            [](const QString &, const QString &, const QString &, std::function<void(const QString &)> done) {
                done(QStringLiteral("Add bad file"));
            },
            nullptr);

        QSignalSpy finished(&actions, &GitActions::finished);
        actions.commit(fx.localDir);
        QVERIFY(finished.wait(15000));

        QCOMPARE(finished.at(0).at(0).toBool(), false);
        QVERIFY2(finished.at(0).at(1).toString().contains(QStringLiteral("lint check failed")),
                 qPrintable(finished.at(0).at(1).toString()));
    }

    void pushWithNoUpstreamSetsUpstream() {
        RepoFixture fx;
        QVERIFY(fx.init(/*setLocalUpstream=*/false));

        // Confirm no upstream before pushing.
        QVERIFY(!runGitSync(fx.localDir, {QStringLiteral("rev-parse"), QStringLiteral("--abbrev-ref"), QStringLiteral("@{u}")}).ok);

        GitActions actions(nullptr, nullptr);
        QSignalSpy finished(&actions, &GitActions::finished);
        actions.push(fx.localDir);
        QVERIFY(finished.wait(15000));

        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.at(0).at(0).toBool(), true);

        const CmdResult upstream = runGitSync(fx.localDir, {QStringLiteral("rev-parse"), QStringLiteral("--abbrev-ref"), QStringLiteral("@{u}")});
        QVERIFY(upstream.ok);
        QCOMPARE(upstream.out.trimmed(), QStringLiteral("origin/main"));

        const CmdResult remoteHead = runGitSync(fx.bareDir, {QStringLiteral("rev-parse"), QStringLiteral("refs/heads/main")});
        const CmdResult localHead = runGitSync(fx.localDir, {QStringLiteral("rev-parse"), QStringLiteral("HEAD")});
        QVERIFY(remoteHead.ok && localHead.ok);
        QCOMPARE(remoteHead.out.trimmed(), localHead.out.trimmed());
    }

    void rejectedPushCleanlyPullsAndPushes() {
        RepoFixture fx;
        QVERIFY(fx.init());
        QVERIFY(fx.initPeer());

        // Peer pushes a non-conflicting file.
        QVERIFY(writeText(QDir(fx.peerDir).filePath(QStringLiteral("remote.txt")), QStringLiteral("from peer\n")));
        QVERIFY(runGitSync(fx.peerDir, {QStringLiteral("add"), QStringLiteral("-A")}).ok);
        QVERIFY(runGitSync(fx.peerDir, {QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("Peer commit")}).ok);
        QVERIFY(runGitSync(fx.peerDir, {QStringLiteral("push")}).ok);

        // Local commits a different file (and also has an unrelated untracked file, which should not block pull).
        QVERIFY(writeText(QDir(fx.localDir).filePath(QStringLiteral("local.txt")), QStringLiteral("from local\n")));
        QVERIFY(runGitSync(fx.localDir, {QStringLiteral("add"), QStringLiteral("local.txt")}).ok);
        QVERIFY(runGitSync(fx.localDir, {QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("Local commit")}).ok);
        QVERIFY(writeText(QDir(fx.localDir).filePath(QStringLiteral("scratch.tmp")), QStringLiteral("untracked\n")));

        bool resolverCalled = false;
        GitActions actions(
            nullptr,
            [&](const QString &, const QStringList &, std::function<void(bool, const QString &)> done) {
                resolverCalled = true;
                done(false, QStringLiteral("unexpected"));
            });

        QSignalSpy finished(&actions, &GitActions::finished);
        actions.push(fx.localDir);
        QVERIFY(finished.wait(15000));

        QCOMPARE(finished.count(), 1);
        QVERIFY2(finished.at(0).at(0).toBool(), qPrintable(finished.at(0).at(1).toString()));
        QVERIFY(!resolverCalled);

        // Verify remote now has both commits via merge (not rebase).
        const CmdResult remoteHead = runGitSync(fx.bareDir, {QStringLiteral("rev-parse"), QStringLiteral("refs/heads/main")});
        const CmdResult localHead = runGitSync(fx.localDir, {QStringLiteral("rev-parse"), QStringLiteral("HEAD")});
        QCOMPARE(remoteHead.out.trimmed(), localHead.out.trimmed());

        const CmdResult parents = runGitSync(fx.localDir, {QStringLiteral("rev-list"), QStringLiteral("--parents"), QStringLiteral("-n"), QStringLiteral("1"), QStringLiteral("HEAD")});
        QCOMPARE(parents.out.trimmed().split(QLatin1Char(' ')).size(), 3); // merge commit has 2 parents
        QVERIFY(QFileInfo::exists(QDir(fx.localDir).filePath(QStringLiteral("remote.txt"))));
        QVERIFY(QFileInfo::exists(QDir(fx.localDir).filePath(QStringLiteral("local.txt"))));
    }

    void conflictResolvedAndPushed() {
        RepoFixture fx;
        QVERIFY(fx.init());
        QVERIFY(fx.initPeer());

        // Peer edits README.md and pushes.
        QVERIFY(writeText(QDir(fx.peerDir).filePath(QStringLiteral("README.md")), QStringLiteral("remote version\n")));
        QVERIFY(runGitSync(fx.peerDir, {QStringLiteral("add"), QStringLiteral("-A")}).ok);
        QVERIFY(runGitSync(fx.peerDir, {QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("Remote edit")}).ok);
        QVERIFY(runGitSync(fx.peerDir, {QStringLiteral("push")}).ok);

        // Local edits the same line in README.md and commits.
        QVERIFY(writeText(QDir(fx.localDir).filePath(QStringLiteral("README.md")), QStringLiteral("local version\n")));
        QVERIFY(runGitSync(fx.localDir, {QStringLiteral("add"), QStringLiteral("-A")}).ok);
        QVERIFY(runGitSync(fx.localDir, {QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("Local edit")}).ok);

        QStringList seenFiles;
        GitActions actions(
            nullptr,
            [&](const QString &cwd, const QStringList &files, std::function<void(bool, const QString &)> done) {
                seenFiles = files;
                // Confirm git actually wrote conflict markers before we resolve.
                const QString path = QDir(cwd).filePath(QStringLiteral("README.md"));
                QVERIFY(readText(path).contains(QStringLiteral("<<<<<<<")));
                QVERIFY(writeText(path, QStringLiteral("merged version\n")));
                QTimer::singleShot(10, [done = std::move(done)] { done(true, QString()); });
            });

        QSignalSpy finished(&actions, &GitActions::finished);
        actions.push(fx.localDir);
        QVERIFY(finished.wait(15000));

        QCOMPARE(finished.count(), 1);
        QVERIFY2(finished.at(0).at(0).toBool(), qPrintable(finished.at(0).at(1).toString()));
        QCOMPARE(seenFiles, QStringList{QStringLiteral("README.md")});

        // Remote should have the resolved content.
        const CmdResult remoteContent = runGitSync(fx.bareDir, {QStringLiteral("show"), QStringLiteral("main:README.md")});
        QVERIFY(remoteContent.ok);
        QCOMPARE(remoteContent.out, QStringLiteral("merged version\n"));
        QVERIFY(!QFileInfo::exists(QDir(fx.localDir).filePath(QStringLiteral(".git/MERGE_HEAD"))));
    }

    void conflictResolverFailureAbortsMerge() {
        RepoFixture fx;
        QVERIFY(fx.init());
        QVERIFY(fx.initPeer());

        QVERIFY(writeText(QDir(fx.peerDir).filePath(QStringLiteral("README.md")), QStringLiteral("remote version\n")));
        QVERIFY(runGitSync(fx.peerDir, {QStringLiteral("add"), QStringLiteral("-A")}).ok);
        QVERIFY(runGitSync(fx.peerDir, {QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("Remote edit")}).ok);
        QVERIFY(runGitSync(fx.peerDir, {QStringLiteral("push")}).ok);

        QVERIFY(writeText(QDir(fx.localDir).filePath(QStringLiteral("README.md")), QStringLiteral("local version\n")));
        QVERIFY(runGitSync(fx.localDir, {QStringLiteral("add"), QStringLiteral("-A")}).ok);
        QVERIFY(runGitSync(fx.localDir, {QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("Local edit")}).ok);

        GitActions actions(
            nullptr,
            [](const QString &, const QStringList &, std::function<void(bool, const QString &)> done) {
                QTimer::singleShot(10, [done = std::move(done)] {
                    done(false, QStringLiteral("unable to reconcile changes"));
                });
            });

        QSignalSpy finished(&actions, &GitActions::finished);
        actions.push(fx.localDir);
        QVERIFY(finished.wait(15000));

        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.at(0).at(0).toBool(), false);
        const QString msg = finished.at(0).at(1).toString();
        QVERIFY2(msg.contains(QStringLiteral("unable to reconcile changes")), qPrintable(msg));
        QVERIFY2(msg.contains(QStringLiteral("abort"), Qt::CaseInsensitive), qPrintable(msg));

        // Merge must be cleanly aborted and working tree restored to local commit.
        QVERIFY(!QFileInfo::exists(QDir(fx.localDir).filePath(QStringLiteral(".git/MERGE_HEAD"))));
        QCOMPARE(readText(QDir(fx.localDir).filePath(QStringLiteral("README.md"))), QStringLiteral("local version\n"));
        const CmdResult status = runGitSync(fx.localDir, {QStringLiteral("status"), QStringLiteral("--porcelain")});
        QVERIFY(status.ok);
        QVERIFY(status.out.trimmed().isEmpty());
    }

    void conflictLeftoverMarkersAbortMerge() {
        RepoFixture fx;
        QVERIFY(fx.init());
        QVERIFY(fx.initPeer());

        QVERIFY(writeText(QDir(fx.peerDir).filePath(QStringLiteral("README.md")), QStringLiteral("remote version\n")));
        QVERIFY(runGitSync(fx.peerDir, {QStringLiteral("add"), QStringLiteral("-A")}).ok);
        QVERIFY(runGitSync(fx.peerDir, {QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("Remote edit")}).ok);
        QVERIFY(runGitSync(fx.peerDir, {QStringLiteral("push")}).ok);

        QVERIFY(writeText(QDir(fx.localDir).filePath(QStringLiteral("README.md")), QStringLiteral("local version\n")));
        QVERIFY(runGitSync(fx.localDir, {QStringLiteral("add"), QStringLiteral("-A")}).ok);
        QVERIFY(runGitSync(fx.localDir, {QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("Local edit")}).ok);

        GitActions actions(
            nullptr,
            [](const QString &, const QStringList &, std::function<void(bool, const QString &)> done) {
                // Claim success without removing the conflict markers.
                done(true, QString());
            });

        QSignalSpy finished(&actions, &GitActions::finished);
        actions.push(fx.localDir);
        QVERIFY(finished.wait(15000));

        QCOMPARE(finished.at(0).at(0).toBool(), false);
        QVERIFY2(finished.at(0).at(1).toString().contains(QStringLiteral("Conflict markers remain")),
                 qPrintable(finished.at(0).at(1).toString()));
        QVERIFY(!QFileInfo::exists(QDir(fx.localDir).filePath(QStringLiteral(".git/MERGE_HEAD"))));
        QCOMPARE(readText(QDir(fx.localDir).filePath(QStringLiteral("README.md"))), QStringLiteral("local version\n"));
    }

    void cancelDuringConflictResolutionAbortsMerge() {
        RepoFixture fx;
        QVERIFY(fx.init());
        QVERIFY(fx.initPeer());

        QVERIFY(writeText(QDir(fx.peerDir).filePath(QStringLiteral("README.md")), QStringLiteral("remote version\n")));
        QVERIFY(runGitSync(fx.peerDir, {QStringLiteral("add"), QStringLiteral("-A")}).ok);
        QVERIFY(runGitSync(fx.peerDir, {QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("Remote edit")}).ok);
        QVERIFY(runGitSync(fx.peerDir, {QStringLiteral("push")}).ok);

        QVERIFY(writeText(QDir(fx.localDir).filePath(QStringLiteral("README.md")), QStringLiteral("local version\n")));
        QVERIFY(runGitSync(fx.localDir, {QStringLiteral("add"), QStringLiteral("-A")}).ok);
        QVERIFY(runGitSync(fx.localDir, {QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("Local edit")}).ok);

        std::function<void(bool, const QString &)> savedDone;
        GitActions actions(
            nullptr,
            [&](const QString &, const QStringList &, std::function<void(bool, const QString &)> done) {
                savedDone = std::move(done);
            });

        QSignalSpy finished(&actions, &GitActions::finished);
        actions.push(fx.localDir);

        QVERIFY(QTest::qWaitFor([&] { return static_cast<bool>(savedDone); }, 15000));
        QVERIFY(QFileInfo::exists(QDir(fx.localDir).filePath(QStringLiteral(".git/MERGE_HEAD"))));

        QVERIFY(actions.modifiesTree());
        actions.cancel();
        QVERIFY(actions.modifiesTree()); // the merge is still being aborted
        QVERIFY(finished.wait(15000));
        QVERIFY(!actions.modifiesTree());
        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.at(0).at(0).toBool(), false);
        QVERIFY(!QFileInfo::exists(QDir(fx.localDir).filePath(QStringLiteral(".git/MERGE_HEAD"))));

        // Late callback after cancel must be ignored.
        savedDone(true, QString());
        QTest::qWait(50);
        QCOMPARE(finished.count(), 1);
    }

    void dirtyTrackedFilesStopPullAndDoNotStash() {
        RepoFixture fx;
        QVERIFY(fx.init());
        QVERIFY(fx.initPeer());

        QVERIFY(writeText(QDir(fx.peerDir).filePath(QStringLiteral("remote.txt")), QStringLiteral("from peer\n")));
        QVERIFY(runGitSync(fx.peerDir, {QStringLiteral("add"), QStringLiteral("-A")}).ok);
        QVERIFY(runGitSync(fx.peerDir, {QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("Peer commit")}).ok);
        QVERIFY(runGitSync(fx.peerDir, {QStringLiteral("push")}).ok);

        QVERIFY(writeText(QDir(fx.localDir).filePath(QStringLiteral("local.txt")), QStringLiteral("from local\n")));
        QVERIFY(runGitSync(fx.localDir, {QStringLiteral("add"), QStringLiteral("-A")}).ok);
        QVERIFY(runGitSync(fx.localDir, {QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("Local commit")}).ok);

        // Leave uncommitted edit in a tracked file.
        QVERIFY(writeText(QDir(fx.localDir).filePath(QStringLiteral("README.md")), QStringLiteral("dirty tracked edit\n")));

        GitActions actions(nullptr, nullptr);
        QSignalSpy finished(&actions, &GitActions::finished);
        actions.push(fx.localDir);
        QVERIFY(finished.wait(15000));

        QCOMPARE(finished.at(0).at(0).toBool(), false);
        QVERIFY2(finished.at(0).at(1).toString().contains(QStringLiteral("Commit first"), Qt::CaseInsensitive),
                 qPrintable(finished.at(0).at(1).toString()));

        // Working tree change untouched and no stash created.
        QCOMPARE(readText(QDir(fx.localDir).filePath(QStringLiteral("README.md"))), QStringLiteral("dirty tracked edit\n"));
        const CmdResult stash = runGitSync(fx.localDir, {QStringLiteral("stash"), QStringLiteral("list")});
        QVERIFY(stash.ok);
        QVERIFY(stash.out.trimmed().isEmpty());
    }

    void refusesDetachedHeadAndExistingMergeOrRebase() {
        RepoFixture fx;
        QVERIFY(fx.init());
        GitActions actions(nullptr, nullptr);

        // 1. Detached HEAD
        QVERIFY(runGitSync(fx.localDir, {QStringLiteral("checkout"), QStringLiteral("--detach"), QStringLiteral("HEAD")}).ok);
        {
            QSignalSpy finished(&actions, &GitActions::finished);
            actions.commit(fx.localDir);
            QVERIFY(finished.wait(15000));
            QCOMPARE(finished.at(0).at(0).toBool(), false);
            QVERIFY2(finished.at(0).at(1).toString().contains(QStringLiteral("detached"), Qt::CaseInsensitive),
                     qPrintable(finished.at(0).at(1).toString()));
        }
        QVERIFY(runGitSync(fx.localDir, {QStringLiteral("checkout"), QStringLiteral("main")}).ok);

        // 2. Existing merge in progress (must refuse AND not abort it)
        const QString mergeHead = QDir(fx.localDir).filePath(QStringLiteral(".git/MERGE_HEAD"));
        const CmdResult headSha = runGitSync(fx.localDir, {QStringLiteral("rev-parse"), QStringLiteral("HEAD")});
        QVERIFY(writeText(mergeHead, headSha.out));
        {
            QSignalSpy finished(&actions, &GitActions::finished);
            actions.push(fx.localDir);
            QVERIFY(finished.wait(15000));
            QCOMPARE(finished.at(0).at(0).toBool(), false);
            QVERIFY2(finished.at(0).at(1).toString().contains(QStringLiteral("merge"), Qt::CaseInsensitive),
                     qPrintable(finished.at(0).at(1).toString()));
            QVERIFY(QFileInfo::exists(mergeHead)); // did NOT abort someone else's merge
        }
        QFile::remove(mergeHead);

        // 3. Existing rebase in progress
        const QString rebaseDir = QDir(fx.localDir).filePath(QStringLiteral(".git/rebase-merge"));
        QVERIFY(QDir().mkpath(rebaseDir));
        {
            QSignalSpy finished(&actions, &GitActions::finished);
            actions.commit(fx.localDir);
            QVERIFY(finished.wait(15000));
            QCOMPARE(finished.at(0).at(0).toBool(), false);
            QVERIFY2(finished.at(0).at(1).toString().contains(QStringLiteral("rebase"), Qt::CaseInsensitive),
                     qPrintable(finished.at(0).at(1).toString()));
        }
        QDir(rebaseDir).removeRecursively();
    }

    void queuesDifferentActionAndIgnoresTrailingDuplicate() {
        RepoFixture fx;
        QVERIFY(fx.init());

        QVERIFY(writeText(QDir(fx.localDir).filePath(QStringLiteral("queued.txt")), QStringLiteral("hello\n")));

        std::function<void(const QString &)> savedWriteDone;
        GitActions actions(
            [&](const QString &, const QString &, const QString &, std::function<void(const QString &)> done) {
                savedWriteDone = std::move(done);
            },
            nullptr);

        QSignalSpy finished(&actions, &GitActions::finished);

        actions.commit(fx.localDir);
        actions.commit(fx.localDir); // duplicate of active Commit -> ignored
        actions.push(fx.localDir);   // different -> queued
        actions.push(fx.localDir);   // duplicate of last queued Push -> ignored

        QVERIFY(QTest::qWaitFor([&] { return static_cast<bool>(savedWriteDone); }, 15000));
        savedWriteDone(QStringLiteral("Add queued file"));

        QVERIFY(QTest::qWaitFor([&] { return finished.count() == 2; }, 15000));
        QVERIFY(!actions.busy());
        QCOMPARE(finished.at(0).at(0).toBool(), true);
        QCOMPARE(finished.at(1).at(0).toBool(), true);

        const CmdResult remoteContent = runGitSync(fx.bareDir, {QStringLiteral("show"), QStringLiteral("main:queued.txt")});
        QVERIFY(remoteContent.ok);
        QCOMPARE(remoteContent.out, QStringLiteral("hello\n"));
    }

    void rejectedPushLeavesTreeAloneWhenNotAllowedToModifyIt() {
        RepoFixture fx;
        QVERIFY(fx.init());
        QVERIFY(fx.initPeer());

        QVERIFY(writeText(QDir(fx.peerDir).filePath(QStringLiteral("remote.txt")), QStringLiteral("from peer\n")));
        QVERIFY(runGitSync(fx.peerDir, {QStringLiteral("add"), QStringLiteral("-A")}).ok);
        QVERIFY(runGitSync(fx.peerDir, {QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("Peer commit")}).ok);
        QVERIFY(runGitSync(fx.peerDir, {QStringLiteral("push")}).ok);

        QVERIFY(writeText(QDir(fx.localDir).filePath(QStringLiteral("local.txt")), QStringLiteral("from local\n")));
        QVERIFY(runGitSync(fx.localDir, {QStringLiteral("add"), QStringLiteral("-A")}).ok);
        QVERIFY(runGitSync(fx.localDir, {QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("Local commit")}).ok);
        // An edit in flight, as an agent would leave it.
        QVERIFY(writeText(QDir(fx.localDir).filePath(QStringLiteral("README.md")), QStringLiteral("half-finished edit\n")));

        // Pushed from a subfolder: the predicate gets that folder, not the repository root.
        const QString subDir = QDir(fx.localDir).filePath(QStringLiteral("sub"));
        QVERIFY(QDir().mkpath(subDir));

        const QStringList headArgs{QStringLiteral("rev-parse"), QStringLiteral("HEAD")};
        const QStringList statusArgs{QStringLiteral("status"), QStringLiteral("--porcelain")};
        const QString headBefore = runGitSync(fx.localDir, headArgs).out;
        const QString statusBefore = runGitSync(fx.localDir, statusArgs).out;
        const QString remoteBefore = runGitSync(fx.bareDir, {QStringLiteral("rev-parse"), QStringLiteral("refs/heads/main")}).out;

        QStringList asked;
        GitActions actions(nullptr, nullptr);
        actions.setCanModifyTree([&](const QString &cwd) {
            asked << cwd;
            return false;
        });
        QSignalSpy finished(&actions, &GitActions::finished);
        actions.push(subDir);
        QVERIFY(finished.wait(15000));

        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.at(0).at(0).toBool(), false);
        QCOMPARE(finished.at(0).at(1).toString(),
                 QStringLiteral("Remote has newer commits; push again when the agent finishes."));
        QCOMPARE(asked, QStringList{QDir::cleanPath(subDir)});
        QVERIFY(!actions.modifiesTree());
        QCOMPARE(runGitSync(fx.localDir, headArgs).out, headBefore);
        QCOMPARE(runGitSync(fx.localDir, statusArgs).out, statusBefore);
        QCOMPARE(readText(QDir(fx.localDir).filePath(QStringLiteral("README.md"))), QStringLiteral("half-finished edit\n"));
        QVERIFY(!QFileInfo::exists(QDir(fx.localDir).filePath(QStringLiteral("remote.txt"))));
        QCOMPARE(runGitSync(fx.bareDir, {QStringLiteral("rev-parse"), QStringLiteral("refs/heads/main")}).out, remoteBefore);
    }

    void rejectedPushPullsWhenAllowedAndReportsModifyingTree() {
        RepoFixture fx;
        QVERIFY(fx.init());
        QVERIFY(fx.initPeer());

        QVERIFY(writeText(QDir(fx.peerDir).filePath(QStringLiteral("README.md")), QStringLiteral("remote version\n")));
        QVERIFY(runGitSync(fx.peerDir, {QStringLiteral("add"), QStringLiteral("-A")}).ok);
        QVERIFY(runGitSync(fx.peerDir, {QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("Remote edit")}).ok);
        QVERIFY(runGitSync(fx.peerDir, {QStringLiteral("push")}).ok);

        QVERIFY(writeText(QDir(fx.localDir).filePath(QStringLiteral("README.md")), QStringLiteral("local version\n")));
        QVERIFY(runGitSync(fx.localDir, {QStringLiteral("add"), QStringLiteral("-A")}).ok);
        QVERIFY(runGitSync(fx.localDir, {QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("Local edit")}).ok);

        GitActions *self = nullptr;
        bool whileResolving = false;
        GitActions actions(
            nullptr,
            [&](const QString &cwd, const QStringList &, std::function<void(bool, const QString &)> done) {
                whileResolving = self->modifiesTree();
                QVERIFY(writeText(QDir(cwd).filePath(QStringLiteral("README.md")), QStringLiteral("merged version\n")));
                done(true, QString());
            });
        self = &actions;

        int asked = 0;
        actions.setCanModifyTree([&](const QString &) {
            ++asked;
            return true;
        });
        bool whilePulling = false;
        connect(&actions, &GitActions::progress, this, [&](const QString &text) {
            if (text.startsWith(QStringLiteral("Pulling remote changes"))) whilePulling = actions.modifiesTree();
        });

        QSignalSpy finished(&actions, &GitActions::finished);
        actions.push(fx.localDir);
        QVERIFY(!actions.modifiesTree()); // a plain push until it is rejected
        QVERIFY(finished.wait(15000));

        QVERIFY2(finished.at(0).at(0).toBool(), qPrintable(finished.at(0).at(1).toString()));
        QCOMPARE(asked, 1);
        QVERIFY(whilePulling);
        QVERIFY(whileResolving);
        QVERIFY(!actions.modifiesTree());
        const CmdResult remoteContent = runGitSync(fx.bareDir, {QStringLiteral("show"), QStringLiteral("main:README.md")});
        QCOMPARE(remoteContent.out, QStringLiteral("merged version\n"));
    }

    void modifiesTreeOnlyForPullNotForCommitOrPlainPush() {
        RepoFixture fx;
        QVERIFY(fx.init());
        QVERIFY(writeText(QDir(fx.localDir).filePath(QStringLiteral("plain.txt")), QStringLiteral("plain\n")));

        GitActions actions(
            [](const QString &, const QString &, const QString &, std::function<void(const QString &)> done) {
                done(QStringLiteral("Add plain file"));
            },
            nullptr);
        int seen = 0;
        bool modified = false;
        connect(&actions, &GitActions::progress, this, [&] {
            ++seen;
            modified = modified || actions.modifiesTree();
        });
        QSignalSpy finished(&actions, &GitActions::finished);

        actions.commit(fx.localDir);
        QVERIFY(!actions.modifiesTree());
        QVERIFY(finished.wait(15000));
        actions.push(fx.localDir);
        QVERIFY(!actions.modifiesTree());
        QVERIFY(finished.wait(15000));
        QVERIFY(finished.at(0).at(0).toBool());
        QVERIFY(finished.at(1).at(0).toBool());
        QVERIFY(seen > 0);
        QVERIFY(!modified);

        actions.pull(fx.localDir);
        QVERIFY(actions.modifiesTree());
        QVERIFY(finished.wait(15000));
        QVERIFY(!actions.modifiesTree());
    }

    void remoteHookRejectionIsReportedWithoutPulling() {
#ifdef Q_OS_WIN
        QSKIP("POSIX shell hook");
#endif
        RepoFixture fx;
        QVERIFY(fx.init());

        const QString hookPath = QDir(fx.bareDir).filePath(QStringLiteral("hooks/pre-receive"));
        QVERIFY(QDir().mkpath(QFileInfo(hookPath).absolutePath()));
        QVERIFY(writeText(hookPath, QStringLiteral("#!/bin/sh\necho 'protected branch main: direct push denied' >&2\nexit 1\n")));
        QVERIFY(QFile::setPermissions(hookPath, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));

        QVERIFY(writeText(QDir(fx.localDir).filePath(QStringLiteral("blocked.txt")), QStringLiteral("nope\n")));
        QVERIFY(runGitSync(fx.localDir, {QStringLiteral("add"), QStringLiteral("-A")}).ok);
        QVERIFY(runGitSync(fx.localDir, {QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("Blocked commit")}).ok);

        GitActions actions(nullptr, nullptr);
        QSignalSpy finished(&actions, &GitActions::finished);
        actions.push(fx.localDir);
        QVERIFY(finished.wait(15000));

        QCOMPARE(finished.at(0).at(0).toBool(), false);
        const QString msg = finished.at(0).at(1).toString();
        QVERIFY2(msg.contains(QStringLiteral("protected branch main")), qPrintable(msg));
    }
};

QTEST_MAIN(GitActionsTest)
#include "gitactions_test.moc"
