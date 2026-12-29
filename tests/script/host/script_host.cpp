#include "script_host.hpp"

#include <cstring>
#include <stdexcept>

namespace script_host {
namespace {
const Functions* hostFunctions = nullptr;
void* hostContext = nullptr;
} // namespace

void Input::attach(const void* functions, void* context) noexcept {
    const Functions* previousFunctions = hostFunctions;
    void* previousContext = hostContext;
    const bool attached = functions != nullptr;
    hostFunctions = static_cast<const Functions*>(functions);
    hostContext = context;
    const Functions* callbackTable = attached ? hostFunctions : previousFunctions;
    void* callbackContext = attached ? hostContext : previousContext;
    if (callbackTable && callbackTable->attachEvent) {
        try {
            callbackTable->attachEvent(attached ? 1 : 0, callbackContext);
        } catch (...) {
        }
    }
}

Input::Input(const void* input, std::uint64_t inputBytes) {
    if (!input || inputBytes == 0) {
        return;
    }
    std::uint64_t count = inputBytes / sizeof(double);
    if (count > 4) {
        count = 4;
    }
    count_ = count;
    std::memcpy(values_, input, static_cast<std::size_t>(count * sizeof(double)));
}

Input::~Input() = default;

double Input::value(std::uint64_t index) const noexcept {
    return index < count_ ? values_[index] : 0.0;
}

void Input::publish(double value) const {
    if (!hostFunctions || !hostFunctions->publish) {
        throw std::runtime_error("host publish is not attached");
    }
    hostFunctions->publish(value, hostContext);
}

bool Input::fail() const {
    if (!hostFunctions || !hostFunctions->fail) {
        return false;
    }
    return hostFunctions->fail(hostContext) != 0;
}

const void* Input::sourceInlineStaticAddress() const noexcept {
    return inlineStaticObjectAddress();
}

const void* Input::hostInlineStaticAddress() const {
    if (!hostFunctions || !hostFunctions->inlineStaticAddress) {
        return nullptr;
    }
    return hostFunctions->inlineStaticAddress(hostContext);
}

const void* additionalSourceInlineStaticAddress() noexcept {
    return inlineStaticObjectAddress();
}

} // namespace script_host
