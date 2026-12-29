#pragma once

#include <cstdint>

namespace script_host {

inline constexpr const char* interfaceId = "builder-engine-test-host-v1";

// Included by the host and by every host source and generated script library.
// The script library is compiled with hidden visibility, so this inline
// function and its static object stay private to the library.
inline const void* inlineStaticObjectAddress() noexcept {
    static const int marker = 0;
    return &marker;
}

struct Functions {
    void (*publish)(double value, void* context);
    int (*fail)(void* context);
    const void* (*inlineStaticAddress)(void* context);
    void (*attachEvent)(int attached, void* context);
};

class Input {
public:
    static void attach(const void* functions, void* context) noexcept;

    Input(const void* input, std::uint64_t inputBytes);
    ~Input();
    Input(const Input&) = delete;
    Input& operator=(const Input&) = delete;

    const Input& input() const noexcept { return *this; }
    std::uint64_t count() const noexcept { return count_; }
    double value(std::uint64_t index) const noexcept;
    void publish(double value) const;
    template <class T>
    T valueAs(std::uint64_t index) const {
        static_assert(sizeof(T) == sizeof(double), "valueAs needs a type of eight bytes");
        return static_cast<T>(value(index));
    }
    bool fail() const;
    const void* sourceInlineStaticAddress() const noexcept;
    const void* hostInlineStaticAddress() const;

private:
    double values_[4] = {0.0, 0.0, 0.0, 0.0};
    std::uint64_t count_ = 0;
};

const void* additionalSourceInlineStaticAddress() noexcept;

} // namespace script_host
