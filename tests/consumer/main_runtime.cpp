// Fresh external consumer of the installed BuilderEngine::Runtime target
// alone (no BuilderEngine::Engine, no Qt).
#include "builder/script/runtime.hpp"

#include <cstdio>

int main() {
    builder::script::Runtime runtime;
    if (runtime.isLoaded()) return 1;
    if (!runtime.parameterSpecs().empty()) return 2;
    if (runtime.getParameter(0) != 0.0) return 3;
    runtime.setParameter(0, 1.0);  // no parameters: ignored, no crash
    if (runtime.getParameter(-1) != 0.0) return 4;

    std::string error;
    if (runtime.loadLibrary("", {}, builder::script::kProcessSymbolName, {}, &error)) return 5;
    if (error != "Shared-library path is empty.") return 6;
    if (runtime.process(builder::script::RuntimeInput{}, builder::script::RuntimeProcessCallbacks{})) return 7;

    const auto named = builder::script::OutputDestination::namedTab("  Result  ");
    if (!named.has_value() || named->name != "Result" || named->displayLabel() != "Result") return 8;
    std::printf("runtime consumer ok\n");
    return 0;
}
