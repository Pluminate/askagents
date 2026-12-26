#include "TaskPlan.h"

#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>

namespace AiAgent {

namespace {

using Kind = PlanStep::Kind;
using State = PlanStep::State;

QRegularExpression words(const char *pattern) {
    return QRegularExpression(QString::fromUtf8(pattern), QRegularExpression::CaseInsensitiveOption);
}

// What a request opens with before it gets to the point.
QString withoutPoliteness(QString text) {
    static const auto lead = words(R"(^(?:ok|okay|now|so|hey|hi|please|pls|cool|great|and|also|just|let's|lets|i want (?:you )?to|i'd like (?:you )?to|i need (?:you )?to|(?:can|could|would|will) (?:you|we)(?: also| please)*)[\s,]+)");
    for (text = text.trimmed(); text.contains(lead);) text.remove(lead);
    return text;
}

// Commits and pushes are only made when told to in so many words: "commit it", "and push", "open a PR". The words
// alone are not enough ("the commit button", "push is broken"), and in doubt there is no commit.
struct GitAsk {
    bool commit = false;
    bool push = false;
};

const QString &gitCommand(bool push) {
    static const auto make = [](const QString &verb) {
        const QString object = QStringLiteral(
            R"((?:it|them|this|that|these|those|all|everything|(?:all )?(?:of )?(?:the |my |our |your |these |those )?(?:current |uncommitted |local |new |latest )?(?:changes|work|code|fix|fixes|files|results?|branch|commits?)))");
        const QString to = QStringLiteral(R"((?: (?:to|on) (?:the |my )?[\w./-]+(?: (?:branch|remote|repo|repository)|(?<=origin|upstream) (?!and\b|then\b|or\b|but\b)[\w./-]+)?)?)");
        const QString over = QStringLiteral(R"((?=\s*(?:$|[.,;!\n]|(?:and|&|but|or)\s+(?!(?:then\s+)?(?:commit|push)\b)|then\b|anyway\b|now\b|again\b|please\b|with (?:a |the |this )?message\b)))");
        const QString more = QStringLiteral(R"((?=\s*(?:in|as|with|using|for|too|also)\b))");
        return QStringLiteral("(?:git )?%1(?:(?: %2)%3(?:%4|%5)|%3%4)").arg(verb, object, to, over, more);
    };
    static const QString pushAlone = make(QStringLiteral("push"));
    static const QString request = QStringLiteral(
        R"((?:open|create|make|raise|submit) (?:a |an |the )?(?:new |draft )?(?:pr|pull request)(?=\s*(?:$|[.,;!\n]|(?:and|then|for|to|with|against|now|please)\b)))");
    static const QString pushed = QStringLiteral("(?:%1|%2)").arg(pushAlone, request);
    // "commit and push it", but not "commit and push buttons"
    static const QString committed = QStringLiteral("(?:%1|(?:git )?commit(?: (?:it|them|this|that|all|everything|(?:the |my )?(?:current )?changes))?,? (?:and|&|then|and then) (?=%2))")
                                         .arg(make(QStringLiteral("commit")), pushed);
    return push ? pushed : committed;
}

bool isGit(const QString &clause) {
    static const QRegularExpression git(QStringLiteral("^(?:%1|%2)").arg(gitCommand(false), gitCommand(true)), QRegularExpression::CaseInsensitiveOption);
    return clause.contains(git);
}

GitAsk gitAsk(const QString &request) {
    const QString text = withoutPoliteness(request);
    static const QString start = QStringLiteral(R"((?:^|[.;!\n]\s*(?:\d+[.)]\s*|[-*•]\s*)?|\b(?:and|then|finally|afterwards|after that)\b[\s,:]*|&\s*|,\s*(?=(?:then|just|please|finally)\b))(?:(?:please|just|also|then|finally)\s+)*)");
    const auto find = [&text](bool push) {
        static const QRegularExpression commits(start + QStringLiteral("(?<what>%1)").arg(gitCommand(false)), QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression pushes(start + QStringLiteral("(?<what>%1)").arg(gitCommand(true)), QRegularExpression::CaseInsensitiveOption);
        static const auto noCommit = words(R"(\b(?:don'?t|do not|never|without|not|no need to)\s+(?:\w+\s+){0,3}commit)");
        static const auto noPush = words(R"(\b(?:don'?t|do not|never|without|not|no need to)\s+(?:\w+\s+){0,3}push)");
        const auto m = (push ? pushes : commits).match(text);
        return m.hasMatch() && !text.contains(push ? noPush : noCommit) ? m : QRegularExpressionMatch();
    };
    // "buttons for pull and commit": in such company a bare word may be a name.
    static const auto names = words(R"(\b(?:buttons?|menus?|dialogs?|panels?|actions?|toolbars?|shortcuts?|features?|support|screens?|icons?|commands?|labels?|tabs?|views?|pull|fetch|stash|rebase)\b)");
    static const auto bare = words(R"(^(?:git )?(?:commit|push)$)");
    static const auto things = words(R"(^(?:git )?push (?:it|them|this|that|these|those|all|everything|.*\b(?:changes|work|code|fix|fixes|files|results?))\b)");
    const auto certain = [&](const QRegularExpressionMatch &m) {
        return m.hasMatch() && !(m.capturedStart(QStringLiteral("what")) > 0 && m.captured(QStringLiteral("what")).trimmed().contains(bare)
                                 && text.contains(names));
    };
    const auto commit = find(false), push = find(true);
    GitAsk ask;
    ask.commit = certain(commit);
    ask.push = certain(push);
    // Pushing changes, or after a piece of work, takes a commit; a push on its own does not.
    static const auto noCommit = words(R"(\b(?:don'?t|do not|never|without|not)\s+(?:\w+\s+){0,3}commit)");
    if (ask.push && !text.contains(noCommit) && (push.capturedStart(QStringLiteral("what")) > 0 || push.captured(QStringLiteral("what")).contains(things))) {
        ask.commit = true;
    }
    return ask;
}

bool isQuestion(const QString &text) {
    static const auto question = words(R"(^(?:what|why|how|where|when|who|which|explain|describe|tell me|show me|is|are|does|do (?:you|we|i|they|the|these|those)|did|should|if|when)\b)");
    return text.contains(question) || text.trimmed().endsWith(QLatin1Char('?'));
}

constexpr const char *kActions =
    "add|adjust|build|change|clean|commit|convert|create|debug|delete|deploy|design|do|document|extract|find|fix|format|generate|"
    "implement|improve|install|integrate|investigate|look|make|merge|migrate|move|open|optimi[sz]e|polish|push|refactor|redesign|"
    "remove|rename|replace|review|rewrite|run|setup|set up|simplify|split|support|test|translate|update|upgrade|verify|check|wire|write";

bool startsWithAction(const QString &clause) {
    static const auto action = words(QByteArray(QByteArray("^(?:") + kActions + ")\\b").constData());
    return clause.contains(action) || isGit(clause);
}

bool changesFiles(const QString &clause) {
    static const auto reading = words(R"(^(?:review|check|look|find|investigate|verify)\b)");
    static const auto writing = words(R"(\b(?:fix|add|change|update|write|create|remove|delete|refactor|rename|improve|implement|correct|apply|run|build|test)\b)");
    return !clause.contains(reading) || clause.contains(writing);
}

bool isChangeReview(const QString &clause) {
    static const auto review = words(R"(^(?:review|check|look (?:at|over)|go over)\b(?:$|.*\b(?:changes?|diff|modifications?|it|them|everything|all|work|code)\b))");
    return clause.contains(review) && !changesFiles(clause);
}

QString titled(QString text) {
    text = text.simplified();
    while (text.endsWith(QLatin1Char('.')) || text.endsWith(QLatin1Char(','))) text.chop(1);
    if (!text.isEmpty()) text[0] = text[0].toUpper();
    return text.size() > 80 ? text.left(79) + QStringLiteral("…") : text;
}

PlanStep gitStep(const QString &request, int index) {
    PlanStep step;
    const bool commit = TaskPlan::asksToCommit(request), push = TaskPlan::asksToPush(request);
    step.title = commit && push ? QStringLiteral("Commit and push") : push ? QStringLiteral("Push") : QStringLiteral("Commit");
    step.detail = step.title;
    step.kind = Kind::Git;
    step.simple = true;
    for (int i = 0; i < index; ++i) step.after << i;
    return step;
}

QString normalPath(QString path) {
    path = QDir::cleanPath(path.trimmed());
    return path == QLatin1String(".") ? QString() : path;
}

} // namespace

bool TaskPlan::asksToCommit(const QString &request) { return gitAsk(request).commit; }
bool TaskPlan::asksToPush(const QString &request) { return gitAsk(request).push; }

bool TaskPlan::mentionsCommitting(const QString &request) {
    static const auto word = words(R"(\b(?:commit|push)\b)");
    static const auto refused = words(R"(\b(?:don'?t|do not|never|without|not)\s+(?:\w+\s+){0,3}(?:commit|push))");
    return request.contains(word) && !request.contains(refused);
}

bool TaskPlan::sequential() const {
    for (int i = 1; i < steps.size(); ++i) {
        if (!steps[i].after.contains(i - 1)) return false;
    }
    return true;
}

bool TaskPlan::canRunTogether(const PlanStep &a, const PlanStep &b) {
    const auto alone = [](const PlanStep &s) { return s.kind == Kind::Git || s.kind == Kind::Review; };
    if (alone(a) || alone(b)) return false;
    if (a.kind == Kind::Look && b.kind == Kind::Look) return true;
    if (a.files.isEmpty() || b.files.isEmpty()) return false;
    for (const QString &x : a.files) {
        for (const QString &y : b.files) {
            // A folder covers what is in it. Case is ignored, as macOS does.
            if (x.compare(y, Qt::CaseInsensitive) == 0 || x.startsWith(y + QLatin1Char('/'), Qt::CaseInsensitive)
                || y.startsWith(x + QLatin1Char('/'), Qt::CaseInsensitive)) {
                return false;
            }
        }
    }
    return true;
}

QList<int> TaskPlan::ready() const {
    QList<int> busy, found;
    for (int i = 0; i < steps.size(); ++i) {
        if (steps[i].state == State::Running) busy << i;
    }
    for (int i = 0; i < steps.size() && busy.size() < kMaxTogether; ++i) {
        if (steps[i].state != State::Waiting) continue;
        const bool due = std::all_of(steps[i].after.begin(), steps[i].after.end(),
                                     [this](int needed) { return steps[needed].state == State::Done; });
        const bool fits = std::all_of(busy.begin(), busy.end(), [this, i](int other) { return canRunTogether(steps[i], steps[other]); });
        if (!due || !fits) continue;
        busy << i;
        found << i;
    }
    return found;
}

void TaskPlan::holdBlocked() {
    for (bool changed = true; changed;) {
        changed = false;
        for (PlanStep &step : steps) {
            if (step.state != State::Waiting) continue;
            for (int needed : std::as_const(step.after)) {
                const State state = steps.at(needed).state;
                if (state != State::Failed && state != State::Held) continue;
                step.state = State::Held;
                step.note = QStringLiteral("not run: step %1 %2").arg(needed + 1)
                                .arg(state == State::Failed ? QStringLiteral("failed") : QStringLiteral("was held"));
                changed = true;
                break;
            }
        }
    }
}

int TaskPlan::count(State state) const {
    return int(std::count_if(steps.begin(), steps.end(), [state](const PlanStep &s) { return s.state == state; }));
}

QJsonArray TaskPlan::toJson() const {
    static const char *states[] = {"waiting", "running", "done", "failed", "held"};
    static const char *kinds[] = {"look", "edit", "review", "git"};
    QJsonArray all;
    for (const PlanStep &s : steps) {
        QJsonArray after;
        for (int i : s.after) after << i + 1;
        all << QJsonObject{{"title", s.title}, {"kind", kinds[int(s.kind)]}, {"state", states[int(s.state)]}, {"after", after},
                           {"files", QJsonArray::fromStringList(s.files)}, {"simple", s.simple},
                           {"provider", s.provider ? cliId(*s.provider) : QString()}, {"model", s.model}, {"note", s.note},
                           {"ms", s.endedMs > s.startedMs ? double(s.endedMs - s.startedMs) : 0.0}};
    }
    return all;
}

std::optional<TaskPlan> TaskPlan::fromWords(const QString &request) {
    const QString text = withoutPoliteness(request);
    if (text.isEmpty() || text.size() > 300 || text.contains(QLatin1Char('\n')) || isQuestion(text)) return std::nullopt;

    // "a, then b", and a commit tacked on with "and".
    static const auto then = words(R"([\s,;.]*\b(?:and then|then|after that|afterwards|and finally|finally)\b[\s,:]*)");
    static const QRegularExpression tail(QStringLiteral("[\\s,;.]+(?:and |& )(?=%1|%2)").arg(gitCommand(false), gitCommand(true)),
                                         QRegularExpression::CaseInsensitiveOption);
    QStringList clauses;
    for (const QString &part : text.split(then, Qt::SkipEmptyParts)) {
        if (isGit(part)) clauses << part.trimmed();
        else for (const QString &piece : part.split(tail, Qt::SkipEmptyParts)) clauses << withoutPoliteness(piece);
    }

    TaskPlan plan;
    for (const QString &clause : std::as_const(clauses)) {
        if (!startsWithAction(clause) || (!isGit(clause) && worthPlanning(clause))) return std::nullopt;
        if (isGit(clause)) {
            // "commit then push" is one thing to do.
            if (!plan.steps.isEmpty() && plan.steps.last().kind == Kind::Git) continue;
            if (!asksToCommit(request) && !asksToPush(request)) return std::nullopt;
            plan.steps << gitStep(request, int(plan.steps.size()));
            continue;
        }
        PlanStep step;
        step.title = titled(clause);
        step.detail = clause;
        step.kind = isChangeReview(clause) ? Kind::Review : changesFiles(clause) ? Kind::Edit : Kind::Look;
        for (int i = 0; i < plan.steps.size(); ++i) step.after << i;
        plan.steps << step;
    }
    if (plan.steps.isEmpty() || plan.steps.size() > kMaxSteps) return std::nullopt;
    if (plan.steps.size() == 1 && plan.steps.first().kind != Kind::Git) return std::nullopt;
    return plan;
}

bool TaskPlan::worthPlanning(const QString &request) {
    const QString text = withoutPoliteness(request);
    static const auto resume = words(R"(^(?:continue|go on|proceed|try again|retry|yes|no|thanks)\b)");
    static const auto action = words(QByteArray(QByteArray("\\b(?:") + kActions + ")\\b").constData());
    if (isQuestion(text) || text.contains(resume) || !text.contains(action)) return false;

    static const auto item = QRegularExpression(QStringLiteral(R"(^\s*(?:[-*•]|\d+[.)])\s+\S)"), QRegularExpression::MultilineOption);
    static const auto sequence = words(R"(\b(?:then|after that|afterwards|finally)\b)");
    static const auto another = words(QByteArray(QByteArray("(?:\\band|,|;|\\.)\\s+(?:also\\s+)?(?:") + kActions + ")\\b").constData());
    static const auto broad = words(R"(\b(?:from scratch|end[- ]to[- ]end|across the (?:app|project|codebase)|whole (?:app|project)|entire (?:app|project)|redesign|migrat\w+|architect\w*)\b)");
    const auto matches = [&text](const QRegularExpression &re) {
        int n = 0;
        for (auto it = re.globalMatch(text); it.hasNext(); it.next()) ++n;
        return n;
    };
    return matches(item) >= 2 || text.contains(sequence) || text.contains(broad) || matches(another) >= 2
        || (text.count(QLatin1Char(',')) >= 2 && text.size() > 60) || text.size() > 500;
}

QString TaskPlan::planningPrompt(const QString &request) {
    return QStringLiteral(
        "Plan the work below for a team of coding agents. Do not do it, and do not change any file. Look at the project as far as "
        "you need to name the right files, then answer with a JSON object only:\n"
        "{\"steps\":[{\"title\":\"Build the alarm scheduler\",\"detail\":\"what to do, with the names, paths and interfaces the others rely on\","
        "\"after\":[1],\"files\":[\"src/alarm.cpp\"],\"kind\":\"edit\",\"simple\":false}]}\n\n"
        "- 2 to %1 steps, each a meaningful piece of the result with a title of 3 to 8 words. If it is really one piece of work, "
        "answer with one step.\n"
        "- after: the numbers (from 1) of the steps that must be finished first. Leave out what is not needed: steps that do not "
        "depend on each other run at the same time.\n"
        "- files: every file the step creates or changes, relative to the project. Steps that share a file cannot run at the same "
        "time, so divide the work by file, and put shared foundations first and the wiring last.\n"
        "- kind: \"look\" only reads, \"edit\" changes files, \"check\" builds or runs tests, \"git\" commits or pushes. "
        "Add a git step only if the request asks for it.\n"
        "- simple: true if a small, cheap model can do it reliably (commits, renames, text and config changes).\n\n"
        "The request:\n%2")
        .arg(kMaxSteps).arg(request);
}

std::optional<TaskPlan> TaskPlan::fromAnswer(const QString &answer, const QString &request) {
    const qsizetype from = answer.indexOf(QLatin1Char('{')), to = answer.lastIndexOf(QLatin1Char('}'));
    if (from < 0 || to < from) return std::nullopt;
    const QJsonArray given = QJsonDocument::fromJson(answer.mid(from, to - from + 1).toUtf8()).object().value(QStringLiteral("steps")).toArray();
    if (given.size() < 2 || given.size() > kMaxSteps) return std::nullopt;

    const bool git = asksToCommit(request) || asksToPush(request);
    QList<PlanStep> steps;
    QList<bool> dropped;
    for (const QJsonValue &value : given) {
        const QJsonObject o = value.toObject();
        PlanStep step;
        step.title = titled(o.value(QStringLiteral("title")).toString());
        step.detail = o.value(QStringLiteral("detail")).toString().trimmed();
        if (step.title.isEmpty()) return std::nullopt;
        if (step.detail.isEmpty()) step.detail = step.title;
        const QString kind = o.value(QStringLiteral("kind")).toString().toLower();
        step.kind = kind == QLatin1String("git") ? Kind::Git : kind == QLatin1String("look") ? Kind::Look : Kind::Edit;
        step.simple = o.value(QStringLiteral("simple")).toBool();
        if (kind != QLatin1String("check")) {
            for (const QJsonValue &file : o.value(QStringLiteral("files")).toArray()) {
                const QString path = normalPath(file.toString());
                // Outside the project or unclear: then nothing is known about what it touches.
                if (path.isEmpty() || path.startsWith(QLatin1String("..")) || QDir::isAbsolutePath(path) || path.contains(QLatin1Char('*'))) {
                    step.files.clear();
                    break;
                }
                step.files << path;
            }
        }
        for (const QJsonValue &needed : o.value(QStringLiteral("after")).toArray()) {
            const int index = needed.toVariant().toInt() - 1;
            if (index < 0 || index >= given.size() || index == steps.size()) return std::nullopt;
            if (!step.after.contains(index)) step.after << index;
        }
        dropped << (step.kind == Kind::Git); // put back at the end, in the words of the request
        steps << step;
    }

    // In an order where everything comes after what it needs; what is left over needs itself.
    TaskPlan plan;
    QList<int> place(steps.size(), -1);
    for (bool moved = true; moved;) {
        moved = false;
        for (int i = 0; i < steps.size(); ++i) {
            if (place[i] >= 0 || dropped[i]) continue;
            QSet<int> needs;
            bool due = true;
            QList<int> open = steps[i].after;
            QSet<int> seen;
            while (!open.isEmpty()) {
                const int n = open.takeLast();
                if (seen.contains(n)) continue;
                seen << n;
                if (dropped[n]) open << steps[n].after; // stand in for a dropped step
                else if (place[n] < 0) due = false;
                else needs << place[n];
            }
            if (!due) continue;
            place[i] = int(plan.steps.size());
            PlanStep step = steps[i];
            step.after = needs.values();
            std::sort(step.after.begin(), step.after.end());
            plan.steps << step;
            moved = true;
            break; // from the top, to keep the planner's own order
        }
    }
    if (plan.steps.size() + dropped.count(true) != steps.size() || plan.steps.isEmpty()) return std::nullopt;
    if (git) plan.steps << gitStep(request, int(plan.steps.size()));
    if (plan.steps.size() < 2) return std::nullopt;
    return plan;
}

} // namespace AiAgent
