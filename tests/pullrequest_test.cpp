#include <QTest>

#include "cli/PullRequest.h"

using namespace PullRequest;

class PullRequestTest : public QObject {
    Q_OBJECT
private slots:
    void remotes() {
        const Remote ssh = parseRemote("git@github.com:Acme/app.git");
        QVERIFY(ssh.host == Host::GitHub);
        QCOMPARE(ssh.web, "https://github.com/Acme/app");
        QCOMPARE(parseRemote("https://x:secret@gitlab.com/group/sub/app.git").web, "https://gitlab.com/group/sub/app");
        QCOMPARE(parseRemote("git@github.com-work:Acme/app").web, "https://github.com/Acme/app");
        QVERIFY(parseRemote("ssh://git@bitbucket.org/team/app.git").host == Host::Bitbucket);
        QCOMPARE(pageOf(parseRemote("git@ssh.dev.azure.com:v3/org/proj/app"), 7),
                 "https://dev.azure.com/org/proj/_git/app/pullrequest/7");
        QVERIFY(parseRemote("https://org.visualstudio.com/proj/_git/app").host == Host::Azure);
        QVERIFY(parseRemote("/srv/git/app.git").host == Host::None);
        QVERIFY(parseRemote("git@example.com:a/b").host == Host::None);
    }

    void numbers() {
        const Remote r = parseRemote("git@github.com:Acme/app.git");
        QCOMPARE(numberIn("PR 2877 Suggestion", r), 2877);
        QCOMPARE(numberIn("look at pull request #12", r), 12);
        QCOMPARE(numberIn("https://github.com/Acme/app/pull/34/files", r), 34);
        QCOMPARE(numberIn("https://github.com/other/thing/pull/34", r), 0);
        QCOMPARE(numberIn("fix #12 and the pr2 branch name PRINT 9", r), 0);
    }

    void checksOfBothKinds() {
        const auto o = QJsonDocument::fromJson(R"({"number":1,"title":"T","state":"OPEN","statusCheckRollup":[
            {"name":"build","status":"COMPLETED","conclusion":"SUCCESS"},
            {"context":"Sonar","state":"FAILURE"},{"name":"e2e","status":"IN_PROGRESS","conclusion":""}]})").object();
        const Facts f = fromGitHub(o);
        QCOMPARE(f.failed, QStringList{"Sonar"});
        QCOMPARE(f.passed, 1);
        QCOMPARE(f.running, 1);
        QVERIFY(shown(f, Host::GitHub).value("line").toString().contains("1 check failed: Sonar"));
    }

    void otherHosts() {
        const auto json = [](const char *s) { return QJsonDocument::fromJson(s).object(); };
        QCOMPARE(fromGitLab(json(R"({"iid":3,"state":"opened","draft":true,"head_pipeline":{"status":"failed"}})")).state, "Draft");
        const Remote azure = parseRemote("https://dev.azure.com/o/p/_git/r");
        QCOMPARE(fromAzure(json(R"({"pullRequestId":4,"status":"completed","reviewers":[{"vote":-5}]})"), azure).review,
                 "Changes requested");
        QCOMPARE(fromBitbucket(json(R"({"id":5,"state":"MERGED","participants":[{"approved":true}]})")).review, "Approved");
    }
};

QTEST_GUILESS_MAIN(PullRequestTest)
#include "pullrequest_test.moc"
