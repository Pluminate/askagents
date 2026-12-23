#include "ScopeContext.h"

#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <algorithm>

namespace AiAgent {

namespace {

QString numbered(const QStringList &lines, int firstLine1Based, int from, int to) {
    QString out;
    for (int i = from; i <= to; ++i) {
        if (!out.isEmpty()) out += QLatin1Char('\n');
        out += QStringLiteral("%1: %2").arg(firstLine1Based + (i - from)).arg(lines.at(i));
    }
    return out;
}

} // namespace

ScopeSpec ScopeContext::parseSpec(const QString &raw) {
    ScopeSpec spec;
    spec.path = raw;
    const int hash = raw.indexOf(QLatin1Char('#'));
    if (hash > 0 && hash + 1 < raw.size()) {
        spec.path = raw.left(hash);
        spec.symbol = raw.mid(hash + 1).trimmed();
        return spec;
    }
    static const QRegularExpression rangeRe(QStringLiteral(R"(^(.+?):(\d+)(?:-(\d+))?$)"));
    const QRegularExpressionMatch m = rangeRe.match(raw);
    if (m.hasMatch()) {
        spec.path = m.captured(1);
        spec.startLine = m.captured(2).toInt();
        spec.endLine = m.captured(3).isEmpty() ? spec.startLine : m.captured(3).toInt();
        if (spec.endLine < spec.startLine) qSwap(spec.startLine, spec.endLine);
    }
    return spec;
}

QString ScopeContext::excerpt(const QString &fileText, const ScopeSpec &spec, int context, int maxLines) {
    const QStringList lines = fileText.split(QLatin1Char('\n'));
    if (lines.isEmpty() || maxLines <= 0) return QString();
    const int last = int(lines.size()) - 1;

    int start = -1;
    int end = -1;
    if (!spec.symbol.isEmpty()) {
        const QString shortName = spec.symbol.section(QStringLiteral("::"), -1);
        const QString needle = spec.symbol.contains(QStringLiteral("::")) ? spec.symbol : shortName;
        const QRegularExpression re(QStringLiteral(R"((^|[\s:*&])%1\s*\()")
                                        .arg(QRegularExpression::escape(needle)));
        for (int i = 0; i <= last; ++i) {
            const QString t = lines.at(i).trimmed();
            if (t.startsWith(QStringLiteral("//")) || t.startsWith(QLatin1Char('*')) ||
                t.startsWith(QStringLiteral("return")) || t.endsWith(QLatin1Char(';'))) continue;
            if (re.match(lines.at(i)).hasMatch()) { start = i; break; }
        }
        if (start < 0) return QString();
        int depth = 0;
        bool opened = false;
        for (int j = start; j <= last && j < start + maxLines; ++j) {
            for (const QChar ch : lines.at(j)) {
                if (ch == QLatin1Char('{')) { ++depth; opened = true; }
                else if (ch == QLatin1Char('}')) --depth;
            }
            if (opened && depth <= 0) { end = j; break; }
        }
        if (end < 0) end = qMin(last, start + 39);
    } else if (spec.startLine > 0) {
        start = spec.startLine - 1;
        end = spec.endLine - 1;
        if (start > last) return QString();
        end = qMin(end, last);
        // A single line is rarely enough on its own; give it a little body.
        if (start == end) end = qMin(last, start + 20);
    } else {
        return QString();
    }

    const int a = qMax(0, start - context);
    int b = qMin(last, end + context);
    b = qMin(b, a + maxLines - 1);
    return QStringLiteral("%1-%2\n%3").arg(a + 1).arg(b + 1).arg(numbered(lines, a + 1, a, b));
}

QString ScopeContext::outline(const QString &fileText, bool isHeader, int maxEntries) {
    static const QRegularExpression typeRe(QStringLiteral(R"(^(class|struct|enum|namespace)\b)"));
    static const QStringList skip = {QStringLiteral("if"), QStringLiteral("for"), QStringLiteral("while"),
                                     QStringLiteral("switch"), QStringLiteral("return"), QStringLiteral("else"),
                                     QStringLiteral("case"), QStringLiteral("do"), QStringLiteral("catch"),
                                     QStringLiteral("using"), QStringLiteral("typedef")};
    const QStringList lines = fileText.split(QLatin1Char('\n'));
    QStringList out;
    for (int i = 0; i < lines.size() && out.size() < maxEntries; ++i) {
        const QString &l = lines.at(i);
        const QString s = l.trimmed();
        if (s.isEmpty() || s.startsWith(QLatin1Char('#')) || s.startsWith(QStringLiteral("//")) ||
            s.startsWith(QStringLiteral("/*")) || s.startsWith(QLatin1Char('*'))) continue;
        const QString firstWord = s.section(QRegularExpression(QStringLiteral(R"([\s(])")), 0, 0);
        if (skip.contains(firstWord)) continue;
        int indent = 0;
        while (indent < l.size() && l.at(indent).isSpace()) ++indent;
        bool take = false;
        if (typeRe.match(s).hasMatch() && indent <= 4) {
            take = true;
        } else if (s.contains(QLatin1Char('('))) {
            take = isHeader ? (indent <= 4) : (indent == 0 && !s.endsWith(QLatin1Char(';')));
        }
        if (take) out << QStringLiteral("L%1: %2").arg(i + 1).arg(s.left(110));
    }
    return out.join(QLatin1Char('\n'));
}

QString ScopeContext::relevantExcerpts(const QString &fileText,
                                       const QString &displayPath,
                                       const QString &prompt,
                                       int maxBlocks,
                                       int maxLinesPerBlock) {
    if (fileText.isEmpty() || prompt.trimmed().isEmpty() || maxBlocks <= 0 || maxLinesPerBlock <= 0) {
        return QString();
    }

    static const QSet<QString> kStop = {
        QStringLiteral("what"), QStringLiteral("does"), QStringLiteral("when"), QStringLiteral("where"),
        QStringLiteral("which"), QStringLiteral("that"), QStringLiteral("this"), QStringLiteral("with"),
        QStringLiteral("from"), QStringLiteral("into"), QStringLiteral("have"), QStringLiteral("will"),
        QStringLiteral("would"), QStringLiteral("could"), QStringLiteral("should"), QStringLiteral("about"),
        QStringLiteral("there"), QStringLiteral("their"), QStringLiteral("they"), QStringLiteral("them"),
        QStringLiteral("then"), QStringLiteral("than"), QStringLiteral("only"), QStringLiteral("also"),
        QStringLiteral("just"), QStringLiteral("more"), QStringLiteral("some"), QStringLiteral("such"),
        QStringLiteral("each"), QStringLiteral("make"), QStringLiteral("made"), QStringLiteral("take"),
        QStringLiteral("used"), QStringLiteral("using"), QStringLiteral("line"), QStringLiteral("lines"),
        QStringLiteral("file"), QStringLiteral("files"), QStringLiteral("code"), QStringLiteral("function"),
        QStringLiteral("method"), QStringLiteral("class"), QStringLiteral("return"), QStringLiteral("returns"),
        QStringLiteral("returning"), QStringLiteral("sentence"), QStringLiteral("sentences"),
        QStringLiteral("answer"), QStringLiteral("list"), QStringLiteral("concisely"), QStringLiteral("briefly"),
        QStringLiteral("before"), QStringLiteral("after"), QStringLiteral("under"), QStringLiteral("conditions"),
        QStringLiteral("existing"), QStringLiteral("users"), QStringLiteral("look"), QStringLiteral("like"),
        QStringLiteral("check"), QStringLiteral("update"), QStringLiteral("call"), QStringLiteral("calls")
    };

    static const QRegularExpression tokRe(QStringLiteral(R"([A-Za-z_][A-Za-z0-9_]{2,})"));
    static const QRegularExpression camelRe(QStringLiteral(R"([A-Z]?[a-z]+|[A-Z]+(?=[A-Z]|$))"));
    QSet<QString> exactIdents;
    QSet<QString> subTerms;
    auto it = tokRe.globalMatch(prompt);
    while (it.hasNext()) {
        const QString tok = it.next().captured(0);
        const QString lo = tok.toLower();
        if (!kStop.contains(lo)) {
            if (tok.contains(QLatin1Char('_')) || (tok != lo && tok != tok.toUpper())) {
                exactIdents.insert(lo);
            } else {
                subTerms.insert(lo);
            }
        }
        auto cit = camelRe.globalMatch(tok);
        while (cit.hasNext()) {
            const QString part = cit.next().captured(0).toLower();
            if (part.size() >= 3 && !kStop.contains(part)) subTerms.insert(part);
        }
    }
    if (exactIdents.isEmpty() && subTerms.isEmpty()) return QString();

    static const QSet<QString> kSkipStart = {
        QStringLiteral("if"), QStringLiteral("for"), QStringLiteral("while"), QStringLiteral("switch"),
        QStringLiteral("return"), QStringLiteral("else"), QStringLiteral("case"), QStringLiteral("do"),
        QStringLiteral("catch"), QStringLiteral("using"), QStringLiteral("typedef")
    };

    const QStringList lines = fileText.split(QLatin1Char('\n'));
    const int n = int(lines.size());

    struct Block {
        int score = 0;
        int start = 0;
        int end = 0;
    };
    QList<Block> cands;

    for (int i = 0; i < n; ) {
        const QString &l = lines.at(i);
        const QString s = l.trimmed();
        int indent = 0;
        while (indent < l.size() && l.at(indent).isSpace()) ++indent;
        const QString firstWord = s.section(QRegularExpression(QStringLiteral(R"([\s(])")), 0, 0);
        if (indent == 0 && !s.isEmpty() && !s.startsWith(QLatin1Char('#')) &&
            !s.startsWith(QStringLiteral("//")) && !s.startsWith(QStringLiteral("/*")) &&
            !s.startsWith(QLatin1Char('*')) && !kSkipStart.contains(firstWord) &&
            s.contains(QLatin1Char('(')) && !s.endsWith(QLatin1Char(';'))) {
            int depth = 0;
            bool opened = false;
            int end = -1;
            const int scanLimit = qMin(n, i + 600);
            for (int j = i; j < scanLimit; ++j) {
                for (const QChar ch : lines.at(j)) {
                    if (ch == QLatin1Char('{')) { ++depth; opened = true; }
                    else if (ch == QLatin1Char('}')) --depth;
                }
                if (opened && depth <= 0) { end = j; break; }
            }
            if (end < 0 && opened) end = qMin(n - 1, i + maxLinesPerBlock);
            if (end >= i) {
                const QString sigLo = s.toLower();
                QString bodyLo;
                bodyLo.reserve((end - i + 1) * 40);
                for (int j = i; j <= end; ++j) {
                    bodyLo += lines.at(j).toLower();
                    bodyLo += QLatin1Char('\n');
                }
                int score = 0;
                for (const QString &id : exactIdents) {
                    if (sigLo.contains(id)) score += 12;
                    else if (bodyLo.contains(id)) score += 4;
                }
                for (const QString &term : subTerms) {
                    if (sigLo.contains(term)) score += 6;
                    else if (bodyLo.contains(term)) score += 1;
                }
                if (score > 0) cands.append(Block{score, i, end});
                i = end + 1;
                continue;
            }
        }
        ++i;
    }

    if (cands.isEmpty()) return QString();

    std::sort(cands.begin(), cands.end(), [](const Block &a, const Block &b) {
        return a.score != b.score ? a.score > b.score : a.start < b.start;
    });
    if (cands.size() > maxBlocks) cands.resize(maxBlocks);
    std::sort(cands.begin(), cands.end(), [](const Block &a, const Block &b) {
        return a.start < b.start;
    });

    QStringList out;
    for (const Block &blk : cands) {
        const int a = qMax(0, blk.start - 1);
        int b = qMin(n - 1, blk.end + 1);
        bool truncated = false;
        if (b - a + 1 > maxLinesPerBlock) {
            b = a + maxLinesPerBlock - 1;
            truncated = true;
        }
        QString chunk = QStringLiteral("=== %1:%2-%3 ===\n%4")
                            .arg(displayPath).arg(a + 1).arg(b + 1)
                            .arg(numbered(lines, a + 1, a, b));
        if (truncated) {
            chunk += QStringLiteral("\n... [function truncated; read further lines if needed]");
        }
        out << chunk;
    }
    return out.join(QStringLiteral("\n\n"));
}

} // namespace AiAgent
