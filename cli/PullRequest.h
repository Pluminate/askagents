// The pull request a session is about, for the chat CoderTerm draws. The host is told by the folder's git
// remote and asked through its own command line: gh for GitHub, glab for GitLab, az for Azure DevOps.
// Without that tool nothing is shown. Bitbucket has none, so it is read over its API when
// PL_BITBUCKET_TOKEN is set (with PL_BITBUCKET_EMAIL for an account's API token). Everything is asked
// without blocking, when something has happened and every few minutes besides.
#pragma once

#include <QDateTime>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QObject>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QStringList>
#include <QTimer>
#include <QUrl>
#include <functional>
#include <memory>

namespace PullRequest {

enum class Host { None, GitHub, GitLab, Bitbucket, Azure };

struct Remote {
    Host host = Host::None;
    QString web; // the repository's page, without any user or token the remote carried
    QString path; // owner/repo
};

inline Remote parseRemote(const QString &url) {
    QString host, path;
    static const QRegularExpression scp(QStringLiteral("^(?:[^@/]+@)?([^/:]+):(?!//)(.+)$"));
    if (url.contains(QLatin1String("://"))) {
        const QUrl u(url);
        host = u.host();
        path = u.path(QUrl::FullyDecoded);
    } else if (const auto m = scp.match(url); m.hasMatch()) {
        host = m.captured(1);
        path = m.captured(2);
    }
    while (path.startsWith(QLatin1Char('/'))) path.remove(0, 1);
    while (path.endsWith(QLatin1Char('/'))) path.chop(1);
    if (path.endsWith(QLatin1String(".git"))) path.chop(4);
    host = host.toLower();
    if (host.isEmpty() || !path.contains(QLatin1Char('/'))) return {};

    if (host.endsWith(QLatin1String("dev.azure.com")) || host.endsWith(QLatin1String(".visualstudio.com"))) {
        QStringList parts = path.split(QLatin1Char('/'));
        if (host.startsWith(QLatin1String("ssh.")) || host.startsWith(QLatin1String("vs-ssh."))) { // v3/org/project/repo
            if (parts.size() != 4) return {};
            host = QStringLiteral("dev.azure.com");
            parts = {parts[1], parts[2], QStringLiteral("_git"), parts[3]};
        }
        return {Host::Azure, QUrl(QStringLiteral("https://") + host + QLatin1Char('/') + parts.join(QLatin1Char('/'))).toString(QUrl::FullyEncoded),
                parts.join(QLatin1Char('/'))};
    }
    Host kind = host.contains(QLatin1String("github")) ? Host::GitHub
        : host.contains(QLatin1String("gitlab")) ? Host::GitLab
        : host.contains(QLatin1String("bitbucket")) ? Host::Bitbucket : Host::None;
    // An SSH alias, such as github.com-work, is still that site.
    for (const char *site : {"github.com", "gitlab.com", "bitbucket.org"}) {
        if (host.startsWith(QLatin1String(site))) host = QLatin1String(site);
    }
    if (kind == Host::Bitbucket && host != QLatin1String("bitbucket.org")) kind = Host::None; // only the cloud's API
    if (kind == Host::None) return {};
    return {kind, QStringLiteral("https://") + host + QLatin1Char('/') + path, path};
}

inline QString pageOf(const Remote &remote, int number) {
    const char *part = remote.host == Host::GitHub ? "/pull/"
        : remote.host == Host::GitLab ? "/-/merge_requests/"
        : remote.host == Host::Bitbucket ? "/pull-requests/" : "/pullrequest/";
    return remote.web + QLatin1String(part) + QString::number(number);
}

// The number a text names: this repository's own link, or "PR 2877". A bare "#12" may be anything.
inline int numberIn(const QString &text, const Remote &remote) {
    static const QRegularExpression link(QStringLiteral("https?://\\S+?/(?:pull|pull-requests|merge_requests|pullrequest)/(\\d{1,7})\\b"));
    static const QRegularExpression words(QStringLiteral("\\b(?:PR|MR|pull request|merge request)(?:\\s+[#!]?|[#!])\\s*(\\d{1,7})\\b"),
                                          QRegularExpression::CaseInsensitiveOption);
    for (auto it = link.globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        if (remote.path.isEmpty() || m.captured(0).contains(remote.path, Qt::CaseInsensitive)) return m.captured(1).toInt();
    }
    QString rest = text;
    rest.remove(link); // another repository's link names no PR of this one
    const auto m = words.match(rest);
    return m.hasMatch() ? m.captured(1).toInt() : 0;
}

// What the chat shows: "number", "title", "line" under it, "detail" for a tooltip, "url", "bad", and
// "bots" and "humans", how many comments each have written (GitHub only; absent when there are none).
struct Facts {
    int number = 0;
    QString title, state, review, branch, base, author, url;
    QStringList failed;
    int passed = 0, running = 0, additions = -1, deletions = -1, files = -1;
    int bots = 0, humans = 0; // comments
};

inline QJsonObject shown(const Facts &f, Host host) {
    QStringList line;
    if (!f.state.isEmpty()) line << f.state;
    if (!f.failed.isEmpty()) {
        line << QStringLiteral("%1 %2 failed: %3").arg(f.failed.size()).arg(f.failed.size() == 1 ? "check" : "checks", f.failed.join(QStringLiteral(", ")));
    } else if (f.running) {
        line << QStringLiteral("checks running");
    } else if (f.passed) {
        line << QStringLiteral("checks passed");
    }
    if (!f.review.isEmpty()) line << f.review;
    if (f.additions >= 0) line << QStringLiteral("+%1 −%2").arg(f.additions).arg(f.deletions);
    if (f.files >= 0) line << QStringLiteral("%1 %2").arg(f.files).arg(f.files == 1 ? "file" : "files");

    QStringList detail{f.title};
    if (!f.branch.isEmpty()) detail << f.branch + QStringLiteral(" → ") + f.base;
    if (!f.author.isEmpty()) detail << QStringLiteral("by ") + f.author;
    for (const QString &name : f.failed) detail << QStringLiteral("Failed: ") + name;
    if (f.bots || f.humans) detail << QStringLiteral("Comments: %1 by bots, %2 by people").arg(f.bots).arg(f.humans);
    QJsonObject out{{"number", (host == Host::GitLab ? QStringLiteral("!") : QStringLiteral("#")) + QString::number(f.number)},
            {"title", f.title}, {"line", line.join(QStringLiteral("  ·  "))}, {"detail", detail.join(QLatin1Char('\n'))},
            {"url", f.url}, {"bad", !f.failed.isEmpty() || f.review == QLatin1String("Changes requested")}};
    if (f.bots || f.humans) {
        out.insert("bots", f.bots);
        out.insert("humans", f.humans);
    }
    return out;
}

// Comments on the conversation, on lines of the code, and written with a review. `gh pr view` leaves out
// the ones on lines, where most are.
inline const char *kComments =
    "query($owner:String!,$repo:String!,$number:Int!){repository(owner:$owner,name:$repo){pullRequest(number:$number){"
    "comments(last:100){nodes{author{__typename}}} reviews(last:100){nodes{body author{__typename}}} "
    "reviewThreads(last:100){nodes{comments(first:100){nodes{author{__typename}}}}}}}}";

inline void countComments(const QJsonObject &answer, Facts &f) {
    const QJsonObject pr = answer.value("data").toObject().value("repository").toObject().value("pullRequest").toObject();
    const auto count = [&f](const QJsonObject &comment) {
        ++(comment.value("author").toObject().value("__typename").toString() == QLatin1String("Bot") ? f.bots : f.humans);
    };
    const auto nodes = [](const QJsonObject &o, const char *name) { return o.value(name).toObject().value("nodes").toArray(); };
    for (const QJsonValue &v : nodes(pr, "comments")) count(v.toObject());
    for (const QJsonValue &v : nodes(pr, "reviews")) { // one with no words is only a verdict
        if (!v.toObject().value("body").toString().trimmed().isEmpty()) count(v.toObject());
    }
    for (const QJsonValue &thread : nodes(pr, "reviewThreads")) {
        for (const QJsonValue &v : nodes(thread.toObject(), "comments")) count(v.toObject());
    }
}

inline QString stateWord(const QString &raw, bool draft) {
    const QString s = raw.toLower();
    if (s == QLatin1String("merged") || s == QLatin1String("completed")) return QStringLiteral("Merged");
    if (s == QLatin1String("closed") || s == QLatin1String("declined") || s == QLatin1String("superseded")
        || s == QLatin1String("abandoned")) return QStringLiteral("Closed");
    return draft ? QStringLiteral("Draft") : QStringLiteral("Open");
}

inline Facts fromGitHub(const QJsonObject &o) {
    Facts f;
    f.number = o.value("number").toInt();
    f.title = o.value("title").toString();
    f.state = stateWord(o.value("state").toString(), o.value("isDraft").toBool());
    const QString review = o.value("reviewDecision").toString();
    f.review = review == "APPROVED" ? QStringLiteral("Approved")
        : review == "CHANGES_REQUESTED" ? QStringLiteral("Changes requested")
        : review == "REVIEW_REQUIRED" ? QStringLiteral("Review required") : QString();
    f.branch = o.value("headRefName").toString();
    f.base = o.value("baseRefName").toString();
    f.author = o.value("author").toObject().value("login").toString();
    f.url = o.value("url").toString();
    f.additions = o.value("additions").toInt(-1);
    f.deletions = o.value("deletions").toInt();
    f.files = o.value("changedFiles").toInt(-1);
    // Actions runs say status and conclusion; other services, such as Sonar, may say only a state.
    for (const QJsonValue &v : o.value("statusCheckRollup").toArray()) {
        const QJsonObject c = v.toObject();
        const QString name = c.value("name").toString(c.value("context").toString());
        const QString status = c.value("status").toString();
        const QString result = c.contains("state") ? c.value("state").toString() : c.value("conclusion").toString();
        if ((!status.isEmpty() && status != "COMPLETED") || result == "PENDING" || result == "EXPECTED") ++f.running;
        else if (result == "SUCCESS" || result == "NEUTRAL" || result == "SKIPPED") ++f.passed;
        else f.failed << name;
    }
    return f;
}

inline Facts fromGitLab(const QJsonObject &o) {
    Facts f;
    f.number = o.value("iid").toInt();
    f.title = o.value("title").toString();
    f.state = stateWord(o.value("state").toString(), o.value("draft").toBool());
    f.branch = o.value("source_branch").toString();
    f.base = o.value("target_branch").toString();
    f.author = o.value("author").toObject().value("name").toString();
    f.url = o.value("web_url").toString();
    if (bool ok = false; const int n = o.value("changes_count").toString().toInt(&ok)) f.files = ok ? n : -1;
    const QString pipeline = o.value("head_pipeline").toObject().value("status").toString();
    if (pipeline == "failed") f.failed << QStringLiteral("pipeline");
    else if (pipeline == "running" || pipeline == "pending") ++f.running;
    else if (pipeline == "success") ++f.passed;
    return f;
}

inline Facts fromAzure(const QJsonObject &o, const Remote &remote) {
    Facts f;
    f.number = o.value("pullRequestId").toInt();
    f.title = o.value("title").toString();
    f.state = stateWord(o.value("status").toString(), o.value("isDraft").toBool());
    f.branch = o.value("sourceRefName").toString().remove(QStringLiteral("refs/heads/"));
    f.base = o.value("targetRefName").toString().remove(QStringLiteral("refs/heads/"));
    f.author = o.value("createdBy").toObject().value("displayName").toString();
    f.url = pageOf(remote, f.number);
    int lowest = 0, highest = 0; // 10 approved, 5 with suggestions, -5 waiting for the author, -10 rejected
    for (const QJsonValue &v : o.value("reviewers").toArray()) {
        lowest = std::min(lowest, v.toObject().value("vote").toInt());
        highest = std::max(highest, v.toObject().value("vote").toInt());
    }
    f.review = lowest < 0 ? QStringLiteral("Changes requested") : highest > 0 ? QStringLiteral("Approved") : QString();
    return f;
}

inline Facts fromBitbucket(const QJsonObject &o) {
    Facts f;
    f.number = o.value("id").toInt();
    f.title = o.value("title").toString();
    f.state = stateWord(o.value("state").toString(), o.value("draft").toBool());
    f.branch = o.value("source").toObject().value("branch").toObject().value("name").toString();
    f.base = o.value("destination").toObject().value("branch").toObject().value("name").toString();
    f.author = o.value("author").toObject().value("display_name").toString();
    f.url = o.value("links").toObject().value("html").toObject().value("href").toString();
    for (const QJsonValue &v : o.value("participants").toArray()) {
        const QJsonObject p = v.toObject();
        if (p.value("state").toString() == "changes_requested") f.review = QStringLiteral("Changes requested");
        else if (p.value("approved").toBool() && f.review.isEmpty()) f.review = QStringLiteral("Approved");
    }
    return f;
}

// Keeps the pull request of one session at a time. `changed` is called when what to show does.
class Watcher : public QObject {
public:
    std::function<void()> changed;

    QJsonObject current() const { return m_cache.value(m_key).shown; }

    // Cheap to call as often as the header is sent: the host is asked again only after a minute, or a refresh.
    void look(const QString &folder, const QString &title, const QStringList &saidByUser) {
        QStringList texts{title};
        for (auto it = saidByUser.crbegin(); it != saidByUser.crend(); ++it) texts << *it;
        const QString key = folder + QLatin1Char('\n') + texts.join(QLatin1Char('\n'));
        const bool same = key == m_texts;
        if (!same) {
            m_texts = key;
            m_key = folder + QLatin1Char('\n') + QString::number(numberIn(texts.join(QLatin1Char('\n')), {}));
        }
        Entry &entry = m_cache[m_key];
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (entry.asking || (entry.asked && now - entry.asked < 60000)) return;
        entry.asked = now;
        entry.asking = true;
        const QString at = m_key;
        run(folder, "git", {"remote", "get-url", "origin"}, [this, at, folder, texts](bool ok, const QByteArray &out) {
            const Remote remote = ok ? parseRemote(QString::fromUtf8(out).trimmed()) : Remote{};
            if (remote.host == Host::None) return done(at, {});
            for (const QString &text : texts) {
                if (const int number = numberIn(text, remote)) return fetch(at, folder, remote, number, {});
            }
            run(folder, "git", {"branch", "--show-current"}, [this, at, folder, remote](bool ok, const QByteArray &out) {
                const QString branch = QString::fromUtf8(out).trimmed();
                if (!ok || branch.isEmpty() || branch == "main" || branch == "master") return done(at, {});
                fetch(at, folder, remote, 0, branch);
            });
        });
    }

    // Asked for by hand: the answer is told of even when nothing is different.
    void refreshNow() {
        refresh();
        m_wanted = true;
    }
    bool reading() const { return m_wanted; }

    // A run or a push may have changed it.
    void refresh() {
        for (Entry &entry : m_cache) entry.asked = 0;
    }

    void cancel() {
        changed = nullptr;
        for (QProcess *p : findChildren<QProcess *>()) {
            p->disconnect();
            p->kill();
            p->waitForFinished(1000);
        }
        m_net.reset();
    }

private:
    struct Entry {
        QJsonObject shown;
        qint64 asked = 0;
        bool asking = false;
    };
    using Then = std::function<void(bool, const QByteArray &)>;

    void done(const QString &key, const QJsonObject &pr) {
        Entry &entry = m_cache[key];
        entry.asking = false;
        const bool asked = key == m_key && std::exchange(m_wanted, false);
        const bool same = entry.shown == pr;
        entry.shown = pr;
        if (key == m_key && (asked || !same) && changed) changed();
    }

    // A tool that is there but cannot answer: the number, linked, and why. Nothing for a branch.
    void unread(const QString &key, const Remote &remote, int number, const QString &hint) {
        if (!number) return done(key, {});
        // What was read before is better than nothing, after a failure that may pass.
        if (Entry &entry = m_cache[key]; !entry.shown.isEmpty() && !entry.shown.value("unread").toBool()) {
            return done(key, entry.shown);
        }
        Facts f;
        f.number = number;
        f.url = pageOf(remote, number);
        QJsonObject pr = shown(f, remote.host);
        pr.insert("title", QStringLiteral("Pull request"));
        pr.insert("line", hint);
        pr.insert("detail", hint);
        pr.insert("unread", true);
        done(key, pr);
    }

    void show(const QString &key, const Remote &remote, int number, const Facts &f) {
        if (!f.number || (!number && f.state != "Open" && f.state != "Draft")) return done(key, {});
        done(key, shown(f, remote.host));
    }

    void run(const QString &folder, const QString &program, const QStringList &args, Then then) {
        const QString path = QStandardPaths::findExecutable(program);
        if (path.isEmpty()) return then(false, {});
        auto *p = new QProcess(this);
        p->setWorkingDirectory(folder);
        p->setStandardInputFile(QProcess::nullDevice());
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("GH_PROMPT_DISABLED"), QStringLiteral("1"));
        env.insert(QStringLiteral("GIT_TERMINAL_PROMPT"), QStringLiteral("0"));
        p->setProcessEnvironment(env);
        const auto once = std::make_shared<Then>(std::move(then));
        const auto end = [p, once](bool ok) {
            if (auto call = std::exchange(*once, nullptr)) call(ok, p->readAllStandardOutput());
            p->deleteLater();
        };
        connect(p, &QProcess::finished, this, [end](int code, QProcess::ExitStatus status) {
            end(status == QProcess::NormalExit && code == 0);
        });
        connect(p, &QProcess::errorOccurred, this, [end](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart) end(false);
        });
        QTimer::singleShot(20000, p, [p] { p->kill(); });
        p->start(path, args);
    }

    void fetch(const QString &key, const QString &folder, const Remote &remote, int number, const QString &branch) {
        const QString n = QString::number(number);
        if (remote.host == Host::Bitbucket) return fetchBitbucket(key, remote, number, branch);
        QString program;
        QStringList args;
        if (remote.host == Host::GitHub) {
            program = "gh";
            args = {"pr", "view"};
            if (number) args << n;
            args << "--json" << "number,title,state,isDraft,author,additions,deletions,changedFiles,statusCheckRollup,"
                                "reviewDecision,url,baseRefName,headRefName";
        } else if (remote.host == Host::GitLab) {
            program = "glab";
            args = {"mr", "view"};
            if (number) args << n;
            args << "--output" << "json";
        } else {
            program = "az";
            // az is a script on Windows: only a number or a plain branch name may reach it.
            static const QRegularExpression plain(QStringLiteral("^[A-Za-z0-9._/-]+$"));
            if (number) args = {"repos", "pr", "show", "--id", n, "--detect", "true", "--output", "json"};
            else if (plain.match(branch).hasMatch())
                args = {"repos", "pr", "list", "--source-branch", branch, "--status", "active", "--detect", "true", "--output", "json"};
            else return done(key, {});
        }
        if (QStandardPaths::findExecutable(program).isEmpty()) return done(key, {});
        const QString hint = QStringLiteral("Could not read it: check that %1 is signed in").arg(program);
        run(folder, program, args, [this, key, folder, remote, number, hint](bool ok, const QByteArray &out) {
            if (!ok) return unread(key, remote, number, hint);
            const QJsonDocument doc = QJsonDocument::fromJson(out);
            const QJsonObject o = doc.isArray() ? doc.array().first().toObject() : doc.object();
            if (remote.host != Host::GitHub) {
                return show(key, remote, number, remote.host == Host::GitLab ? fromGitLab(o) : fromAzure(o, remote));
            }
            Facts f = fromGitHub(o);
            if (!f.number) return show(key, remote, number, f);
            const QStringList ask{"api", "graphql", "--hostname", QUrl(remote.web).host(), "-f", QStringLiteral("query=") + kComments,
                                  "-f", "owner=" + remote.path.section('/', 0, 0), "-f", "repo=" + remote.path.section('/', 1),
                                  "-F", "number=" + QString::number(f.number)};
            run(folder, "gh", ask, [this, key, remote, number, f](bool ok, const QByteArray &out) mutable {
                if (ok) countComments(QJsonDocument::fromJson(out).object(), f); // without them it is still worth showing
                show(key, remote, number, f);
            });
        });
    }

    void get(const QUrl &url, std::function<void(bool, const QJsonObject &)> then) {
        if (!m_net) m_net = std::make_unique<QNetworkAccessManager>();
        QNetworkRequest request(url);
        request.setTransferTimeout(20000);
        // The token goes to Bitbucket's API and nowhere else, redirects included.
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::SameOriginRedirectPolicy);
        const QByteArray token = qgetenv("PL_BITBUCKET_TOKEN"), email = qgetenv("PL_BITBUCKET_EMAIL");
        if (url.host() == "api.bitbucket.org" && url.scheme() == "https") {
            request.setRawHeader("Authorization", email.isEmpty() ? "Bearer " + token : "Basic " + (email + ':' + token).toBase64());
        }
        QNetworkReply *reply = m_net->get(request);
        connect(reply, &QNetworkReply::finished, this, [reply, then = std::move(then)] {
            reply->deleteLater();
            then(reply->error() == QNetworkReply::NoError, QJsonDocument::fromJson(reply->readAll()).object());
        });
    }

    void fetchBitbucket(const QString &key, const Remote &remote, int number, const QString &branch) {
        if (qEnvironmentVariableIsEmpty("PL_BITBUCKET_TOKEN")) return done(key, {});
        const QString api = QStringLiteral("https://api.bitbucket.org/2.0/repositories/%1/pullrequests").arg(remote.path);
        const QString hint = QStringLiteral("Could not read it: check PL_BITBUCKET_TOKEN");
        auto withChecks = [this, key, remote, number](const QJsonObject &o) {
            Facts f = fromBitbucket(o);
            const QString statuses = o.value("links").toObject().value("statuses").toObject().value("href").toString();
            if (!statuses.startsWith(QLatin1String("https://api.bitbucket.org/"))) return show(key, remote, number, f);
            get(QUrl(statuses), [this, key, remote, number, f](bool, const QJsonObject &page) mutable {
                for (const QJsonValue &v : page.value("values").toArray()) {
                    const QString state = v.toObject().value("state").toString();
                    if (state == "SUCCESSFUL") ++f.passed;
                    else if (state == "INPROGRESS") ++f.running;
                    else f.failed << v.toObject().value("name").toString();
                }
                show(key, remote, number, f);
            });
        };
        const auto one = [this, key, remote, number, hint, api, withChecks](int id) {
            get(QUrl(api + QLatin1Char('/') + QString::number(id)), [this, key, remote, number, hint, withChecks](bool ok, const QJsonObject &o) {
                if (!ok) return unread(key, remote, number, hint);
                withChecks(o);
            });
        };
        if (number) return one(number);
        QString quoted = branch;
        quoted.replace('\\', QLatin1String("\\\\")).replace('"', QLatin1String("\\\""));
        QUrl list(api);
        list.setQuery(QStringLiteral("q=") + QString::fromLatin1(QUrl::toPercentEncoding(
                          QStringLiteral("source.branch.name=\"%1\" AND state=\"OPEN\"").arg(quoted))), QUrl::StrictMode);
        get(list, [this, key, one](bool ok, const QJsonObject &page) {
            const int id = page.value("values").toArray().first().toObject().value("id").toInt();
            if (!ok || !id) return done(key, {});
            one(id); // the list leaves out who approved
        });
    }

    QHash<QString, Entry> m_cache;
    QString m_key, m_texts;
    bool m_wanted = false;
    std::unique_ptr<QNetworkAccessManager> m_net;
};

} // namespace PullRequest
