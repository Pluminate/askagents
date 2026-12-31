#pragma once

// What a session has to browse beside its conversation: the files it changed and the media it shared.
// The drawn chat and the one CoderTerm draws both read it from here.

#include "harness/HarnessTypes.h"
#include "harness/Images.h"
#include "Term.h"
#include "ToolLine.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>

namespace SessionContent {

using namespace AiAgent;

struct Shared {
    QString path, by;
    qint64 at;
};

// Every file changed in a session, as its latest change left it, that change first.
inline QList<QJsonObject> changedFiles(const HarnessSession *s) {
    QList<QJsonObject> files;
    QSet<QString> seen;
    for (qsizetype i = s ? s->timeline.size() : 0; i-- > 0;) {
        if (s->timeline[i].kind != TimelineEventKind::ChangesDiff) continue;
        for (const QJsonValue &v : s->timeline[i].meta.value(QStringLiteral("files")).toArray()) {
            const QString path = v.toObject().value(QStringLiteral("path")).toString();
            if (!seen.contains(path)) files << v.toObject();
            seen.insert(path);
        }
    }
    return files;
}

inline bool isMediaFile(const QString &path) {
    static const QStringList videos = {QStringLiteral("mp4"), QStringLiteral("mov"), QStringLiteral("webm")};
    return isImageFile(path) || videos.contains(QFileInfo(path).suffix().toLower());
}

// The images and videos a piece of an agent's text names.
inline QStringList mediaNamed(const QString &text) {
    static const QString ext = QStringLiteral(R"(\.(?:png|jpe?g|gif|webp|bmp|tiff?|heic|avif|mp4|mov|webm))");
    // Quoted, linked or in backticks, a name may hold spaces; bare, it may not.
    static const QRegularExpression named(
        QStringLiteral(R"x(`([^`\n]+%1)`|\]\(<?([^)\n>]+%1)>?\)|"([^"\n]+%1)"|'([^'\n]+%1)'|([^\s`"'()\[\]<>=:,;*]+%1)\b)x").arg(ext),
        QRegularExpression::CaseInsensitiveOption);
    QStringList found;
    for (auto it = named.globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        found << m.captured(m.lastCapturedIndex());
    }
    return found;
}

// What the user attached, and what an agent looked at, made or named, the newest first. Only files still there.
inline QList<Shared> sharedMedia(const HarnessSession &s, const QString &fallback) {
    QList<Shared> found;
    QSet<QString> seen;
    const QDir project(s.projectPath.isEmpty() ? fallback : s.projectPath);
    const auto add = [&](const QString &name, const QString &by, qint64 at) {
        if (name.isEmpty() || !isMediaFile(name)) return false;
        const QFileInfo file(project.absoluteFilePath(name));
        if (!file.isFile()) return false;
        const QString path = file.canonicalFilePath();
        if (!seen.contains(path)) found << Shared{path, by, at};
        seen.insert(path);
        return true;
    };
    for (const TimelineEvent &ev : s.timeline) { // first, so that what the user sent stays theirs
        if (ev.kind != TimelineEventKind::UserMessage) continue;
        for (const QJsonValue &v : ev.meta.value(QStringLiteral("attachments")).toArray()) add(v.toString(), QStringLiteral("you"), ev.timestampMs);
    }
    for (const TimelineEvent &ev : s.timeline) {
        const QString by = ev.provider ? cliLabel(*ev.provider) : QStringLiteral("agent");
        QString text;
        if (ev.kind == TimelineEventKind::ToolCall) {
            // What a tool was asked for, never what it said back: one listing would flood the tab.
            text = Term::toolTarget(QJsonDocument::fromJson(ev.detail.toUtf8()).object());
            if (add(text, by, ev.timestampMs)) continue;
        } else if (ev.kind == TimelineEventKind::AssistantText || ev.kind == TimelineEventKind::VerifyReport) {
            text = ev.body;
        } else if (ev.kind == TimelineEventKind::ChangesDiff) {
            for (const QJsonValue &v : ev.meta.value(QStringLiteral("files")).toArray()) {
                add(v.toObject().value(QStringLiteral("path")).toString(), by, ev.timestampMs);
            }
            continue;
        }
        for (const QString &name : mediaNamed(text)) add(name, by, ev.timestampMs);
    }
    std::stable_sort(found.begin(), found.end(), [](const Shared &a, const Shared &b) { return a.at > b.at; });
    return found;
}

} // namespace SessionContent
