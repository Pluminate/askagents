#pragma once

// One short line for something an agent did: "Read src/main.cpp", "Run cmake --build build".

#include "Composer.h"
#include "harness/HarnessTypes.h"

#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

namespace Term {

// The agents name the same few tools differently.
inline QString toolVerb(const QString &tool) {
    static const QHash<QString, QString> verbs = [] {
        QHash<QString, QString> all;
        const auto add = [&all](const char *verb, std::initializer_list<const char *> tools) {
            for (const char *tool : tools) all.insert(QLatin1String(tool), QLatin1String(verb));
        };
        add("Read", {"read", "read_file", "view_file", "view_file_outline"});
        add("Edit", {"edit", "edit_file", "multiedit", "file_change", "replace_file_content", "apply_patch", "patch"});
        add("Write", {"write", "write_file", "write_to_file", "create_file"});
        add("Run", {"bash", "shell", "run_command", "command_execution"});
        add("Search", {"grep", "grep_search", "search", "codesearch"});
        add("List", {"glob", "ls", "list", "list_dir", "find_by_name"});
        add("Fetch", {"webfetch", "read_url_content"});
        add("Search the web for", {"websearch", "search_web"});
        return all;
    }();
    return verbs.value(tool.toLower(), tool);
}

// What it was done to, out of the tool's arguments.
inline QString toolTarget(const QJsonObject &detail) {
    QJsonObject args = detail;
    for (const char *key : {"parameters", "input"}) {
        if (detail.value(QLatin1String(key)).isObject()) args = detail.value(QLatin1String(key)).toObject();
    }
    if (const QJsonArray changes = args.value(QStringLiteral("changes")).toArray(); !changes.isEmpty()) { // Codex
        QStringList paths;
        for (const QJsonValue &change : changes) paths << change.toObject().value(QStringLiteral("path")).toString();
        return paths.join(QStringLiteral(", "));
    }
    for (const char *key : {"command", "commandline", "cmd", "pattern", "query", "path", "file_path", "filepath", "absolutepath",
                            "targetfile", "url", "directorypath"}) {
        for (auto it = args.begin(); it != args.end(); ++it) {
            if (it.key().compare(QLatin1String(key), Qt::CaseInsensitive) == 0 && it.value().isString()) return it.value().toString();
        }
    }
    return {};
}

inline QString toolLine(const AiAgent::TimelineEvent &ev, const QString &dir, int width, bool styled = true) {
    const QJsonObject detail = QJsonDocument::fromJson(ev.detail.toUtf8()).object();
    const bool failed = !detail.value(QStringLiteral("error")).toString().isEmpty();
    QString verb = toolVerb(ev.title);
    QString target = toolTarget(detail);
    if (target.isEmpty() && verb == ev.title) { // not one of the usual tools
        verb.clear();
        target = ev.body;
    }
    target.replace(dir + QLatin1Char('/'), QString()).replace(QDir::homePath() + QLatin1Char('/'), QStringLiteral("~/"));
    target = sanitized(target.simplified());
    const int room = width - 2 - (verb.isEmpty() ? 0 : widthOf(verb) + 1);
    if (widthOf(target) > room) target = fit(target, qMax(1, room - 1)) + QStringLiteral("…");
    if (!styled) return verb.isEmpty() ? target : sanitized(verb) + QLatin1Char(' ') + target;
    return paint(failed ? QStringLiteral("✗ ") : QStringLiteral("⏺ "), failed ? "31" : "32")
        + (verb.isEmpty() ? QString() : sanitized(verb) + QLatin1Char(' ')) + paint(target, "2");
}

} // namespace Term
