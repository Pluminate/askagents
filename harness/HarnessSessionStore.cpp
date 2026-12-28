
#include "HarnessSessionStore.h"
#include "AiDataPaths.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QtGlobal>
#include <algorithm>

namespace AiAgent {

namespace {

QString normalizedPath(const QString &path) {
    if (path.isEmpty()) return QString();
    const QFileInfo info(path);
    const QString canonical = info.canonicalFilePath();
    return QDir::cleanPath(canonical.isEmpty() ? info.absoluteFilePath() : canonical);
}

} // namespace

HarnessSessionStore::HarnessSessionStore(const QString &baseDir)
    : m_baseDirOverride(baseDir) {}

void HarnessSessionStore::setProjectPath(const QString &projectPath) {
    m_projectPath = projectPath;
    if (!projectPath.isEmpty()) {
        migrateLegacyProjectSessions(projectPath);
        pruneBlankOrphans();
        pruneExpiredDeleted();
    }
}

QString HarnessSessionStore::storageDir() const {
    if (!m_baseDirOverride.isEmpty()) return m_baseDirOverride;
    // PL_AI_SESSION_DIR keeps the test suite (and debug runs) out of the
    // user's real session store.
    const QString override = qEnvironmentVariable("PL_AI_SESSION_DIR");
    if (!override.isEmpty()) return override;
    return AiDataPaths::sessionsDir();
}

QString HarnessSessionStore::indexFilePath() const {
    return QDir(storageDir()).filePath(QStringLiteral("index.json"));
}

QString HarnessSessionStore::sessionFilePath(const QString &sessionId) const {
    return QDir(storageDir()).filePath(sessionId + QStringLiteral(".json"));
}

QString HarnessSessionStore::eventsFilePath(const QString &sessionId) const {
    return QDir(storageDir()).filePath(sessionId + QStringLiteral(".events.jsonl"));
}

std::unique_ptr<QLockFile> HarnessSessionStore::lockSession(const QString &sessionId, int waitMs) const {
    if (sessionId.isEmpty() || !QDir().mkpath(storageDir())) return nullptr;
    auto lock = std::make_unique<QLockFile>(QDir(storageDir()).filePath(sessionId + QStringLiteral(".lock")));
    // Runs can take hours: only a dead owner makes the lock stale, never its age.
    lock->setStaleLockTime(0);
    if (!lock->tryLock(waitMs)) return nullptr;
    return lock;
}

bool HarnessSessionStore::isSessionLocked(const QString &sessionId) const {
    return !sessionId.isEmpty() && !lockSession(sessionId);
}

// Guards the read-modify-write of index.json, which every process shares.
std::unique_ptr<QLockFile> HarnessSessionStore::lockIndex() const {
    QDir().mkpath(storageDir());
    auto lock = std::make_unique<QLockFile>(indexFilePath() + QStringLiteral(".lock"));
    if (!lock->tryLock(5000)) qWarning("Harness: session index is locked; updating it anyway");
    return lock;
}

SessionSummary HarnessSessionStore::summarize(const HarnessSession &s) {
    SessionSummary sum;
    sum.id = s.id;
    sum.title = s.title;
    sum.projectPath = s.projectPath;
    sum.createdMs = s.createdMs;
    sum.updatedMs = s.updatedMs;
    sum.pinned = s.pinned;
    sum.archived = s.archived;
    sum.isOpenTab = s.isOpenTab;
    sum.deletedAtMs = s.deletedAtMs;
    sum.lastProvider = s.lastProvider;
    sum.turnCount = s.turns.size();
    sum.worktreeBranch = s.worktreeBranch;
    sum.state = s.state;
    if (sum.state == SessionRunState::Running || sum.state == SessionRunState::Reviewing
        || sum.state == SessionRunState::Fixing || sum.state == SessionRunState::Compacting) {
        sum.state = SessionRunState::Interrupted;
    }
    return sum;
}

QList<SessionSummary> HarnessSessionStore::listAllSessions() const {
    QList<SessionSummary> out;
    QFile f(indexFilePath());
    if (f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
        if (doc.isArray()) {
            for (const QJsonValue &v : doc.array()) {
                SessionSummary s = SessionSummary::fromJson(v.toObject());
                if (!s.id.isEmpty()) out.append(s);
            }
        }
    }
    std::sort(out.begin(), out.end(), [](const SessionSummary &a, const SessionSummary &b) {
        if (a.pinned != b.pinned) return a.pinned > b.pinned;
        return a.updatedMs > b.updatedMs;
    });
    return out;
}

QList<SessionSummary> HarnessSessionStore::listSessions() const {
    const QList<SessionSummary> all = listAllSessions();
    if (m_projectPath.isEmpty()) return all;

    const QString current = normalizedPath(m_projectPath);
    QList<SessionSummary> out;
    for (const SessionSummary &s : all) {
        if (!s.projectPath.isEmpty() && normalizedPath(s.projectPath) == current) out.append(s);
    }
    return out;
}

void HarnessSessionStore::migrateLegacyProjectSessions(const QString &projectPath) {
    if (projectPath.isEmpty()) return;
    const QDir legacy(AiDataPaths::legacyProjectSessionsDir(projectPath));
    if (!legacy.exists()) return;

    // Load first so the most recently used sessions can keep their open-tab
    // state. Legacy stores often contain many stale isOpenTab flags from test
    // runs; restoring all of them would bury the harness in tabs.
    QList<HarnessSession> pending;
    const QStringList files = legacy.entryList({QStringLiteral("s-*.json")}, QDir::Files, QDir::Name);
    for (const QString &name : files) {
        QFile f(legacy.filePath(name));
        if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) continue;
        const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
        if (!doc.isObject()) continue;

        HarnessSession s = HarnessSession::fromJson(doc.object());
        if (s.id.isEmpty()) s.id = QFileInfo(name).completeBaseName();
        // Legacy sessions may point at a project path that no longer exists
        // (moved checkout, unmounted drive). Re-home those to the project they
        // are being imported from so they remain visible and runnable.
        if (s.projectPath.isEmpty() || !QFileInfo(s.projectPath).exists()) s.projectPath = projectPath;

        // Carry UI-verification screenshots out of <project>/.pluminate/ai/verify
        // and re-point the timeline events at the system verify directory.
        const QDir legacyVerify(QDir(AiDataPaths::legacyProjectDir(projectPath)).filePath(QStringLiteral("ai/verify")));
        auto moveVerifyShot = [&](const QString &legacyFile) -> QString {
            if (!QFile::exists(legacyFile)) return QString();
            const QString newFile = QDir(AiDataPaths::verifyDir())
                                        .filePath(s.id + QLatin1Char('/') + QFileInfo(legacyFile).fileName());
            QDir().mkpath(QFileInfo(newFile).absolutePath());
            if (!QFile::exists(newFile)) QFile::copy(legacyFile, newFile);
            return newFile;
        };
        moveVerifyShot(legacyVerify.filePath(s.id + QStringLiteral(".png")));
        for (TimelineEvent &ev : s.timeline) {
            const QString shot = ev.meta.value(QStringLiteral("screenshot")).toString();
            if (!shot.contains(QStringLiteral("/.pluminate/ai/verify/"))) continue;
            const QString newShot = moveVerifyShot(legacyVerify.filePath(QFileInfo(shot).fileName()));
            if (!newShot.isEmpty()) ev.meta[QStringLiteral("screenshot")] = newShot;
        }
        pending.append(s);
    }
    std::sort(pending.begin(), pending.end(), [](const HarnessSession &a, const HarnessSession &b) {
        return a.updatedMs > b.updatedMs;
    });

    constexpr int kMaxLegacyOpenTabs = 2;
    int keptOpen = 0;
    for (HarnessSession &s : pending) {
        const bool blank = s.turns.isEmpty() && s.timeline.isEmpty()
            && s.title == QLatin1String("New Session");
        if (s.isOpenTab) {
            if (!blank && keptOpen < kMaxLegacyOpenTabs) {
                ++keptOpen;
            } else {
                s.isOpenTab = false;
            }
        }

        if (!QFile::exists(sessionFilePath(s.id))) {
            saveSession(s);
            const QString eventsSrc = legacy.filePath(s.id + QStringLiteral(".events.jsonl"));
            if (QFile::exists(eventsSrc) && !QFile::exists(eventsFilePath(s.id)))
                QFile::copy(eventsSrc, eventsFilePath(s.id));
        } else {
            // Already imported; repair the shared index if the entry was lost.
            QList<SessionSummary> all = listAllSessions();
            bool found = false;
            for (const SessionSummary &sum : all) {
                if (sum.id == s.id) { found = true; break; }
            }
            if (!found) {
                if (auto existing = loadSession(s.id)) {
                    const auto indexLock = lockIndex();
                    all = listAllSessions();
                    all.prepend(summarize(*existing));
                    writeIndex(all);
                }
            }
        }
    }
}

void HarnessSessionStore::pruneBlankOrphans() {
    const auto indexLock = lockIndex();
    const QList<SessionSummary> all = listAllSessions();
    QStringList removed;
    for (const SessionSummary &sum : all) {
        if (!sum.projectPath.isEmpty()) continue;
        if (sum.title != QLatin1String("New Session") || sum.turnCount != 0) continue;
        if (auto s = loadSession(sum.id)) {
            if (!s->turns.isEmpty() || !s->timeline.isEmpty()) continue;
        }
        removed.append(sum.id);
    }
    if (removed.isEmpty()) return;

    for (const QString &id : removed) {
        QFile::remove(sessionFilePath(id));
        QFile::remove(eventsFilePath(id));
    }
    QList<SessionSummary> keep;
    for (const SessionSummary &sum : all) {
        if (!removed.contains(sum.id)) keep.append(sum);
    }
    writeIndex(keep);
}

int HarnessSessionStore::pruneExpiredDeleted(qint64 nowMs) const {
    const qint64 now = nowMs > 0 ? nowMs : QDateTime::currentMSecsSinceEpoch();
    const auto indexLock = lockIndex();
    const QList<SessionSummary> all = listAllSessions();
    QStringList expired;
    for (const SessionSummary &sum : all) {
        if (sum.deletedAtMs <= 0) continue;
        if (now - sum.deletedAtMs < kDeletedSessionRetentionMs) continue;
        if (isSessionLocked(sum.id)) continue;
        expired.append(sum.id);
    }
    if (expired.isEmpty()) return 0;

    for (const QString &id : expired) {
        QFile::remove(sessionFilePath(id));
        QFile::remove(eventsFilePath(id));
    }
    QList<SessionSummary> keep;
    for (const SessionSummary &sum : all) {
        if (!expired.contains(sum.id)) keep.append(sum);
    }
    writeIndex(keep);
    return expired.size();
}

bool HarnessSessionStore::writeIndex(const QList<SessionSummary> &summaries) const {
    QDir dir(storageDir());
    if (!dir.exists() && !dir.mkpath(QStringLiteral("."))) return false;

    QJsonArray arr;
    for (const SessionSummary &s : summaries) arr.append(s.toJson());

    QSaveFile f(indexFilePath());
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) return false;
    f.write(QJsonDocument(arr).toJson(QJsonDocument::Indented));
    return f.commit();
}

std::optional<HarnessSession> HarnessSessionStore::loadSession(const QString &sessionId) const {
    if (sessionId.isEmpty()) return std::nullopt;
    QFile f(sessionFilePath(sessionId));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return std::nullopt;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject()) return std::nullopt;
    HarnessSession s = HarnessSession::fromJson(doc.object());
    if (s.id.isEmpty()) s.id = sessionId;
    return s;
}

bool HarnessSessionStore::saveSession(const HarnessSession &session) const {
    if (session.id.isEmpty()) return false;
    QDir dir(storageDir());
    if (!dir.exists() && !dir.mkpath(QStringLiteral("."))) return false;

    HarnessSession toSave = session;
    if (toSave.projectPath.isEmpty() && !m_projectPath.isEmpty()) toSave.projectPath = m_projectPath;

    QSaveFile f(sessionFilePath(toSave.id));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) return false;
    f.write(QJsonDocument(toSave.toJson()).toJson(QJsonDocument::Indented));
    if (!f.commit()) return false;

    const auto indexLock = lockIndex();
    QList<SessionSummary> list = listAllSessions();
    const SessionSummary updated = summarize(toSave);
    bool found = false;
    for (SessionSummary &item : list) {
        if (item.id == toSave.id) {
            item = updated;
            found = true;
            break;
        }
    }
    if (!found) list.prepend(updated);
    return writeIndex(list);
}

bool HarnessSessionStore::appendEventLog(const QString &sessionId, const TimelineEvent &ev) const {
    if (sessionId.isEmpty()) return false;
    QDir dir(storageDir());
    if (!dir.exists() && !dir.mkpath(QStringLiteral("."))) return false;

    QFile f(eventsFilePath(sessionId));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) return false;
    f.write(QJsonDocument(ev.toJson()).toJson(QJsonDocument::Compact));
    f.write("\n");
    return true;
}

bool HarnessSessionStore::deleteSession(const QString &sessionId) const {
    if (sessionId.isEmpty()) return false;
    QFile::remove(sessionFilePath(sessionId));
    QFile::remove(eventsFilePath(sessionId));

    const auto indexLock = lockIndex();
    QList<SessionSummary> list = listAllSessions();
    list.erase(std::remove_if(list.begin(), list.end(),
                              [&](const SessionSummary &s) { return s.id == sessionId; }),
               list.end());
    return writeIndex(list);
}

bool HarnessSessionStore::softDeleteSession(const QString &sessionId, qint64 deletedAtMs) const {
    auto loaded = loadSession(sessionId);
    if (!loaded.has_value()) return false;
    loaded->deletedAtMs = deletedAtMs > 0 ? deletedAtMs : QDateTime::currentMSecsSinceEpoch();
    loaded->isOpenTab = false;
    return saveSession(*loaded);
}

bool HarnessSessionStore::renameSession(const QString &sessionId, const QString &newTitle) const {
    auto loaded = loadSession(sessionId);
    if (!loaded.has_value()) return false;
    loaded->title = newTitle.trimmed();
    loaded->titleIsManual = true;
    return saveSession(*loaded);
}

bool HarnessSessionStore::setPinned(const QString &sessionId, bool pinned) const {
    auto loaded = loadSession(sessionId);
    if (!loaded.has_value()) return false;
    loaded->pinned = pinned;
    return saveSession(*loaded);
}

bool HarnessSessionStore::setArchived(const QString &sessionId, bool archived) const {
    auto loaded = loadSession(sessionId);
    if (!loaded.has_value()) return false;
    loaded->archived = archived;
    if (archived) loaded->isOpenTab = false;
    return saveSession(*loaded);
}

bool HarnessSessionStore::setOpenTab(const QString &sessionId, bool openTab) const {
    auto loaded = loadSession(sessionId);
    if (!loaded.has_value()) return false;
    loaded->isOpenTab = openTab;
    return saveSession(*loaded);
}

} // namespace AiAgent
