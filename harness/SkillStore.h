#pragma once

#include <QList>
#include <QString>

#include <optional>

namespace AiAgent {

struct ClaudeSkill {
    QString name;
    QString description;
    QString argumentHint;
    QString path;
    QString dir;
    QString scope; // "project", "user" or "plugin"
    QString pluginRoot;
    QStringList argumentNames; // for $name in the body
    bool userInvocable = true;
    bool disableModelInvocation = false;
    QString body;
};

// Discovers and loads Claude Code skills from <project>/.claude/skills,
// <project>/.claude/commands, ~/.claude/skills, ~/.claude/commands, and the
// plugins that are installed and enabled (named "plugin:skill").
class SkillStore {
public:
    explicit SkillStore(const QString &projectPath, const QString &userClaudeDirOverride = QString());

    QList<ClaudeSkill> list() const;
    std::optional<ClaudeSkill> find(const QString &name) const;

    // Expand a skill's body as Claude Code does: $ARGUMENTS, $ARGUMENTS[N] and $N (from 0),
    // $name, ${CLAUDE_SKILL_DIR} and ${CLAUDE_PLUGIN_ROOT}.
    static QString expand(const ClaudeSkill &skill, const QString &arguments = QString());

    // Concise <available_skills> catalog for the prompt preamble.
    // Returns empty string when no model-invocable skills are found.
    QString promptText() const;

    static QString userClaudeDir();

private:
    QString m_projectPath;
    QString m_userClaudeDir;
};

} // namespace AiAgent
