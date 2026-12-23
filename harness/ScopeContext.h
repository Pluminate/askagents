#pragma once

#include <QString>

namespace AiAgent {

// Helpers that turn "look at this file" into the smallest useful prompt context.
// Measured with the agy CLI: handing the agent an exact code excerpt uses far fewer
// tokens than a path list or whole-file attachment, because the agent no longer
// opens and reads the entire file to find the relevant function.
//
// Scope syntax (used in @mentions and attachments):
//   path/to/File.cpp:120-180        explicit line range
//   path/to/File.cpp:120            single line (+ surrounding context)
//   path/to/File.cpp#Class::method  a symbol: its whole body is extracted
struct ScopeSpec {
    QString path;       // as written, without the range/symbol suffix
    int startLine = 0;  // 1-based, 0 = none
    int endLine = 0;
    QString symbol;
    bool hasSelector() const { return startLine > 0 || !symbol.isEmpty(); }
};

class ScopeContext {
public:
    // Splits "file.cpp:10-20" / "file.cpp#Foo::bar" / "file.cpp". Paths that merely
    // contain ':' (e.g. Windows drive letters) are left untouched.
    static ScopeSpec parseSpec(const QString &raw);

    // Returns "START-END\n<numbered lines>" or an empty string when nothing matches.
    // `context` extra lines are added around a symbol or range; output is capped at maxLines.
    static QString excerpt(const QString &fileText, const ScopeSpec &spec,
                           int context = 1, int maxLines = 160);

    // Compact "L<line>: <declaration>" list of top-level definitions so the agent can
    // jump to exact line ranges instead of reading the whole file. Empty if none found.
    static QString outline(const QString &fileText, bool isHeader, int maxEntries = 80);

    // Zero-effort automatic scoping: given a whole file and the user's prompt, locally
    // scores top-level functions/blocks against prompt identifiers and keywords (no LLM call)
    // and returns the top 1..maxBlocks numbered excerpts. Empty if no block matches.
    static QString relevantExcerpts(const QString &fileText,
                                    const QString &displayPath,
                                    const QString &prompt,
                                    int maxBlocks = 2,
                                    int maxLinesPerBlock = 110);
};

} // namespace AiAgent
