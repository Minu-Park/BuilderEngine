#include "script/script_internal.hpp"

#include "builder/script/language.hpp"
#include "builder/script/output_destination.hpp"

#include <filesystem>
#include <fstream>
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

std::string defaultTemplate() {
    return "// Native Image Script Template\n"
           "// Input: get().image()\n"
           "// Output: show(Image)\n\n"
           "@init\n"
           "    // Optional one-time setup after the script DLL is loaded.\n"
           "@endinit\n\n"
           "auto img = get().image();\n\n"
           "show(img);\n\n"
           "@release\n"
           "    // Optional cleanup before the script DLL is unloaded.\n"
           "@endrelease\n";
}

std::string newScriptTemplate() {
    return "// Native Image Script\n"
           "// Input: get().image()\n"
           "// Output: show(Image)\n\n"
           "@init\n"
           "    // Optional one-time setup after the script DLL is loaded.\n"
           "@endinit\n\n"
           "auto img = get().image();\n\n"
           "show(img);\n\n"
           "@release\n"
           "    // Optional cleanup before the script DLL is unloaded.\n"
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

    std::error_code ec;
    const bool isDirectory = std::filesystem::is_directory(detail::pathFromUtf8(path), ec);
    std::ifstream file(detail::pathFromUtf8(path), std::ios::binary);
    if (isDirectory || !file) {
        if (error) {
            *error = "Failed to open file for reading: " + path;
        }
        return false;
    }

    const std::uintmax_t size = std::filesystem::is_regular_file(detail::pathFromUtf8(path), ec)
        ? std::filesystem::file_size(detail::pathFromUtf8(path), ec)
        : 0;
    const std::uintmax_t expected = ec ? 0 : size;

    std::string contents((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    // A read error can look like the end of the file; saving the shortened
    // text would then destroy the rest of the script.
    if (file.bad() || contents.size() < expected) {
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
