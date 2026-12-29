#include "script/script_internal.hpp"

#include "builder/script/host_profile.hpp"
#include "builder/script/language.hpp"

#include <cstdio>
#include <filesystem>
#include <system_error>

namespace builder::script::document {
namespace {

bool endsWithCaseInsensitive(std::string_view text, std::string_view suffix) {
    if (text.size() < suffix.size()) {
        return false;
    }
    const std::string_view tail = text.substr(text.size() - suffix.size());
    for (std::size_t i = 0; i < tail.size(); ++i) {
        char a = tail[i];
        char b = suffix[i];
        if (a >= 'A' && a <= 'Z') {
            a = static_cast<char>(a - 'A' + 'a');
        }
        if (b >= 'A' && b <= 'Z') {
            b = static_cast<char>(b - 'A' + 'a');
        }
        if (a != b) {
            return false;
        }
    }
    return true;
}

} // namespace

std::string_view extension() {
    return "pgscript";
}

std::string_view dottedExtension() {
    return ".pgscript";
}

std::string fileFilter() {
    return "Playground Script (*.pgscript)";
}

std::string defaultTemplate(const HostProfile& profile) {
    if (!profile.scriptTemplate.empty()) {
        return profile.scriptTemplate;
    }
    return "// Script Template\n\n"
           "@init\n"
           "    // Optional one-time setup after the script library is loaded.\n"
           "@endinit\n\n"
           "// Per-invocation code runs here.\n\n"
           "@release\n"
           "    // Optional cleanup before the script library is unloaded.\n"
           "@endrelease\n";
}

std::string newScriptTemplate(const HostProfile& profile) {
    if (!profile.scriptTemplate.empty()) {
        return profile.scriptTemplate;
    }
    return "// Script\n\n"
           "@init\n"
           "    // Optional one-time setup after the script library is loaded.\n"
           "@endinit\n\n"
           "// Per-invocation code runs here.\n\n"
           "@release\n"
           "    // Optional cleanup before the script library is unloaded.\n"
           "@endrelease\n";
}

std::string ensureDefaultExtension(std::string_view path) {
    if (detail::trimScriptWhitespace(path).empty()) {
        return std::string(path);
    }
    if (endsWithCaseInsensitive(path, dottedExtension())) {
        return std::string(path);
    }
    return std::string(path) + std::string(dottedExtension());
}

std::string displayBaseName(std::string_view path) {
    if (detail::trimScriptWhitespace(path).empty()) {
        return std::string(path);
    }
    // QFileInfo::fileName(): the part after the last '/' (empty when the
    // path ends with '/').
    std::string_view trimmed = path;
    const std::size_t slash = trimmed.rfind('/');
    std::string fileName(trimmed.substr(slash == std::string_view::npos ? 0 : slash + 1));
    if (endsWithCaseInsensitive(fileName, dottedExtension())) {
        fileName.resize(fileName.size() - dottedExtension().size());
    }
    return fileName;
}

bool load(const std::string& path, std::string* text, std::string* error) {
    if (detail::trimScriptWhitespace(path).empty()) {
        if (error) {
            *error = "File path is empty.";
        }
        return false;
    }

    const std::filesystem::path nativePath = detail::pathFromUtf8(path);
    std::error_code ec;
    std::FILE* file = nullptr;
    if (!std::filesystem::is_directory(nativePath, ec)) {
#if defined(_WIN32)
        if (_wfopen_s(&file, nativePath.c_str(), L"rb") != 0) {
            file = nullptr;
        }
#else
        file = std::fopen(nativePath.c_str(), "rb");
#endif
    }
    if (!file) {
        if (error) {
            *error = "Failed to open file for reading: " + path;
        }
        return false;
    }

    // stdio, because a stream reports a read error as the end of the file.
    // Saving text shortened that way would destroy the rest of the script.
    std::string contents;
    char buffer[16384];
    std::size_t count = 0;
    while ((count = std::fread(buffer, 1, sizeof(buffer), file)) > 0) {
        contents.append(buffer, count);
    }
    const bool complete = std::ferror(file) == 0;
    std::fclose(file);
    if (!complete) {
        if (error) {
            *error = "Failed to read the whole file: " + path;
        }
        return false;
    }
    // Another encoding would show replacement characters, and edits would be
    // saved into the original bytes at wrong offsets.
    if (!script::detail::isValidUtf8(contents)) {
        if (error) {
            *error = "The file is not UTF-8 text. Save it as UTF-8 and open it again: " + path;
        }
        return false;
    }
    if (text) {
        // QTextStream readAll(): a leading UTF-8 BOM is stripped and line
        // endings are normalized (CRLF becomes LF, a lone CR is dropped).
        if (contents.size() >= 3
            && static_cast<unsigned char>(contents[0]) == 0xEF
            && static_cast<unsigned char>(contents[1]) == 0xBB
            && static_cast<unsigned char>(contents[2]) == 0xBF) {
            contents.erase(0, 3);
        }
        std::string normalized;
        normalized.reserve(contents.size());
        for (std::size_t i = 0; i < contents.size(); ++i) {
            if (contents[i] == '\r') {
                if (i + 1 < contents.size() && contents[i + 1] == '\n') {
                    normalized += '\n';
                    ++i;
                }
                continue;
            }
            normalized += contents[i];
        }
        *text = std::move(normalized);
    }
    return true;
}

} // namespace builder::script::document
