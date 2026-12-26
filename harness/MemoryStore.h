#pragma once

#include <QList>
#include <QString>
#include <QStringList>

#include <optional>

namespace AiAgent {

// What the engine remembers about the user: one markdown file for all projects and one per project,
// plus a queue of suggested changes that only reach those files once the user accepts them.
class MemoryStore {
public:
    enum class Scope { Global, Project };

    struct Entry {
        Scope scope = Scope::Global;
        QString text;
    };

    struct Suggestion {
        Scope scope = Scope::Global;
        QString old;  // empty: an addition
        QString text; // empty: a removal
    };

    // Characters per scope: the entries go with every prompt.
    static constexpr int kScopeLimit = 2000;
    static constexpr int kEntryLimit = 300;

    // The project is known by its real path, however it was reached.
    explicit MemoryStore(const QString &projectPath);

    static QString dir();
    QString file(Scope scope) const;

    QList<Entry> entries() const; // global first
    bool add(Scope scope, const QString &text, QString *error = nullptr);
    bool replace(Scope scope, const QString &old, const QString &text, QString *error = nullptr); // empty text removes

    // The block for an agent's prompt; empty when nothing is remembered.
    QString promptText() const;

    // Suggestions that apply here: the global ones and this project's.
    QList<Suggestion> pending() const;
    // Returns how many were new.
    int queue(const QList<Suggestion> &suggestions);
    bool accept(const Suggestion &suggestion, QString *error = nullptr);
    void drop(const Suggestion &suggestion);

    // Whether closing or compacting a session looks for suggestions by itself.
    static bool automatic();
    static void setAutomatic(bool on);
    // The time of the newest message of a session that has been looked at.
    static qint64 seenUpTo(const QString &sessionId);
    static void setSeenUpTo(const QString &sessionId, qint64 timestampMs);

    QString extractionPrompt(const QStringList &userMessages) const;
    // nullopt when the reply is not an answer to that prompt.
    static std::optional<QList<Suggestion>> parse(const QString &reply, const QList<Entry> &entries);

private:
    QString m_project;
};

} // namespace AiAgent
