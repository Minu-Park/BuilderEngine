// '.' / '->' member-access resolver for the script dialect (#1059).
#include "builder/script/language.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace builder::script {
namespace {

bool isIdentifierByte(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

bool isBlank(char c) noexcept { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

std::size_t skipBlanks(std::string_view s, std::size_t i) noexcept {
    while (i < s.size() && isBlank(s[i])) ++i;
    return i;
}

// Parses a declarator after a member-access type ending at `i`:
// [*|&] identifier followed by ';', '=', '{', ')' or (inside a parameter
// list) ','. Returns the kind, or Unknown when it is not such a declaration.
engine::MemberAccessKind declaratorKind(std::string_view code, std::size_t typeStart, std::size_t i,
                                        std::string_view identifier) {
    using engine::MemberAccessKind;
    i = skipBlanks(code, i);
    MemberAccessKind kind = MemberAccessKind::Value;
    if (i < code.size() && code[i] == '*') {
        kind = MemberAccessKind::Pointer;
        i = skipBlanks(code, i + 1);
    } else if (i < code.size() && code[i] == '&') {
        i = skipBlanks(code, i + 1);
    }
    if (code.compare(i, identifier.size(), identifier) != 0) return MemberAccessKind::Unknown;
    const std::size_t after = i + identifier.size();
    // At the scan end the name is still being typed, not declared.
    if (after >= code.size() || isIdentifierByte(code[after])) return MemberAccessKind::Unknown;
    const std::size_t next = skipBlanks(code, after);
    if (next >= code.size()) return MemberAccessKind::Unknown;
    const char c = code[next];
    if (c == ';' || c == '=' || c == '{' || c == ')') return kind;
    if (c != ',') return MemberAccessKind::Unknown;
    // A ',' is fine only in a parameter list; in `T* a, b` the kinds differ.
    int depth = 0;
    for (std::size_t k = typeStart; k-- > 0;) {
        if (code[k] == ')') ++depth;
        else if (code[k] == '(') { if (depth == 0) return kind; --depth; }
        else if (code[k] == ';' || code[k] == '{' || code[k] == '}') break;
    }
    return MemberAccessKind::Unknown;
}

} // namespace

engine::MemberAccessKind memberAccessKind(std::string_view text, std::string_view identifier, std::size_t offset) {
    using engine::MemberAccessKind;
    if (identifier.empty() || offset > text.size()) return MemberAccessKind::Unknown;
    const std::string_view code = text.substr(0, offset);
    const std::vector<std::string> types = dialect().memberAccessTypes;

    // One pass, no copy: a comment/literal state machine over code; type
    // names are matched only in code state. The last declaration wins.
    MemberAccessKind found = MemberAccessKind::Unknown;
    enum class State { Code, Line, Block, String, Char } state = State::Code;
    for (std::size_t i = 0; i < code.size(); ++i) {
        const char c = code[i];
        const char next = i + 1 < code.size() ? code[i + 1] : '\0';
        switch (state) {
        case State::Code:
            if (c == '/' && next == '/') { state = State::Line; ++i; continue; }
            if (c == '/' && next == '*') { state = State::Block; ++i; continue; }
            if (c == '"') { state = State::String; continue; }
            if (c == '\'') { state = State::Char; continue; }
            if (i > 0 && (isIdentifierByte(code[i - 1]) || code[i - 1] == ':')) continue;
            for (const std::string& type : types) {
                if (code.compare(i, type.size(), type) != 0) continue;
                const std::size_t end = i + type.size();
                if (end < code.size() && (isIdentifierByte(code[end]) || code[end] == ':')) continue;
                const MemberAccessKind kind = declaratorKind(code, i, end, identifier);
                if (kind != MemberAccessKind::Unknown) found = kind;
            }
            break;
        case State::Line:
            if (c == '\n') state = State::Code;
            break;
        case State::Block:
            if (c == '*' && next == '/') { state = State::Code; ++i; }
            break;
        case State::String:
        case State::Char:
            if (c == '\\') ++i;
            else if (c == (state == State::String ? '"' : '\'')) state = State::Code;
            else if (c == '\n') state = State::Code;  // unterminated literal ends at the line
            break;
        }
    }
    // Typing inside a comment or literal never corrects.
    return state == State::Code ? found : MemberAccessKind::Unknown;
}

engine::MemberAccessResolver memberAccessResolver() {
    return [](std::string_view text, std::string_view identifier, std::size_t offset) {
        return memberAccessKind(text, identifier, offset);
    };
}

} // namespace builder::script
