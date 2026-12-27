#include "SkillStore.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>

namespace AiAgent {

namespace {

QString unquoteYaml(QString v) {
    v = v.trimmed();
    if (v.size() >= 2 && ((v.startsWith(QLatin1Char('"')) && v.endsWith(QLatin1Char('"')))
                          || (v.startsWith(QLatin1Char('\'')) && v.endsWith(QLatin1Char('\''))))) {
        const bool single = v.front() == QLatin1Char('\'');
        v = v.mid(1, v.size() - 2);
        if (single) return v.replace(QStringLiteral("''"), QStringLiteral("'"));
        static const QRegularExpression escaped(QStringLiteral("\\\\([\"\\\\])"));
        return v.replace(escaped, QStringLiteral("\\1"));
    }
    return v;
}

bool parseBool(const QString &v, bool fallback) {
    const QString lower = v.trimmed().toLower();
    if (lower == QLatin1String("true") || lower == QLatin1String("yes") || lower == QLatin1String("1")) return true;
    if (lower == QLatin1String("false") || lower == QLatin1String("no") || lower == QLatin1String("0")) return false;
    return fallback;
}

struct ParsedFrontmatter {
    QHash<QString, QString> fields;
    QString body;
};

ParsedFrontmatter parseFrontmatter(const QString &raw) {
    ParsedFrontmatter out;
    QString text = raw;
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));

    if (!text.startsWith(QStringLiteral("---\n")) && text != QStringLiteral("---")) {
        out.body = text.trimmed();
        return out;
    }

    const int end = text.indexOf(QStringLiteral("\n---"), 3);
    if (end < 0) {
        out.body = text.trimmed();
        return out;
    }

    const QString header = text.mid(4, end - 4);
    int bodyStart = end + 4;
    if (bodyStart < text.size() && text[bodyStart] == QLatin1Char('\n')) ++bodyStart;
    out.body = text.mid(bodyStart).trimmed();

    QString currentKey;
    QStringList multiline;
    auto flushMultiline = [&] {
        if (!currentKey.isEmpty() && !multiline.isEmpty()) {
            out.fields.insert(currentKey, multiline.join(QLatin1Char(' ')).trimmed());
        }
        currentKey.clear();
        multiline.clear();
    };

    for (const QString &line : header.split(QLatin1Char('\n'))) {
        if (!currentKey.isEmpty() && (line.startsWith(QLatin1Char(' ')) || line.startsWith(QLatin1Char('\t')))) {
            multiline << line.trimmed();
            continue;
        }
        flushMultiline();

        const QString trimmed = line.trimmed();
        if (trimmed.isEmpty() || trimmed.startsWith(QLatin1Char('#'))) continue;
        const int colon = trimmed.indexOf(QLatin1Char(':'));
        if (colon <= 0) continue;

        const QString key = trimmed.left(colon).trimmed().toLower();
        const QString val = trimmed.mid(colon + 1).trimmed();
        if (val.isEmpty() || val == QLatin1String("|") || val == QLatin1String(">") || val == QLatin1String("|-") || val == QLatin1String(">-")) {
            currentKey = key;
        } else {
            out.fields.insert(key, unquoteYaml(val));
        }
    }
    flushMultiline();
    return out;
}

QString firstLineFallback(const QString &body) {
    for (const QString &line : body.split(QLatin1Char('\n'))) {
        QString t = line.trimmed();
        if (t.isEmpty()) continue;
        while (t.startsWith(QLatin1Char('#'))) t.remove(0, 1);
        t = t.trimmed();
        if (!t.isEmpty()) {
            return t.size() > 120 ? t.left(117) + QStringLiteral("...") : t;
        }
    }
    return QString();
}

std::optional<ClaudeSkill> loadSkillFile(const QString &filePath, const QString &defaultName, const QString &scope) {
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return std::nullopt;
    const QString raw = QString::fromUtf8(f.readAll());
    if (raw.trimmed().isEmpty()) return std::nullopt;

    const ParsedFrontmatter parsed = parseFrontmatter(raw);
    const QFileInfo fi(filePath);

    ClaudeSkill s;
    s.name = parsed.fields.value(QStringLiteral("name")).trimmed();
    if (s.name.isEmpty()) s.name = defaultName;
    if (s.name.isEmpty()) return std::nullopt;

    s.description = parsed.fields.value(QStringLiteral("description")).trimmed();
    if (s.description.isEmpty()) s.description = firstLineFallback(parsed.body);
    s.argumentHint = parsed.fields.value(QStringLiteral("argument-hint")).trimmed();
    s.path = fi.absoluteFilePath();
    s.dir = fi.absolutePath();
    s.scope = scope;
    s.userInvocable = parseBool(parsed.fields.value(QStringLiteral("user-invocable")), true);
    s.disableModelInvocation = parseBool(parsed.fields.value(QStringLiteral("disable-model-invocation")), false);
    s.body = parsed.body;
    // "a b", "[a, b]" or a list of "- a" lines
    static const QRegularExpression separators(QStringLiteral("[\\s,\\[\\]\"']+"));
    for (const QString &word : parsed.fields.value(QStringLiteral("arguments")).split(separators, Qt::SkipEmptyParts)) {
        if (word != QLatin1String("-")) s.argumentNames << word;
    }
    return s;
}

void scanSkillsDir(const QString &rootDir, const QString &scope, int depth,
                   QSet<QString> &seenNames, QList<ClaudeSkill> &out) {
    if (depth > 3) return;
    QDir dir(rootDir);
    if (!dir.exists()) return;

    const QString skillFile = dir.filePath(QStringLiteral("SKILL.md"));
    if (depth > 0 && QFileInfo::exists(skillFile)) {
        if (auto s = loadSkillFile(skillFile, dir.dirName(), scope)) {
            const QString key = s->name.toLower();
            if (!seenNames.contains(key)) {
                seenNames.insert(key);
                out << *s;
            }
        }
        return; // Don't recurse inside a skill directory
    }

    const QFileInfoList entries = dir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (const QFileInfo &entry : entries) {
        if (entry.fileName().startsWith(QLatin1Char('.'))) continue;
        scanSkillsDir(entry.absoluteFilePath(), scope, depth + 1, seenNames, out);
    }
}

void scanCommandsDir(const QString &rootDir, const QString &scope,
                     QSet<QString> &seenNames, QList<ClaudeSkill> &out) {
    QDir dir(rootDir);
    if (!dir.exists()) return;

    const QFileInfoList entries = dir.entryInfoList({QStringLiteral("*.md")}, QDir::Files, QDir::Name);
    for (const QFileInfo &entry : entries) {
        if (entry.fileName().compare(QStringLiteral("README.md"), Qt::CaseInsensitive) == 0) continue;
        if (auto s = loadSkillFile(entry.absoluteFilePath(), entry.completeBaseName(), scope)) {
            const QString key = s->name.toLower();
            if (!seenNames.contains(key)) {
                seenNames.insert(key);
                out << *s;
            }
        }
    }
}

QJsonObject readJson(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QJsonDocument::fromJson(f.readAll()).object();
}

void scanPlugins(const QString &userClaude, const QString &projectPath,
                 QSet<QString> &seenNames, QList<ClaudeSkill> &out) {
    // The project's settings, and then its local ones, have the last word on what is on.
    QStringList settings{QDir(userClaude).filePath(QStringLiteral("settings.json"))};
    if (!projectPath.isEmpty()) {
        settings << QDir(projectPath).filePath(QStringLiteral(".claude/settings.json"))
                 << QDir(projectPath).filePath(QStringLiteral(".claude/settings.local.json"));
    }
    QHash<QString, bool> enabled;
    for (const QString &path : std::as_const(settings)) {
        const QJsonObject set = readJson(path).value(QLatin1String("enabledPlugins")).toObject();
        for (auto it = set.begin(); it != set.end(); ++it) enabled.insert(it.key(), it.value().toBool());
    }

    const QJsonObject installed = readJson(QDir(userClaude).filePath(QStringLiteral("plugins/installed_plugins.json")))
                                      .value(QLatin1String("plugins")).toObject();
    for (auto it = installed.begin(); it != installed.end(); ++it) {
        if (!enabled.value(it.key())) continue;
        const QJsonArray installs = it.value().toArray();
        for (const QJsonValue &value : installs) {
            const QJsonObject install = value.toObject();
            const QString only = install.value(QLatin1String("projectPath")).toString();
            if (!only.isEmpty() && QDir(only).canonicalPath() != QDir(projectPath).canonicalPath()) continue;
            const QString root = install.value(QLatin1String("installPath")).toString();
            if (root.isEmpty() || !QDir(root).exists()) continue;
            QString plugin = readJson(QDir(root).filePath(QStringLiteral(".claude-plugin/plugin.json")))
                                 .value(QLatin1String("name")).toString();
            if (plugin.isEmpty()) plugin = it.key().section(QLatin1Char('@'), 0, 0);

            QList<ClaudeSkill> found;
            QSet<QString> own;
            scanSkillsDir(QDir(root).filePath(QStringLiteral("skills")), QStringLiteral("plugin"), 0, own, found);
            scanCommandsDir(QDir(root).filePath(QStringLiteral("commands")), QStringLiteral("plugin"), own, found);
            if (auto s = loadSkillFile(QDir(root).filePath(QStringLiteral("SKILL.md")), plugin, QStringLiteral("plugin"))) {
                found << *s;
            }
            for (ClaudeSkill &s : found) {
                if (!s.name.startsWith(plugin + QLatin1Char(':'))) s.name = plugin + QLatin1Char(':') + s.name;
                s.pluginRoot = root;
                if (seenNames.contains(s.name.toLower())) continue;
                seenNames.insert(s.name.toLower());
                out << s;
            }
        }
    }
}

// Split as a shell would, so that "two words" in quotes are one argument.
QStringList splitArguments(const QString &text) {
    QStringList parts;
    QString part;
    QChar quote;
    bool started = false;
    for (int i = 0; i < text.size(); ++i) {
        const QChar ch = text[i];
        if (!quote.isNull()) {
            if (ch == quote) quote = QChar();
            else part += ch;
        } else if (ch == QLatin1Char('"') || (ch == QLatin1Char('\'') && !started)) { // not the one in "don't"
            quote = ch;
            started = true;
        } else if (ch.isSpace()) {
            if (started) parts << part;
            part.clear();
            started = false;
        } else {
            part += ch;
            started = true;
        }
    }
    if (started) parts << part;
    return parts;
}

} // namespace

SkillStore::SkillStore(const QString &projectPath, const QString &userClaudeDirOverride)
    : m_projectPath(projectPath),
      m_userClaudeDir(userClaudeDirOverride.isEmpty() ? userClaudeDir() : userClaudeDirOverride) {}

QString SkillStore::userClaudeDir() {
    const QString env = qEnvironmentVariable("PL_AI_CLAUDE_DIR").trimmed();
    if (!env.isEmpty()) return env;
    return QDir::home().filePath(QStringLiteral(".claude"));
}

QList<ClaudeSkill> SkillStore::list() const {
    QList<ClaudeSkill> out;
    QSet<QString> seen;

    if (!m_projectPath.isEmpty()) {
        const QDir projClaude(QDir(m_projectPath).filePath(QStringLiteral(".claude")));
        scanSkillsDir(projClaude.filePath(QStringLiteral("skills")), QStringLiteral("project"), 0, seen, out);
        scanCommandsDir(projClaude.filePath(QStringLiteral("commands")), QStringLiteral("project"), seen, out);
    }

    if (!m_userClaudeDir.isEmpty()) {
        const QDir userClaude(m_userClaudeDir);
        scanSkillsDir(userClaude.filePath(QStringLiteral("skills")), QStringLiteral("user"), 0, seen, out);
        scanCommandsDir(userClaude.filePath(QStringLiteral("commands")), QStringLiteral("user"), seen, out);
        scanPlugins(m_userClaudeDir, m_projectPath, seen, out);
    }

    std::sort(out.begin(), out.end(), [](const ClaudeSkill &a, const ClaudeSkill &b) {
        return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
    });
    return out;
}

std::optional<ClaudeSkill> SkillStore::find(const QString &name) const {
    const QString target = name.trimmed().toLower();
    if (target.isEmpty()) return std::nullopt;
    for (const ClaudeSkill &s : list()) {
        if (s.name.toLower() == target) return s;
    }
    return std::nullopt;
}

QString SkillStore::expand(const ClaudeSkill &skill, const QString &arguments) {
    const QString trimmedArgs = arguments.trimmed();
    const QStringList parts = splitArguments(trimmedArgs);
    static const QRegularExpression placeholder(QStringLiteral(
        "(\\\\)?\\$(?:\\{(CLAUDE_SKILL_DIR|CLAUDE_PLUGIN_ROOT)\\}|ARGUMENTS\\[(\\d+)\\]|(ARGUMENTS)\\b|(\\d+)|([A-Za-z_]\\w*))"));

    // In one pass, so that what was typed is never read for placeholders itself.
    QString text;
    qsizetype at = 0;
    bool used = false;
    for (auto it = placeholder.globalMatch(skill.body); it.hasNext();) {
        const auto m = it.next();
        std::optional<QString> value; // none: left as it is written
        bool argument = true;
        if (const QString variable = m.captured(2); !variable.isEmpty()) {
            argument = false;
            const QString path = variable == QLatin1String("CLAUDE_SKILL_DIR") ? skill.dir : skill.pluginRoot;
            if (!path.isEmpty()) value = path;
        } else if (const QString number = m.captured(3) + m.captured(5); !number.isEmpty()) {
            bool ok = false;
            const int n = number.toInt(&ok);
            if (ok && n < parts.size()) value = parts[n];
        } else if (!m.captured(4).isEmpty()) {
            value = trimmedArgs;
        } else if (const int n = skill.argumentNames.indexOf(m.captured(6)); n >= 0) {
            value = parts.value(n);
        } else {
            continue; // $HOME and the like
        }
        text += skill.body.mid(at, m.capturedStart() - at);
        at = m.capturedEnd();
        if (!m.captured(1).isEmpty()) {
            text += m.captured(0).mid(1); // \$ is a plain dollar
        } else {
            text += value.value_or(m.captured(0));
            used = used || (argument && value.has_value());
        }
    }
    text += skill.body.mid(at);

    if (!trimmedArgs.isEmpty() && !used) {
        text += QStringLiteral("\n\nARGUMENTS: ") + trimmedArgs;
    }

    return QStringLiteral("<skill name=\"%1\" path=\"%2\">\n%3\n</skill>")
        .arg(skill.name, skill.path, text.trimmed());
}

QString SkillStore::promptText() const {
    QStringList lines;
    for (const ClaudeSkill &s : list()) {
        if (s.disableModelInvocation) continue;
        QString line = QStringLiteral("- %1 (%2)").arg(s.name, s.path);
        if (!s.description.isEmpty()) {
            line += QStringLiteral(": ") + s.description;
        }
        lines << line;
    }
    if (lines.isEmpty()) return QString();

    return QStringLiteral("<available_skills>\n"
                          "If a skill is relevant to the user's request, read its file at the path below and follow its instructions.\n")
        + lines.join(QLatin1Char('\n'))
        + QStringLiteral("\n</available_skills>");
}

} // namespace AiAgent
