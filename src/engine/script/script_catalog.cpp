#include "builder/script/host_profile.hpp"
#include "builder/script/language.hpp"

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace builder::script {
namespace {

int compareAsciiCaseInsensitive(std::string_view left, std::string_view right) {
    const std::size_t common = left.size() < right.size() ? left.size() : right.size();
    for (std::size_t i = 0; i < common; ++i) {
        unsigned char a = static_cast<unsigned char>(left[i]);
        unsigned char b = static_cast<unsigned char>(right[i]);
        if (a >= 'A' && a <= 'Z') {
            a = static_cast<unsigned char>(a - 'A' + 'a');
        }
        if (b >= 'A' && b <= 'Z') {
            b = static_cast<unsigned char>(b - 'A' + 'a');
        }
        if (a != b) {
            return a < b ? -1 : 1;
        }
    }
    if (left.size() == right.size()) {
        return 0;
    }
    return left.size() < right.size() ? -1 : 1;
}

// The catalog order must not depend on how a standard library orders
// comparator-equivalent elements; break ties bytewise.
void sortCatalogEntries(std::vector<CatalogEntry>* entries) {
    std::stable_sort(entries->begin(), entries->end(),
                     [](const CatalogEntry& left, const CatalogEntry& right) {
                         const int leftPriority = engine::completionKindPriority(left.kind);
                         const int rightPriority = engine::completionKindPriority(right.kind);
                         if (leftPriority != rightPriority) {
                             return leftPriority < rightPriority;
                         }
                         const int compared =
                             compareAsciiCaseInsensitive(left.insertText, right.insertText);
                         if (compared != 0) {
                             return compared < 0;
                         }
                         return left.insertText < right.insertText;
                     });
}

CatalogEntry entryFromRow(const std::string& row) {
    CatalogEntry entry;
    const std::size_t first = row.find('\t');
    const std::size_t second = first == std::string::npos ? std::string::npos : row.find('\t', first + 1);
    entry.insertText = row.substr(0, first);
    if (first != std::string::npos) {
        entry.annotation = row.substr(first + 1, second == std::string::npos ? std::string::npos : second - first - 1);
    }
    if (second != std::string::npos) {
        entry.kind = row.substr(second + 1);
    }
    return entry;
}

bool sameEntry(const CatalogEntry& left, const CatalogEntry& right) {
    return left.insertText == right.insertText && left.annotation == right.annotation
        && left.kind == right.kind;
}

std::string escapedHtml(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        default: out += c; break;
        }
    }
    return out;
}

std::string_view completionName(std::string_view completionText) {
    std::string_view name = completionText;
    const std::size_t callStart = name.find('(');
    if (callStart != std::string_view::npos) {
        name = name.substr(0, callStart);
    }
    const std::size_t scopeSeparator = name.rfind("::");
    if (scopeSeparator != std::string_view::npos) {
        name = name.substr(scopeSeparator + 2);
    }
    return name;
}

std::string_view tokenName(std::string_view token) {
    if (token.size() >= 2 && token.substr(token.size() - 2) == "()") {
        token.remove_suffix(2);
    }
    return token;
}

void appendUnique(std::vector<std::string>& values, std::string_view value) {
    if (std::find(values.begin(), values.end(), value) == values.end()) {
        values.emplace_back(value);
    }
}

} // namespace

std::vector<CatalogEntry> completions(const HostProfile& profile) {
    static const char* const rows[] = {
        "@init\tIsolated worker initialization\tKeyword",
        "@endinit\tLifecycle boundary\tKeyword",
        "@release\tIsolated worker shutdown\tKeyword",
        "@endrelease\tLifecycle boundary\tKeyword",
        "@interactive\tSlider annotation\tKeyword",
        "@interactive-range()\tSlider range annotation\tKeyword",
        "checkpoint()\t→ void\tFunction",
        "cout\tScript log stream\tVariable",
        "cerr\tScript error stream\tVariable",
        "endl\tFlush script log\tConstant",
    };
    std::vector<CatalogEntry> entries;
    entries.reserve(sizeof(rows) / sizeof(rows[0]) + profile.completions.size());
    for (const char* row : rows) {
        entries.push_back(entryFromRow(row));
    }
    for (const CatalogEntry& entry : profile.completions) {
        if (isGeneratedSymbol(entry.insertText, profile)) {
            continue;
        }
        if (std::none_of(entries.begin(), entries.end(),
                         [&](const CatalogEntry& existing) { return sameEntry(existing, entry); })) {
            entries.push_back(entry);
        }
    }
    sortCatalogEntries(&entries);
    return entries;
}

std::vector<std::string> noParameterCompletions() {
    return {"checkpoint()"};
}

std::string helpHtml(std::string_view token, std::string_view /*lineText*/, const HostProfile& profile) {
    if (token == "@init" || token == "@release") {
        return "<b>Script lifecycle</b><p>Runs once in the script's persistent process: <code>@init</code> "
               "when the library is initialized, <code>@release</code> before it is unloaded. Stop and join "
               "script-created threads in <code>@release</code>.</p>";
    }
    if (token == "checkpoint" || token == "checkpoint()") {
        return "<b>void checkpoint(const char* label = nullptr)</b><p>Logs total and delta time for the "
               "current invocation. Overload: <code>checkpoint(const std::string&amp;)</code>.</p>";
    }
    if (token == "cout" || token == "cerr" || token == "endl") {
        return "<b>cout / cerr / endl</b><p>Buffer normal and error script log text; append <code>endl</code> "
               "to flush it to the log callback.</p>";
    }
    const std::string_view tokenStripped = tokenName(token);
    for (const CatalogEntry& entry : profile.completions) {
        if (entry.insertText != token && completionName(entry.insertText) != tokenStripped) {
            continue;
        }
        std::string html = "<b>" + escapedHtml(entry.insertText) + "</b>";
        if (!entry.annotation.empty()) {
            html += "<p>" + escapedHtml(entry.annotation) + "</p>";
        }
        return html;
    }
    return {};
}

std::string referenceText(const HostProfile& profile) {
    std::string text = R"REF(Return only script source: do not write `main()`, `process_script()`, exported callbacks, or another wrapper function.

[Execution Contract]
- Script code is inserted inside a generated function or lifecycle coroutine. User `#include` directives are hoisted automatically.
- Without lifecycle markers, the whole script runs once for every invocation.
- Lifecycle markers are standalone, lowercase lines. `@init` ... `@endinit` runs once when the script is loaded. `@release` ... `@endrelease` runs once before unload; it may be used alone or after `@endinit`. No code is allowed after `@endrelease`.
- Declarations/includes before `@init` and objects created inside it remain alive across invocations and are visible to `@release`. Code between `@endinit` and `@release` is the invocation body.
- `@init` must return promptly. If it starts a worker, `@release` must signal it to stop and join it before returning.
- The host's input variable and functions are available only inside the invocation body, not in the prelude, `@init` or `@release` unless the host profile says otherwise.
- `checkpoint(const char* label = nullptr)` and `checkpoint(const std::string&)` log total and delta time for the current invocation.
- `cout`/`cerr` buffer normal/error script-console text; append `endl` to flush (`std::cout`, `std::cerr`, and `std::endl` are also accepted).
- Interactive parameters: append `// @interactive` or `// @interactive-range(min, max)` to an `int`, `double`, `float`, or `bool` declaration.
)REF";
    if (!profile.reference.empty()) {
        if (!text.empty() && text.back() != '\n') {
            text += '\n';
        }
        text += profile.reference;
    }
    return text;
}

Dialect dialect(const HostProfile& profile) {
    // Worker containment changes execution, not the marker grammar.
    // Colors stay with the editor theme; roles name the theme tokens.
    Dialect result;
    result.editing.blockMarkers = {
        {"@init", "@endinit", "script.lifecycle.init"},
        {"@release", "@endrelease", "script.lifecycle.release"}};
    result.editing.emphasizedCalls = {"checkpoint"};
    for (const std::string& call : profile.emphasizedCalls) {
        appendUnique(result.editing.emphasizedCalls, call);
    }
    result.editing.emphasizedCallRole = "script.call.emphasized";

    CommentDirective interactive;
    interactive.token = "@interactive";
    interactive.highlightPattern = "@interactive(?:-range)?(?:\\([^)]*\\))?";
    interactive.argumentPrefix = "@interactive-range(";
    interactive.tabExpansion = "-range()";
    interactive.tabExpansionCursorOffset = -1;
    result.editing.commentDirectives = {interactive};
    result.editing.noParameterCompletions = noParameterCompletions();
    return result;
}

} // namespace builder::script
