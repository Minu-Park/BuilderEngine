// Toolchain tests: std-only TU against the public API (no Qt, no
// QCoreApplication), linking BuilderEngine::Engine. The registry and compile
// plan cases port the legacy CodeEditor tests (docs/provenance.md); the
// fingerprint, change-handler, real-compile and cancellation cases cover the
// new contract behaviour.
#include "builder/engine/toolchain.hpp"
#include "test_support.hpp"

#include <algorithm>
#include <iostream>
#include <sstream>

#if defined(BUILDER_ENGINE_TOOLCHAIN_ARCHIVE_DIR)
#include <dlfcn.h>
#endif

using namespace builder::engine;
namespace fs = std::filesystem;

namespace {

bool contains(const std::string& haystack, const std::string& needle) {
    return haystack.find(needle) != std::string::npos;
}

bool containsArg(const std::vector<std::string>& args, const std::string& needle) {
    return std::find(args.begin(), args.end(), needle) != args.end();
}

std::size_t countArg(const std::vector<std::string>& args, const std::string& needle) {
    return static_cast<std::size_t>(std::count(args.begin(), args.end(), needle));
}

bool endsWith(const std::string& text, const std::string& suffix) {
    return text.size() >= suffix.size()
        && text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool startsWith(const std::string& text, const std::string& prefix) {
    return text.size() >= prefix.size() && text.compare(0, prefix.size(), prefix) == 0;
}

// ASCII temp dir (the unicode one is reserved for the real-compile cases).
fs::path makeTempDir(const char* tag) {
    const fs::path dir = fs::temp_directory_path()
        / ("builder-toolchain-" + std::string(tag) + "-" + std::to_string(currentProcessIdForTests()));
    removeTempDir(dir);
    fs::create_directories(dir);
    return dir;
}

void createEmptyFile(const fs::path& path) {
    writeFile(path, "");
}

Library makeLibrary(const fs::path& root) {
    Library library;
    library.id = "Demo";
    library.displayName = "Demo";
    library.includeDir = utf8Path(root);
    library.libraryDir = utf8Path(root);
    return library;
}

// Creates the platform link/runtime files for a one-library fixture and
// returns the library entry referencing them.
Library makePortableLibrary(const fs::path& root, const char* id, const char* name) {
    const fs::path includeDir = root / "include";
    const fs::path libraryDir = root / "lib";
    const fs::path runtimeDir = root / "bin";
    fs::create_directories(includeDir);
    fs::create_directories(libraryDir);
    fs::create_directories(runtimeDir);
    writeFile(includeDir / "demo.h", "#pragma once\n");
#if defined(_WIN32)
    createEmptyFile(libraryDir / "demo.lib");
    createEmptyFile(runtimeDir / "demo.dll");
#elif defined(__APPLE__)
    createEmptyFile(libraryDir / "libdemo.dylib");
#else
    createEmptyFile(libraryDir / "libdemo.so");
#endif
    Library library;
    library.id = id;
    library.displayName = name;
    library.includeDir = utf8Path(includeDir);
    library.libraryDir = utf8Path(libraryDir);
    library.runtimeDir = utf8Path(runtimeDir);
    library.libraries = {"demo"};
    library.signatureHeaders = {"demo.h"};
    return library;
}

void registryReportsFailedWrites() {
    const fs::path dir = makeTempDir("write-failure");
    const fs::path blocker = dir / "not-a-directory";
    { std::ofstream(blocker) << "file"; }
    const Library library = makePortableLibrary(dir, "Demo", "Demo Library");

    LibraryRegistry registry(utf8Path(blocker / "editor.ini"));
    registry.addOrUpdate(library);
    CHECK(contains(registry.saveError(), "editor.ini"));
    CHECK(registry.isAvailable("Demo")); // memory keeps the entry

    // The next successful write clears the reason.
    fs::remove(blocker);
    fs::create_directories(blocker);
    registry.save();
    CHECK(registry.saveError().empty());
    CHECK(LibraryRegistry(utf8Path(blocker / "editor.ini")).library("Demo").has_value());

    LibraryRegistry inMemory;
    inMemory.addOrUpdate(library);
    CHECK(inMemory.saveError().empty());
    fs::remove_all(dir);
}

void registryPersistsConfiguredEntries() {
    const fs::path dir = makeTempDir("persist");
    const fs::path settingsPath = dir / "editor.ini";
    const Library library = makePortableLibrary(dir, "Demo", "Demo Library");

    {
        LibraryRegistry registry(utf8Path(settingsPath));
        CHECK(registry.settingsFilePath() == utf8Path(settingsPath));
        registry.addOrUpdate(library);
        CHECK(registry.isAvailable("Demo"));
    }

    // The INI keys are the BuilderEngine ones. QSettings' INI writer puts
    // the first key component in a [BuilderEngine] section and flattens the
    // remaining '/'-separated components with '\'
    // (e.g. BuilderEngine/Libraries/Demo/DisplayName -> Libraries\Demo\DisplayName).
    const std::string text = readFile(settingsPath);
    CHECK(contains(text, "[BuilderEngine]"));
    CHECK(!contains(text, "[CodeEditor]"));
    CHECK(contains(text, "Libraries\\List="));
    CHECK(contains(text, "Libraries\\Demo\\DisplayName=Demo Library"));
    CHECK(contains(text, "Libraries\\Demo\\IncludeDir="));
    CHECK(contains(text, "Libraries\\Demo\\LibraryDir="));
    CHECK(contains(text, "Libraries\\Demo\\RuntimeDir="));
    CHECK(contains(text, "Libraries\\Demo\\Libraries=demo"));
    CHECK(contains(text, "Libraries\\Demo\\SignatureHeaders=demo.h"));
    CHECK(!contains(text, "RuntimeLibraries"));

    LibraryRegistry reloaded(utf8Path(settingsPath));
    const auto restored = reloaded.library("Demo");
    CHECK(restored.has_value());
    if (restored) {
        CHECK(restored->displayName == "Demo Library");
        CHECK(restored->includeDir == library.includeDir);
        CHECK(restored->libraryDir == library.libraryDir);
        CHECK(restored->runtimeDir == library.runtimeDir);
        CHECK(restored->libraries == library.libraries);
        CHECK(restored->signatureHeaders == library.signatureHeaders);
        CHECK(restored->available);
    }
    CHECK(reloaded.libraryIds() == std::vector<std::string>{"Demo"});

    // Last browse directory persists under the BuilderEngine key without a revision.
    const std::uint64_t before = reloaded.revision();
    reloaded.setLastBrowseDirectory(utf8Path(dir / "somewhere" / ".." / "target"));
    CHECK(reloaded.revision() == before);
    CHECK(!reloaded.lastBrowseDirectory().empty());
    CHECK(contains(readFile(settingsPath), "[BuilderEngine]"));
    CHECK(contains(readFile(settingsPath), "LastBrowseDirectory="));

    fs::remove_all(dir);
}

void registryIgnoresPredecessorKeys() {
    const fs::path dir = makeTempDir("predecessor");
    const fs::path settingsPath = dir / "editor.ini";
    writeFile(settingsPath,
              "[RuntimeLibraries]\n"
              "List=Old\n"
              "\n"
              "[RuntimeLibraries/Old]\n"
              "DisplayName=Old\n");

    LibraryRegistry registry(utf8Path(settingsPath));
    CHECK(registry.libraryIds().empty());
    CHECK(!registry.library("Old").has_value());

    // The canonical key now exists (loadDefaults persisted the empty
    // registry under the BuilderEngine keys).
    const std::string text = readFile(settingsPath);
    CHECK(contains(text, "[BuilderEngine]"));
    CHECK(contains(text, "Libraries\\List="));

    // The legacy CodeEditor keys are neither read nor migrated: a settings
    // file written with only the old keys loads as an empty registry with
    // no last-browse directory, and the old section is left untouched.
    const fs::path legacySettingsPath = dir / "legacy.ini";
    writeFile(legacySettingsPath,
              "[CodeEditor]\n"
              "Libraries\\List=Demo\n"
              "Libraries\\Demo\\DisplayName=Demo Library\n"
              "LastBrowseDirectory=/old/browse\n");
    LibraryRegistry legacyRegistry(utf8Path(legacySettingsPath));
    CHECK(legacyRegistry.libraryIds().empty());
    CHECK(!legacyRegistry.library("Demo").has_value());
    CHECK(legacyRegistry.lastBrowseDirectory().empty());
    const std::string legacyText = readFile(legacySettingsPath);
    CHECK(contains(legacyText, "[BuilderEngine]"));
    CHECK(contains(legacyText, "[CodeEditor]")); // old keys stay, unmigrated
    CHECK(contains(legacyText, "DisplayName=Demo Library"));

    fs::remove_all(dir);
}

void registryWithoutSettingsPathRemainsInMemory() {
    const fs::path dir = makeTempDir("memory");
    LibraryRegistry registry;
    CHECK(registry.settingsFilePath().empty());

    Library library = makeLibrary(dir);
    library.id = "Transient";
    registry.setLibraries({library});
    CHECK(contains(registry.libraryIds()[0], "Transient"));
    CHECK(registry.lastBrowseDirectory().empty());
    registry.setLastBrowseDirectory("/somewhere/else");
    CHECK(registry.lastBrowseDirectory().empty()); // no path: nothing persists

    // A fresh in-memory registry starts empty, and load() clears (legacy
    // initialize({}) behaviour).
    LibraryRegistry fresh;
    CHECK(fresh.libraryIds().empty());
    registry.load();
    CHECK(registry.libraryIds().empty());

    fs::remove_all(dir);
}

void registryKeepsLinkAndRuntimeSearchSeparate() {
    const fs::path scratch = makeTempDir("separate");
    const fs::path first = scratch / "first";
    const fs::path second = scratch / "second";
    fs::create_directories(first);
    fs::create_directories(second);

#if defined(_WIN32)
    const std::string secondName = "second.LiB";
    const std::string firstLinkFile = "first.lib";
    const std::string secondLinkFile = "second.LiB";
    const std::string wrongLinkFile = "libsecond-other.LiB";
#elif defined(__APPLE__)
    const std::string secondName = "second";
    const std::string firstLinkFile = "libfirst.dylib";
    const std::string secondLinkFile = "libsecond.a";
    const std::string wrongLinkFile = "libsecond.dll";
#else
    const std::string secondName = "second";
    const std::string firstLinkFile = "libfirst.so";
    const std::string secondLinkFile = "libsecond.a";
    const std::string wrongLinkFile = "libsecond.dll";
#endif
    createEmptyFile(first / firstLinkFile);
    // A matching directory in the first search location is not a binary.
    fs::create_directories(first / secondLinkFile);
    createEmptyFile(second / secondLinkFile);
    createEmptyFile(second / wrongLinkFile);

    Library library;
    library.includeDir = utf8Path(scratch);
    library.libraryDir = " " + utf8Path(first) + " | " + utf8Path(second) + " ";
    library.libraries = {"first", secondName};
#if defined(_WIN32)
    const fs::path runtime = scratch / "runtime";
    fs::create_directories(runtime);
    const std::string secondRuntimeFile = "libsecond-1.dll";
    createEmptyFile(runtime / "first-1.dll");
    createEmptyFile(runtime / secondRuntimeFile);
    library.runtimeDir = " " + utf8Path(runtime) + " ";
#else
    library.runtimeDir = utf8Path(scratch / "not-a-runtime-directory");
#endif

    {
        const auto valid = validateLibrary(library);
        if (!valid.ok) std::cerr << "unexpected validation failure: " << valid.errorDetail << "\n";
        CHECK(valid.ok);
    }

    fs::remove(second / secondLinkFile);
#if defined(_WIN32)
    fs::remove(runtime / secondRuntimeFile);
    // Neither an identically named file in a link directory nor a directory
    // in the runtime path satisfies the runtime DLL check.
    createEmptyFile(second / secondRuntimeFile);
    fs::create_directories(runtime / secondRuntimeFile);
#endif
    const auto missingLink = validateLinkLibraries(library);
    CHECK(!missingLink.ok);
    CHECK(contains(missingLink.errorDetail, ".LiB") || contains(missingLink.errorDetail, secondName)
          || contains(missingLink.errorDetail, "second"));
    CHECK(validateLibrary(library).errorDetail == missingLink.errorDetail);

    library.includeDir = utf8Path(scratch / "not-an-include-directory");
    const auto missingPath = validateLibraryPaths(library);
    CHECK(!missingPath.ok);
    CHECK(validateLibrary(library).errorDetail == missingPath.errorDetail);

    library.includeDir = utf8Path(scratch);
    createEmptyFile(second / secondLinkFile);
#if defined(_WIN32)
    const auto missingRuntime = validateRuntimeLibraries(library);
    CHECK(!missingRuntime.ok);
    CHECK(contains(missingRuntime.errorDetail, secondName));
    CHECK(missingRuntime.errorDetail != missingLink.errorDetail);
    CHECK(validateLibrary(library).errorDetail == missingRuntime.errorDetail);
#else
    CHECK(validateLibrary(library).ok);
#endif

    fs::remove_all(scratch);
}

void linkLibraryValidationNormalizesAndMatchesExactly() {
    const fs::path scratch = makeTempDir("link-exact");
    const fs::path includeDir = scratch / "include";
    const fs::path libraryDir = scratch / "lib";
    const fs::path runtimeDir = scratch / "bin";
    fs::create_directories(includeDir);
    fs::create_directories(libraryDir);
    fs::create_directories(runtimeDir);
#if defined(_WIN32)
    createEmptyFile(libraryDir / "foo.lib");
    createEmptyFile(runtimeDir / "foo.dll");
    const fs::path platformLinkFile = libraryDir / "foo.lib";
#elif defined(__APPLE__)
    createEmptyFile(libraryDir / "libfoo.dylib");
    const fs::path platformLinkFile = libraryDir / "libfoo.dylib";
#else
    createEmptyFile(libraryDir / "libfoo.so");
    const fs::path platformLinkFile = libraryDir / "libfoo.so";
#endif

    Library base;
    base.id = "Demo";
    base.displayName = "Demo";
    base.includeDir = utf8Path(includeDir);
    base.libraryDir = utf8Path(libraryDir);
    base.runtimeDir = utf8Path(runtimeDir);

    const auto validateEntry = [&](const char* entry) {
        Library library = base;
        library.libraries = {entry};
        return validateLinkLibraries(library);
    };
    const auto validateFullEntry = [&](const char* entry) {
        Library library = base;
        library.libraries = {entry};
        return validateLibrary(library);
    };

    // Exact names and the -l flag spelling denote the same link library.
    CHECK(validateEntry("foo").ok);
    CHECK(validateFullEntry("foo").ok);
    CHECK(validateEntry("-lfoo").ok);
    CHECK(validateFullEntry("-lfoo").ok);

#if defined(_WIN32)
    CHECK(validateEntry("foo.lib").ok);
    CHECK(validateEntry("-lfoo.lib").ok);
    CHECK(validateFullEntry("-lfoo.lib").ok);
    // The build passes "<name>.lib" to the linker, so a lib-prefixed file
    // satisfies only an entry that itself carries the prefix.
    createEmptyFile(libraryDir / "libbar.lib");
    createEmptyFile(runtimeDir / "libbar.dll");
    CHECK(!validateEntry("bar").ok);
    CHECK(validateEntry("libbar").ok);
    CHECK(validateFullEntry("libbar").ok);
#endif

    // A prefix of the real name is not a library the linker would find,
    // and wildcard characters in an entry are literal characters.
    const auto prefix = validateEntry("fo");
    CHECK(!prefix.ok);
    CHECK(contains(prefix.errorDetail, "fo"));
    CHECK(!validateEntry("fooo").ok);
    CHECK(!validateEntry("f*o").ok);
    CHECK(!validateEntry("f?o").ok);

#if !defined(_WIN32)
    // A symlink to the exact library file is accepted; a broken symlink
    // is not a library file.
    const fs::path target = libraryDir / "foo-target.bin";
    createEmptyFile(target);
    fs::remove(platformLinkFile);
    std::error_code ec;
    fs::create_symlink(target, platformLinkFile, ec);
    CHECK(!ec);
    CHECK(validateEntry("foo").ok);
    CHECK(validateEntry("-lfoo").ok);
    fs::remove(platformLinkFile);
    fs::create_symlink(libraryDir / "missing-target", platformLinkFile, ec);
    CHECK(!ec);
    CHECK(!validateEntry("foo").ok);
#endif

    fs::remove_all(scratch);
}

void headerOnlyLibraryIsValidWithoutLinkDirectories() {
    const fs::path scratch = makeTempDir("header-only");
    const fs::path includeDir = scratch / "include";
    fs::create_directories(includeDir);
    writeFile(includeDir / "demo.h", "#pragma once\n");

    Library headerOnly;
    headerOnly.id = "HeaderOnly";
    headerOnly.displayName = "Header Only";
    headerOnly.includeDir = utf8Path(includeDir);
    headerOnly.signatureHeaders = {"demo.h"};
    // libraries, libraryDir and runtimeDir stay empty.

    CHECK(validateLibraryPaths(headerOnly).ok);
    CHECK(validateLinkLibraries(headerOnly).ok);
    CHECK(validateRuntimeLibraries(headerOnly).ok);
    CHECK(validateLibrary(headerOnly).ok);

    // A configured-but-missing library directory is still rejected.
    headerOnly.libraryDir = utf8Path(scratch / "missing-lib");
    const auto missingLibraryDir = validateLibraryPaths(headerOnly);
    CHECK(!missingLibraryDir.ok);
    CHECK(contains(missingLibraryDir.errorDetail, "does not exist"));
    CHECK(validateLibrary(headerOnly).errorDetail == missingLibraryDir.errorDetail);
    headerOnly.libraryDir.clear();

#if defined(_WIN32)
    headerOnly.runtimeDir = utf8Path(scratch / "missing-runtime");
    const auto missingRuntimeDir = validateRuntimeLibraries(headerOnly);
    CHECK(!missingRuntimeDir.ok);
    CHECK(contains(missingRuntimeDir.errorDetail, "does not exist"));
    CHECK(validateLibrary(headerOnly).errorDetail == missingRuntimeDir.errorDetail);
    headerOnly.runtimeDir.clear();
#endif

    // With link libraries present, the empty directories are rejected again.
    Library linked = headerOnly;
    linked.libraries = {"foo"};
    const auto emptyLibraryDir = validateLibraryPaths(linked);
    CHECK(!emptyLibraryDir.ok);
    CHECK(contains(emptyLibraryDir.errorDetail, "Library directory is empty."));
#if defined(_WIN32)
    const auto emptyRuntimeDir = validateRuntimeLibraries(linked);
    CHECK(!emptyRuntimeDir.ok);
    CHECK(contains(emptyRuntimeDir.errorDetail, "Runtime directory is empty."));
#endif
    linked.libraryDir = utf8Path(scratch / "missing-lib");
    CHECK(!validateLibraryPaths(linked).ok);
    CHECK(!validateLibrary(linked).ok);

    fs::remove_all(scratch);
}

void buildArgumentsNormalizeDashL(const char* argv0) {
    const fs::path scratch = makeTempDir("link-args");
    const fs::path includeDir = scratch / "include";
    const fs::path libraryDir = scratch / "lib";
    const fs::path runtimeDir = scratch / "bin";
    fs::create_directories(includeDir);
    fs::create_directories(libraryDir);
    fs::create_directories(runtimeDir);
    writeFile(scratch / "unit.cpp", "extern \"C\" int probe() { return 0; }\n");
#if defined(_WIN32)
    createEmptyFile(libraryDir / "foo.lib");
    createEmptyFile(runtimeDir / "foo.dll");
#elif defined(__APPLE__)
    createEmptyFile(libraryDir / "libfoo.dylib");
#else
    createEmptyFile(libraryDir / "libfoo.so");
#endif

    const auto makeEntry = [&](const char* entry) {
        Library library;
        library.id = "Demo";
        library.displayName = "Demo";
        library.includeDir = utf8Path(includeDir);
        library.libraryDir = utf8Path(libraryDir);
        library.runtimeDir = utf8Path(runtimeDir);
        library.libraries = {entry};
        library.available = true;
        return library;
    };
    const auto prepareWith = [&](const Library& entry, bool msvcLike) {
        BuildEnvironment env;
        if (msvcLike) {
            env.compilerPath = "cl";
            env.compilerId = "MSVC";
            env.sharedLibrarySuffix = ".dll";
        } else {
            env.compilerPath = utf8Path(fs::absolute(pathFromUtf8(argv0)));
            env.compilerId = "Clang";
            env.sharedLibrarySuffix = ".dylib";
        }
        env.libraries = {entry};
        std::string error;
        auto plan = prepareCompile(env, {utf8Path(scratch), "unit.cpp", {}}, &error);
        CHECK(plan.has_value());
        if (!plan) std::cerr << "prepareCompile failed: " << error << "\n";
        return plan;
    };
    const auto gnuLinkArgs = [](const std::optional<CompilePlan>& plan) {
        std::vector<std::string> result;
        if (plan) {
            for (const std::string& argument : plan->arguments) {
                if (startsWith(argument, "-l")) result.push_back(argument);
            }
        }
        return result;
    };
    const auto msvcLinkArgs = [](const std::optional<CompilePlan>& plan) {
        std::vector<std::string> result;
        if (!plan) return result;
        if (plan->compilerPath == "cmd.exe") {
            std::istringstream stream(readFile(pathFromUtf8(plan->arguments.back())));
            std::string token;
            while (stream >> token) {
                if (endsWith(token, ".lib")) result.push_back(token);
            }
        } else {
            for (const std::string& argument : plan->arguments) {
                if (endsWith(argument, ".lib")) result.push_back(argument);
            }
        }
        return result;
    };

    // "-lfoo" and "foo" build the same linker arguments on both dialects.
    const auto gnuPlain = gnuLinkArgs(prepareWith(makeEntry("foo"), false));
    const auto gnuDashed = gnuLinkArgs(prepareWith(makeEntry("-lfoo"), false));
    CHECK(gnuPlain == gnuDashed);
    CHECK(gnuPlain == std::vector<std::string>{"-lfoo"});

    const auto msvcPlain = msvcLinkArgs(prepareWith(makeEntry("foo"), true));
    const auto msvcDashed = msvcLinkArgs(prepareWith(makeEntry("-lfoo"), true));
    CHECK(msvcPlain == msvcDashed);
    CHECK(msvcPlain == std::vector<std::string>{"foo.lib"});
#if defined(_WIN32)
    CHECK(msvcLinkArgs(prepareWith(makeEntry("-lfoo.lib"), true))
          == std::vector<std::string>{"foo.lib"});
#endif

    // A header-only entry (no libraries, no library directory) plans
    // without empty link-search arguments.
    Library headerOnly;
    headerOnly.id = "HeaderOnly";
    headerOnly.displayName = "Header Only";
    headerOnly.includeDir = utf8Path(includeDir);
    headerOnly.available = true;
    for (const bool msvcLike : {false, true}) {
        const auto plan = prepareWith(headerOnly, msvcLike);
        if (!plan) continue;
        if (plan->compilerPath == "cmd.exe") {
            CHECK(!contains(readFile(pathFromUtf8(plan->arguments.back())), "/LIBPATH:"));
            continue;
        }
        for (const std::string& argument : plan->arguments) {
            CHECK(argument != "-L");
            CHECK(!startsWith(argument, "-Wl,-rpath,"));
            CHECK(!startsWith(argument, "/LIBPATH:"));
        }
    }

    fs::remove_all(scratch);
}

void compilePlanUsesCompilerSpecificStandardFlag(const char* argv0) {
    const fs::path scratch = makeTempDir("plan");
    const fs::path sourcePath = scratch / "unit.cpp";
    writeFile(sourcePath, "extern \"C\" int probe() { return 0; }\n");

    CompileRequest request;
    request.scratchDir = utf8Path(scratch);
    request.sourceFileName = "unit.cpp";
    request.extraIncludeDirs = {utf8Path(scratch), utf8Path(scratch)};

    // GNU-like plan. `prepare` only validates that the path is executable; the
    // plan is not launched here. Reuse this test binary so the contract is
    // portable across hosts without assuming /usr/bin/c++.
    BuildEnvironment gnuLike;
    gnuLike.compilerPath = utf8Path(fs::absolute(pathFromUtf8(argv0)));
    gnuLike.compilerId = "Clang";
    gnuLike.sharedLibrarySuffix = ".dylib";
    gnuLike.extraIncludeDirs = {utf8Path(scratch)};

    std::string error;
    const auto gnuPlan = prepareCompile(gnuLike, request, &error);
    CHECK(gnuPlan.has_value());
    if (!error.empty()) std::cerr << "gnu plan error: " << error << "\n";
    if (gnuPlan) {
        CHECK(containsArg(gnuPlan->arguments, "-std=c++20"));
        CHECK(!containsArg(gnuPlan->arguments, "-std:c++20"));
        CHECK(containsArg(gnuPlan->arguments, "-fvisibility=hidden"));
        CHECK(containsArg(gnuPlan->arguments, "-fvisibility-inlines-hidden"));
        CHECK(countArg(gnuPlan->arguments, "-I" + utf8Path(scratch)) == 1);
        CHECK(startsWith(gnuPlan->outputFileName, "libunit_"));
        CHECK(endsWith(gnuPlan->outputFileName, ".dylib"));
    }

    CompileRequest objectRequest = request;
    objectRequest.outputKind = CompileOutputKind::Object;
    const auto gnuObject = prepareCompile(gnuLike, objectRequest, &error);
    CHECK(gnuObject.has_value());
    if (gnuObject) {
        CHECK(endsWith(gnuObject->outputFileName, ".o"));
        CHECK(containsArg(gnuObject->arguments, "-c"));
        CHECK(!containsArg(gnuObject->arguments, "-shared"));
        CHECK(containsArg(gnuObject->arguments, "-std=c++20"));
        CHECK(containsArg(gnuObject->arguments, "-fvisibility=hidden"));
        CHECK(containsArg(gnuObject->arguments, "-fvisibility-inlines-hidden"));
        CHECK(countArg(gnuObject->arguments, "-I" + utf8Path(scratch)) == 1);
    }

    CompileRequest linkedRequest = request;
    linkedRequest.objectFiles = {"first.o", "second.o"};
    const auto gnuLinked = prepareCompile(gnuLike, linkedRequest, &error);
    CHECK(gnuLinked.has_value());
    if (gnuLinked) {
        CHECK(containsArg(gnuLinked->arguments, "first.o"));
        CHECK(containsArg(gnuLinked->arguments, "second.o"));
    }

    // MSVC-like plan (cl.exe through the vcvars batch when one is found; the
    // standard flag then lives in the batch file, not the plan arguments).
    BuildEnvironment msvcLike;
    msvcLike.compilerPath = "cl";
    msvcLike.compilerId = "MSVC";
    msvcLike.sharedLibrarySuffix = ".dll";

    const auto msvcPlan = prepareCompile(msvcLike, request, &error);
    CHECK(msvcPlan.has_value());
    if (msvcPlan) {
        if (msvcPlan->compilerPath == "cmd.exe") {
            const std::string batch = readFile(pathFromUtf8(msvcPlan->arguments.back()));
            CHECK(contains(batch, "/std:c++20"));
        } else {
            CHECK(containsArg(msvcPlan->arguments, "/std:c++20"));
        }
        CHECK(startsWith(msvcPlan->outputFileName, "unit_"));
        CHECK(endsWith(msvcPlan->outputFileName, ".dll"));
    }
    const auto msvcObject = prepareCompile(msvcLike, objectRequest, &error);
    CHECK(msvcObject.has_value());
    if (msvcObject) {
        CHECK(endsWith(msvcObject->outputFileName, ".obj"));
        CHECK(!containsArg(msvcObject->arguments, "/LD"));
        if (msvcObject->compilerPath == "cmd.exe") {
            const std::string batch = readFile(pathFromUtf8(msvcObject->arguments.back()));
            CHECK(contains(batch, "/c"));
            CHECK(contains(batch, "/Fo"));
        } else {
            CHECK(containsArg(msvcObject->arguments, "/c"));
            bool sawFo = false;
            for (const std::string& argument : msvcObject->arguments)
                sawFo = sawFo || startsWith(argument, "/Fo");
            CHECK(sawFo);
        }
    }
    const auto msvcLinked = prepareCompile(msvcLike, linkedRequest, &error);
    CHECK(msvcLinked.has_value());
    if (msvcLinked) {
        if (msvcLinked->compilerPath == "cmd.exe") {
            const std::string batch = readFile(pathFromUtf8(msvcLinked->arguments.back()));
            CHECK(contains(batch, "first.o"));
            CHECK(contains(batch, "second.o"));
        } else {
            CHECK(containsArg(msvcLinked->arguments, "first.o"));
            CHECK(containsArg(msvcLinked->arguments, "second.o"));
        }
    }

    // clang-cl takes the MSVC argument dialect plus the Windows SDK wiring.
    BuildEnvironment clangClLike;
    clangClLike.compilerPath = "clang-cl.exe";
    clangClLike.compilerId = "Clang";
    clangClLike.sharedLibrarySuffix = ".dll";
    clangClLike.systemIncludeDirs = {utf8Path(scratch)};
    clangClLike.systemLibDirs = {utf8Path(scratch)};

    const auto clangClPlan = prepareCompile(clangClLike, request, &error);
    CHECK(clangClPlan.has_value());
    if (clangClPlan) {
        CHECK(containsArg(clangClPlan->arguments, "/std:c++20"));
#if defined(_WIN32)
        CHECK(containsArg(clangClPlan->arguments, "-fuse-ld=lld"));
        CHECK(containsArg(clangClPlan->arguments, "-imsvc"));
        CHECK(containsArg(clangClPlan->arguments, "/LIBPATH:" + utf8Path(scratch)));
#endif
    }

    fs::remove_all(scratch);
}

void toolPathsDoNotAssumeConsumerLayout(const char* argv0) {
    const fs::path dir = makeTempDir("toolpaths");
    // The host passes the compiler path explicitly, even with spaces in it.
    const fs::path compiler = dir / "consumer compiler.exe";
    std::error_code ec;
    fs::copy_file(pathFromUtf8(argv0), compiler, ec);
    CHECK(!ec);

    LibraryRegistry registry;
    ToolPaths tools;
    tools.compiler = utf8Path(compiler);
    tools.languageServer = utf8Path(dir / "language server.exe");
    tools.windowsSdk = utf8Path(dir / "SDK packages");

    const BuildEnvironment env = detectBuildEnvironment(tools, ToolchainDefaults{}, registry);
    CHECK(env.compilerPath == tools.compiler);
    CHECK(env.validationError().empty());

    // With nothing configured, discovery follows PATH/platform candidates; it
    // never points into the consumer/test layout above.
    const BuildEnvironment discovered = detectBuildEnvironment(ToolPaths{}, ToolchainDefaults{}, registry);
    CHECK(!discovered.compilerPath.empty());
    CHECK(discovered.compilerPath != tools.compiler);
    CHECK(!contains(discovered.compilerPath, utf8Path(dir)));

    // Missing-toolchain guidance is neutral unless the host supplies its own
    // install route through the hint.
    const WindowsToolchain missing;
    const std::string neutral = windowsToolchainError(missing, ToolPaths{});
    CHECK(contains(neutral, "Windows SDK C++ headers and libraries"));
    CHECK(contains(neutral, "visualstudio.microsoft.com"));
    CHECK(!contains(neutral, "application setup"));

    ToolPaths hinted;
    hinted.toolchainInstallHint = "Install them from the consumer's maintenance menu.";
    const std::string hintedError = windowsToolchainError(missing, hinted);
    CHECK(endsWith(hintedError, hinted.toolchainInstallHint));
    CHECK(!contains(hintedError, "visualstudio.microsoft.com"));

    fs::remove_all(dir);
}

// The incomplete-toolchain decision, exercised on every platform through
// windowsToolchainError(WindowsToolchain, ToolPaths) and through a
// hand-assembled clang-cl BuildEnvironment. hasMsvc()/hasSdk() stat real
// directories, so the fixtures create the directories they name.
void clangClToolchainErrorDecision() {
    const fs::path dir = makeTempDir("toolchain-error");
    const fs::path msvcInclude = dir / "msvc-include";
    const fs::path msvcLib = dir / "msvc-lib";
    const fs::path sdkUcrtInclude = dir / "sdk-ucrt-include";
    const fs::path sdkUmInclude = dir / "sdk-um-include";
    const fs::path sdkSharedInclude = dir / "sdk-shared-include";
    const fs::path sdkUcrtLib = dir / "sdk-ucrt-lib";
    const fs::path sdkUmLib = dir / "sdk-um-lib";
    for (const fs::path& path : {msvcInclude, msvcLib, sdkUcrtInclude, sdkUmInclude,
                                 sdkSharedInclude, sdkUcrtLib, sdkUmLib}) {
        fs::create_directories(path);
    }

    const auto makeSdkFields = [&](WindowsToolchain& toolchain) {
        toolchain.sdkUcrtIncludeDir = utf8Path(sdkUcrtInclude);
        toolchain.sdkUmIncludeDir = utf8Path(sdkUmInclude);
        toolchain.sdkSharedIncludeDir = utf8Path(sdkSharedInclude);
        toolchain.sdkUcrtLibDir = utf8Path(sdkUcrtLib);
        toolchain.sdkUmLibDir = utf8Path(sdkUmLib);
    };
    const auto makeToolchain = [&](bool msvc, bool sdk) {
        WindowsToolchain toolchain;
        if (msvc) {
            toolchain.msvcIncludeDir = utf8Path(msvcInclude);
            toolchain.msvcLibDir = utf8Path(msvcLib);
        }
        if (sdk) {
            makeSdkFields(toolchain);
        }
        return toolchain;
    };

    ToolPaths hinted;
    hinted.toolchainInstallHint = "Install them from Help > Install Optional Features.";

    // SDK only: exactly the MSVC component is named missing, with the hint.
    const WindowsToolchain sdkOnly = makeToolchain(false, true);
    CHECK(sdkOnly.hasSdk());
    CHECK(!sdkOnly.hasMsvc());
    CHECK(!sdkOnly.isComplete());
    const std::string sdkOnlyError = windowsToolchainError(sdkOnly, hinted);
    CHECK(contains(sdkOnlyError, "MSVC v143"));
    CHECK(!contains(sdkOnlyError, "Windows SDK C++ headers and libraries"));
    CHECK(endsWith(sdkOnlyError, hinted.toolchainInstallHint));
    CHECK(!contains(sdkOnlyError, "visualstudio.microsoft.com"));

    // MSVC only: exactly the Windows SDK is named missing.
    const WindowsToolchain msvcOnly = makeToolchain(true, false);
    CHECK(msvcOnly.hasMsvc());
    CHECK(!msvcOnly.hasSdk());
    CHECK(!msvcOnly.isComplete());
    const std::string msvcOnlyError = windowsToolchainError(msvcOnly, hinted);
    CHECK(contains(msvcOnlyError, "Windows SDK C++ headers and libraries"));
    CHECK(!contains(msvcOnlyError, "MSVC v143"));
    CHECK(endsWith(msvcOnlyError, hinted.toolchainInstallHint));

    // Both missing: both components are named.
    const std::string bothMissingError = windowsToolchainError(WindowsToolchain{}, hinted);
    CHECK(contains(bothMissingError, "MSVC v143"));
    CHECK(contains(bothMissingError, "Windows SDK C++ headers and libraries"));
    CHECK(endsWith(bothMissingError, hinted.toolchainInstallHint));

    // Complete (both include and lib directories present): no error.
    const WindowsToolchain complete = makeToolchain(true, true);
    CHECK(complete.hasMsvc());
    CHECK(complete.hasSdk());
    CHECK(complete.isComplete());
    CHECK(windowsToolchainError(complete, hinted).empty());
    CHECK(windowsToolchainError(complete, ToolPaths{}).empty());

    // Completeness needs lib directories as well as include directories.
    WindowsToolchain msvcNoLib = makeToolchain(false, true);
    msvcNoLib.msvcIncludeDir = utf8Path(msvcInclude);
    msvcNoLib.msvcLibDir = utf8Path(dir / "msvc-lib-missing");
    CHECK(!msvcNoLib.hasMsvc());
    CHECK(!msvcNoLib.isComplete());
    const std::string msvcNoLibError = windowsToolchainError(msvcNoLib, hinted);
    CHECK(contains(msvcNoLibError, "MSVC v143"));
    CHECK(!contains(msvcNoLibError, "Windows SDK C++ headers and libraries"));

    WindowsToolchain sdkNoLib = makeToolchain(true, false);
    makeSdkFields(sdkNoLib);
    sdkNoLib.sdkUmLibDir = utf8Path(dir / "sdk-um-lib-missing");
    CHECK(!sdkNoLib.hasSdk());
    CHECK(!sdkNoLib.isComplete());
    const std::string sdkNoLibError = windowsToolchainError(sdkNoLib, hinted);
    CHECK(contains(sdkNoLibError, "Windows SDK C++ headers and libraries"));
    CHECK(!contains(sdkNoLibError, "MSVC v143"));

    // Directories in the app-local SDK NuGet layout, once detection assigns
    // them (step 3 of detectWindowsToolchain), count as a complete SDK.
    const fs::path appLocalVersion = dir / "windows-sdk" / "10.0.26100.8249";
    const fs::path appLocalInclude = appLocalVersion / "base" / "c" / "Include" / "10.0.26100.0";
    const fs::path appLocalUcrtLib = appLocalVersion / "x64" / "c" / "ucrt" / "x64";
    const fs::path appLocalUmLib = appLocalVersion / "x64" / "c" / "um" / "x64";
    for (const fs::path& path : {appLocalInclude / "ucrt", appLocalInclude / "um",
                                 appLocalInclude / "shared", appLocalUcrtLib, appLocalUmLib}) {
        fs::create_directories(path);
    }
    WindowsToolchain appLocalSdk = makeToolchain(true, false);
    appLocalSdk.sdkUcrtIncludeDir = utf8Path(appLocalInclude / "ucrt");
    appLocalSdk.sdkUmIncludeDir = utf8Path(appLocalInclude / "um");
    appLocalSdk.sdkSharedIncludeDir = utf8Path(appLocalInclude / "shared");
    appLocalSdk.sdkUcrtLibDir = utf8Path(appLocalUcrtLib);
    appLocalSdk.sdkUmLibDir = utf8Path(appLocalUmLib);
    CHECK(appLocalSdk.hasSdk());
    CHECK(appLocalSdk.isComplete());
    CHECK(windowsToolchainError(appLocalSdk, hinted).empty());

    // A detected clang-cl environment with toolchainError set reports exactly
    // that text, even with a partial directory list and a broken library:
    // the stored error wins over both, after the compiler path checks.
    BuildEnvironment partial;
    partial.compilerPath = "clang-cl.exe";
    partial.compilerId = "Clang";
    partial.sharedLibrarySuffix = ".dll";
    partial.systemIncludeDirs = {utf8Path(sdkUcrtInclude)};

    BuildEnvironment env = partial;
    env.toolchainError = sdkOnlyError;
    Library broken;
    broken.id = "Broken";
    broken.displayName = "Broken";
    broken.includeDir = utf8Path(dir / "missing-include");
    broken.libraries = {"missing"};
    broken.available = true;
    env.libraries = {broken};
    CHECK(env.validationError() == sdkOnlyError);

    BuildEnvironment noCompiler = env;
    noCompiler.compilerPath.clear();
    CHECK(noCompiler.validationError() == "Compiler path is empty.");

    BuildEnvironment noIncludes = env;
    noIncludes.systemIncludeDirs.clear();
    noIncludes.libraries.clear();
    CHECK(noIncludes.validationError() == sdkOnlyError);

    // Empty toolchainError with include directories present: no toolchain
    // error. Hand-assembled with no include directories either: the fixed
    // generic fallback message.
    BuildEnvironment handAssembled = partial;
    CHECK(handAssembled.validationError().empty());
    handAssembled.systemIncludeDirs.clear();
    CHECK(handAssembled.validationError()
          == "Windows SDK or MSVC toolchain not found. Install Visual Studio Build Tools.");

    // toolchainError alone does not change compiler output, so it stays out
    // of the fingerprint; gaining the missing directories does change it.
    BuildEnvironment withError = partial;
    withError.toolchainError = sdkOnlyError;
    CHECK(environmentFingerprint(withError) == environmentFingerprint(partial));
    BuildEnvironment repaired = partial;
    repaired.systemIncludeDirs = complete.includeDirectories();
    repaired.systemLibDirs = complete.libraryDirectories();
    repaired.processEnvironment = complete.environment();
    CHECK(!(environmentFingerprint(repaired) == environmentFingerprint(partial)));

    fs::remove_all(dir);
}

void changeHandlerAndRevisionFireExactlyOnRealChanges() {
    const fs::path dir = makeTempDir("handler");
    const fs::path includeDir = dir / "include";
    const fs::path libraryDir = dir / "lib";
    const fs::path runtimeDir = dir / "bin";
    fs::create_directories(includeDir);
    fs::create_directories(libraryDir);
    fs::create_directories(runtimeDir);
    writeFile(includeDir / "sig.h", "#pragma once\n");

    Library library;
    library.id = "Demo";
    library.displayName = "Demo";
    library.includeDir = utf8Path(includeDir);
    library.libraryDir = utf8Path(libraryDir);
    library.runtimeDir = utf8Path(runtimeDir);
    library.signatureHeaders = {"sig.h"};

    LibraryRegistry registry;
    int calls = 0;
    std::vector<std::string> lastChanged;
    bool lastWasWholeReplacement = false;
    registry.setChangeHandler([&](const std::vector<std::string>& changedIds) {
        ++calls;
        lastChanged = changedIds;
        lastWasWholeReplacement = changedIds.empty();
    });

    CHECK(registry.revision() == 0);
    registry.addOrUpdate(library);
    CHECK(registry.revision() == 1);
    CHECK(calls == 1);
    CHECK(lastChanged == std::vector<std::string>{"Demo"});
    CHECK(registry.isAvailable("Demo"));

    registry.addOrUpdate(library); // identical: no-op
    CHECK(registry.revision() == 1);
    CHECK(calls == 1);

    Library changed = library;
    changed.displayName = "Demo Renamed";
    registry.addOrUpdate(changed);
    CHECK(registry.revision() == 2);
    CHECK(calls == 2);
    CHECK(lastChanged == std::vector<std::string>{"Demo"});

    registry.remove("NoSuchLibrary"); // absent: no-op
    CHECK(registry.revision() == 2);
    CHECK(calls == 2);

    registry.resolveAll(); // no availability flip: no-op
    CHECK(registry.revision() == 2);
    CHECK(calls == 2);

    registry.setLibraries({changed}); // same content: no-op
    CHECK(registry.revision() == 2);
    CHECK(calls == 2);

    Library other = changed;
    other.id = "Other";
    registry.setLibraries({changed, other});
    CHECK(registry.revision() == 3);
    CHECK(calls == 3);
    CHECK(lastWasWholeReplacement);

    registry.setLibraries({changed, other}); // same again: no-op
    CHECK(registry.revision() == 3);
    CHECK(calls == 3);

    registry.clear();
    CHECK(registry.revision() == 4);
    CHECK(calls == 4);
    CHECK(lastWasWholeReplacement);
    CHECK(registry.libraryIds().empty());

    registry.clear(); // already empty: no-op
    CHECK(registry.revision() == 4);
    CHECK(calls == 4);

    // Availability flips are changes too.
    registry.addOrUpdate(library);
    CHECK(registry.revision() == 5);
    CHECK(calls == 5);
    fs::remove_all(libraryDir);
    registry.resolveAll();
    CHECK(registry.revision() == 6);
    CHECK(calls == 6);
    CHECK(lastChanged == std::vector<std::string>{"Demo"});
    CHECK(!registry.isAvailable("Demo"));
    fs::create_directories(libraryDir);
    registry.resolveAll();
    CHECK(registry.revision() == 7);
    CHECK(calls == 7);
    CHECK(registry.isAvailable("Demo"));

    // Browsing state is not an entry change (persisted registry variant).
    const fs::path settingsPath = dir / "handler.ini";
    LibraryRegistry persisted(utf8Path(settingsPath));
    int persistedCalls = 0;
    persisted.setChangeHandler([&](const std::vector<std::string>&) { ++persistedCalls; });
    persisted.setLastBrowseDirectory(utf8Path(dir));
    CHECK(persisted.revision() == 0);
    CHECK(persistedCalls == 0);
    CHECK(!persisted.lastBrowseDirectory().empty());

    fs::remove_all(dir);
}

void fingerprintIsStableAndSensitive() {
    BuildEnvironment base;
    base.compilerPath = "/opt/llvm/bin/clang++";
    base.compilerId = "Clang";
    base.sharedLibrarySuffix = ".so";
    base.extraIncludeDirs = {"/opt/project/include"};

    Library library;
    library.id = "Demo";
    library.displayName = "Demo";
    library.includeDir = "/opt/demo/include";
    library.libraryDir = "/opt/demo/lib";
    library.runtimeDir = "/opt/demo/bin";
    library.libraries = {"demo"};
    library.signatureHeaders = {"demo.h"};
    library.available = true;
    base.libraries = {library};

    const auto reference = environmentFingerprint(base);
    CHECK(environmentFingerprint(base) == reference);
    CHECK(environmentFingerprint(base, "abi-v1") == environmentFingerprint(base, "abi-v1"));
    CHECK(environmentFingerprint(base, "abi-v1").value != reference.value);

    BuildEnvironment mutated = base;

    mutated = base;
    mutated.compilerPath = "/usr/bin/clang++";
    CHECK(environmentFingerprint(mutated).value != reference.value);

    mutated = base;
    mutated.compilerId = "GNU";
    CHECK(environmentFingerprint(mutated).value != reference.value);

    mutated = base;
    mutated.libraries[0].libraryDir = "/opt/demo/other-lib";
    CHECK(environmentFingerprint(mutated).value != reference.value);

    mutated = base;
    mutated.libraries[0].libraries.push_back("extra");
    CHECK(environmentFingerprint(mutated).value != reference.value);

    mutated = base;
    mutated.libraries[0].includeDir = "/opt/demo/other-include";
    CHECK(environmentFingerprint(mutated).value != reference.value);

    mutated = base;
    Library second = library;
    second.id = "Second";
    mutated.libraries.push_back(second);
    CHECK(environmentFingerprint(mutated).value != reference.value);

    mutated = base;
    mutated.sharedLibrarySuffix = ".dylib";
    CHECK(environmentFingerprint(mutated).value != reference.value);

    mutated = base;
    mutated.extraIncludeDirs.push_back("/opt/another/include");
    CHECK(environmentFingerprint(mutated).value != reference.value);
}

void orderedLibrariesChangeHeaderSelectionAndBuildIdentity() {
    const fs::path dir = makeTempDir("library-order");
    const auto library = [&](const char* id, int value) {
        const auto include = dir / id;
        fs::create_directories(include);
        writeFile(include / "builder_order_probe.h", "#define TEST_LIBRARY_VALUE " + std::to_string(value) + "\n");
        auto entry = makeLibrary(include);
        entry.id = entry.displayName = id;
        entry.runtimeDir = entry.includeDir;
        entry.signatureHeaders = {"builder_order_probe.h"};
        entry.available = true;
        return entry;
    };

    LibraryRegistry registry;
    auto first = detectBuildEnvironment(ToolPaths{}, ToolchainDefaults{}, registry);
    first.libraries = {library("first", 11), library("second", 22)};
    auto reversed = first;
    std::reverse(reversed.libraries.begin(), reversed.libraries.end());

    const auto verifySelection = [&](const BuildEnvironment& env, int expected) {
        const auto scratch = dir / ("compile-" + std::to_string(expected));
        fs::create_directories(scratch);
        writeFile(scratch / "unit.cpp", "#include <builder_order_probe.h>\n"
                  "static_assert(TEST_LIBRARY_VALUE == " + std::to_string(expected) + ");\n");
        std::string error;
        const auto plan = prepareCompile(env, {utf8Path(scratch), "unit.cpp", {}}, &error);
        CHECK(plan.has_value());
        if (!plan) {
            std::cerr << error << "\n";
            return;
        }
        const auto result = compile(*plan, CancelToken(), std::chrono::milliseconds(120000));
        if (!result.succeeded()) std::cerr << result.error << "\n" << result.log << "\n";
        CHECK(result.succeeded());
    };
    verifySelection(first, 11);
    verifySelection(reversed, 22);
    CHECK(!(environmentFingerprint(first) == environmentFingerprint(reversed)));
    fs::remove_all(dir);
}

// Real detection + planning + compile of a shared library whose scratch
// directory contains a space, Korean text and an emoji.
void realCompileBuildsSharedLibrary() {
    const fs::path dir = unicodeTempDir("toolchain-compile");
    const fs::path src = dir / "unit.cpp";
    writeFile(src,
              "#if defined(_WIN32)\n"
              "#define EXPORT __declspec(dllexport)\n"
              "#else\n"
              "#define EXPORT __attribute__((visibility(\"default\")))\n"
              "#endif\n"
              "extern \"C\" EXPORT int probe() { return 42; }\n");

    LibraryRegistry registry;
    const BuildEnvironment env = detectBuildEnvironment(ToolPaths{}, ToolchainDefaults{}, registry);
    const std::string validation = env.validationError();
    if (!validation.empty()) std::cerr << "validation: " << validation << " (compiler: " << env.compilerPath << ")\n";
    CHECK(validation.empty());

    CompileRequest request;
    request.scratchDir = utf8Path(dir);
    request.sourceFileName = "unit.cpp";
    std::string error;
    const auto plan = prepareCompile(env, request, &error);
    CHECK(plan.has_value());
    if (!error.empty()) std::cerr << "prepare error: " << error << "\n";

    if (plan) {
        const CompileOutcome outcome = compile(*plan, CancelToken(), std::chrono::milliseconds(120000));
        if (!outcome.succeeded()) {
            std::cerr << "compile failed: status=" << toString(outcome.status)
                      << " exit=" << outcome.exitCode << " error=" << outcome.error
                      << "\nlog:\n" << outcome.log << "\n";
        }
        CHECK(outcome.succeeded());
        CHECK(outcome.libraryPath == plan->outputPath);
        CHECK(fs::exists(pathFromUtf8(plan->outputPath)));
    }

    CHECK(removeTempDir(dir));
}

#if defined(_WIN32)
// cl.exe runs from a batch file: non-ASCII library paths must reach it and its
// log must come back as UTF-8, whatever the console code page is.
void msvcCompileKeepsUnicodePathsAndLog() {
    const fs::path msvcInclude = pathFromUtf8(detectWindowsToolchain(ToolPaths{}).msvcIncludeDir);
    const fs::path cl = msvcInclude.parent_path() / "bin" / "Hostx64" / "x64" / "cl.exe";
    if (!fs::exists(cl)) {
        std::cerr << "skip msvcCompileKeepsUnicodePathsAndLog: no " << utf8Path(cl) << "\n";
        return;
    }
    const fs::path dir = unicodeTempDir("msvc-unicode");
    const std::string korean = "\xED\x95\x9C\xEA\xB8\x80";
    const fs::path include = dir / pathFromUtf8(korean + " include");
    fs::create_directories(include);
    writeFile(include / "probe_value.h", "#pragma once\nconstexpr int kProbe = 42;\n");

    Library library;
    library.id = "Unicode";
    library.displayName = "Unicode";
    library.includeDir = utf8Path(include);
    LibraryRegistry registry;
    registry.addOrUpdate(library);
    CHECK(registry.isAvailable("Unicode"));
    ToolPaths tools;
    tools.compiler = utf8Path(cl);
    const BuildEnvironment env = detectBuildEnvironment(tools, ToolchainDefaults{}, registry);
    CHECK(env.isMsvc() && !env.isClangCl());

    const auto build = [&](const std::string& source) {
        writeFile(dir / "unit.cpp", source);
        std::string error;
        const auto plan = prepareCompile(env, {utf8Path(dir), "unit.cpp", {}}, &error);
        CHECK(plan.has_value());
        if (!plan) {
            std::cerr << "prepare error: " << error << "\n";
            return CompileOutcome{};
        }
        return compile(*plan, CancelToken(), std::chrono::seconds(120));
    };
    const CompileOutcome good = build("#include <probe_value.h>\n"
                                      "extern \"C\" __declspec(dllexport) int probe() { return kProbe; }\n");
    CHECK(good.succeeded());
    if (!good.succeeded()) std::cerr << good.error << "\n" << good.log << "\n";

    const CompileOutcome bad = build("int probe() { return " + korean + "; }\n");
    CHECK(bad.status == ProcessStatus::Exited && bad.exitCode != 0);
    CHECK(contains(bad.log, "'" + korean + "'"));
    if (!contains(bad.log, korean)) std::cerr << bad.log << "\n";
    // Helpers that cl.exe started can hold the directory for a moment.
    CHECK(removeTempDir(dir));
}
#endif

#if defined(BUILDER_ENGINE_TOOLCHAIN_ARCHIVE_DIR)
void realCompileLinksConfiguredStaticLibrary() {
    const fs::path dir = makeTempDir("link-archive");
    writeFile(dir / "unit.cpp",
              "extern \"C\" int builderEngineArchiveFixture();\n"
              "extern \"C\" __attribute__((visibility(\"default\"))) int probe() { return builderEngineArchiveFixture(); }\n");

    Library library = makeLibrary(dir);
    library.libraryDir = BUILDER_ENGINE_TOOLCHAIN_ARCHIVE_DIR;
    library.libraries = {"buildertoolchainarchivefixture"};

    LibraryRegistry registry;
    registry.addOrUpdate(library);
    CHECK(registry.isAvailable(library.id));
    const BuildEnvironment env = detectBuildEnvironment(ToolPaths{}, ToolchainDefaults{}, registry);
    std::string error;
    const auto plan = prepareCompile(env, {utf8Path(dir), "unit.cpp", {}}, &error);
    CHECK(plan.has_value());
    if (!error.empty()) std::cerr << error << "\n";

    if (plan) {
        const auto outcome = compile(*plan, CancelToken(), std::chrono::seconds(120));
        CHECK(outcome.succeeded());
        if (!outcome.succeeded()) std::cerr << outcome.error << "\n" << outcome.log << "\n";
        if (outcome.succeeded()) {
            // ELF linkers can return success with the archive symbol still
            // unresolved. Loading eagerly and invoking the export proves the
            // dependency actually reached the produced shared library.
            void* handle = ::dlopen(outcome.libraryPath.c_str(), RTLD_NOW | RTLD_LOCAL);
            CHECK(handle != nullptr);
            if (!handle) {
                if (const char* detail = ::dlerror()) std::cerr << detail << "\n";
            } else {
                const auto probe = reinterpret_cast<int (*)()>(::dlsym(handle, "probe"));
                CHECK(probe != nullptr);
                if (probe) CHECK(probe() == 42);
                ::dlclose(handle);
            }
        }
    }

    CHECK(removeTempDir(dir));
}
#endif

// Cancelling a long compile returns Cancelled and leaves no compiler process.
// (Heavy template TU, mirroring process_tests::cancelRealCompile; the plan is
// hand-built here because prepareCompile's fixed flags are not the point.)
void cancelLongCompileTerminatesCompiler() {
    const fs::path dir = unicodeTempDir("toolchain-cancel");
    const fs::path src = dir / "heavy.cpp";
    writeFile(src,
              "template<int N> struct F { static constexpr long v = F<N-1>::v + F<N-2>::v % 7; };\n"
              "template<> struct F<0> { static constexpr long v = 0; };\n"
              "template<> struct F<1> { static constexpr long v = 1; };\n"
              "#include <tuple>\n"
              "#include <utility>\n"
              "template<std::size_t... I> auto make(std::index_sequence<I...>) { return std::make_tuple(F<int(I % 800)>::v...); }\n"
              "int main() { auto t = make(std::make_index_sequence<6000>{}); return int(std::get<0>(t)); }\n");

    LibraryRegistry registry;
    ToolPaths tools;
    tools.compiler = "clang++"; // driver + separate -cc1 child, as in process_tests
    const BuildEnvironment env = detectBuildEnvironment(tools, ToolchainDefaults{}, registry);
    CHECK(!env.compilerPath.empty());

    const fs::path obj = dir / (env.isMsvc() ? "heavy.obj" : "heavy.o");
    CompilePlan plan;
    plan.workingDirectory = utf8Path(dir);
    plan.sourcePath = utf8Path(src);
    plan.outputPath = utf8Path(obj);
    plan.outputFileName = obj.filename().string();
    plan.compilerPath = env.compilerPath;
    plan.arguments = {"-fno-integrated-cc1", "-std=c++17", "-ftemplate-depth=4000",
                      "-fconstexpr-steps=100000000", "-c", utf8Path(src), "-o", utf8Path(obj)};

    CancelToken token;
    int observed = 0;
    const long long selfPid = currentProcessIdForTests();
    const std::vector<std::string> compilerExes{"clang++.exe", "clang.exe"};
    std::vector<long long> trackedPids;
    std::thread canceller([&] {
        waitUntil([&] {
            const auto pids = descendantCompilerProcessIds(selfPid, "heavy.cpp", compilerExes);
            for (long long pid : pids) {
                if (std::find(trackedPids.begin(), trackedPids.end(), pid) == trackedPids.end())
                    trackedPids.push_back(pid);
            }
            observed = int(pids.size());
            return observed >= 2;
        }, 15000);
        token.cancel();
    });

    const CompileOutcome outcome = compile(plan, token, std::chrono::milliseconds(60000));
    canceller.join();
    if (outcome.status != ProcessStatus::Cancelled) {
        std::cerr << "cancel compile: status=" << toString(outcome.status) << " exit=" << outcome.exitCode
                  << " error=" << outcome.error << "\nlog:\n" << outcome.log << "\n";
    }
    CHECK(outcome.status == ProcessStatus::Cancelled);
    CHECK(observed >= 2);

    CHECK(waitUntil([&] {
        if (!descendantCompilerProcessIds(selfPid, "heavy.cpp", compilerExes).empty()) return false;
        return std::none_of(trackedPids.begin(), trackedPids.end(), [](long long pid) { return pidAlive(pid); });
    }, 5000));

    CHECK(removeTempDir(dir));
}

#if defined(_WIN32)
void windowsToolchainDetectionIsComplete() {
    const WindowsToolchain toolchain = detectWindowsToolchain(ToolPaths{});
    if (!toolchain.isComplete()) {
        std::cerr << "windows toolchain incomplete:\n" << toolchain.diagnosticSummary() << "\n";
    }
    CHECK(toolchain.hasMsvc());
    CHECK(toolchain.hasSdk());
    CHECK(toolchain.isComplete());

    const auto environment = toolchain.environment();
    bool hasInclude = false;
    bool hasLib = false;
    for (const auto& [name, value] : environment) {
        if (name == "INCLUDE" && !value.empty()) hasInclude = true;
        if (name == "LIB" && !value.empty()) hasLib = true;
    }
    CHECK(hasInclude);
    CHECK(hasLib);
    CHECK(!toolchain.includeDirectories().empty());
    CHECK(!toolchain.libraryDirectories().empty());

    ToolPaths hinted;
    hinted.toolchainInstallHint = "Install them from the consumer's maintenance menu.";
    const std::string error = windowsToolchainError(WindowsToolchain{}, hinted);
    CHECK(endsWith(error, hinted.toolchainInstallHint));
    CHECK(contains(error, "Windows SDK C++ headers and libraries"));
}
#endif

} // namespace

int main(int argc, char* argv[]) {
    const char* argv0 = argc > 0 ? argv[0] : "";
    try {
        registryPersistsConfiguredEntries();
        registryReportsFailedWrites();
        registryIgnoresPredecessorKeys();
        registryWithoutSettingsPathRemainsInMemory();
        registryKeepsLinkAndRuntimeSearchSeparate();
        linkLibraryValidationNormalizesAndMatchesExactly();
        headerOnlyLibraryIsValidWithoutLinkDirectories();
        buildArgumentsNormalizeDashL(argv0);
        compilePlanUsesCompilerSpecificStandardFlag(argv0);
        toolPathsDoNotAssumeConsumerLayout(argv0);
        clangClToolchainErrorDecision();
        changeHandlerAndRevisionFireExactlyOnRealChanges();
        fingerprintIsStableAndSensitive();
        orderedLibrariesChangeHeaderSelectionAndBuildIdentity();
        realCompileBuildsSharedLibrary();
#if defined(BUILDER_ENGINE_TOOLCHAIN_ARCHIVE_DIR)
        realCompileLinksConfiguredStaticLibrary();
#endif
        cancelLongCompileTerminatesCompiler();
#if defined(_WIN32)
        windowsToolchainDetectionIsComplete();
        msvcCompileKeepsUnicodePathsAndLog();
#endif
    } catch (const std::exception& e) {
        std::cerr << "toolchain_tests: uncaught exception: " << e.what() << "\n";
        return 1;
    } catch (...) {
        std::cerr << "toolchain_tests: uncaught non-std exception\n";
        return 1;
    }
    if (g_failures == 0) {
        std::cout << "toolchain_tests: ALL PASSED\n";
        return 0;
    }
    std::cerr << "toolchain_tests: " << g_failures << " FAILED\n";
    return 1;
}
