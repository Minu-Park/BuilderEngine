#if defined(_WIN32)
#define DYNAMIC_FILTER_EXPORT __declspec(dllexport)
#else
#define DYNAMIC_FILTER_EXPORT __attribute__((visibility("default")))
#endif

using DynamicFilterLogCallback = void (*)(const char*, int, void*);
static DynamicFilterLogCallback _dynamicFilterLogCallback = nullptr;
static void* _dynamicFilterLogUserData = nullptr;
static std::mutex _dynamicFilterLogCallbackMutex;
static void _dynamicFilterSetLogCallback(DynamicFilterLogCallback callback, void* userData) {
    std::lock_guard<std::mutex> lock(_dynamicFilterLogCallbackMutex);
    _dynamicFilterLogCallback = callback;
    _dynamicFilterLogUserData = userData;
}
static std::pair<DynamicFilterLogCallback, void*> _dynamicFilterCurrentLogCallback() {
    std::lock_guard<std::mutex> lock(_dynamicFilterLogCallbackMutex);
    return {_dynamicFilterLogCallback, _dynamicFilterLogUserData};
}

// Generated entry points return a status; no C++ exception crosses the C ABI.
constexpr std::int32_t _dynamicFilterStatusOk = 0;
constexpr std::int32_t _dynamicFilterStatusFailed = 1;
static void _dynamicFilterReportException(const char* stage, const char* detail) noexcept {
    try {
        const auto current = _dynamicFilterCurrentLogCallback();
        if (!current.first) return;
        std::string message(stage);
        message += " exception";
        if (detail && detail[0] != '\0') { message += ": "; message += detail; }
        current.first(message.c_str(), 1, current.second);
    } catch (...) {
        try {
            const auto fallback = _dynamicFilterCurrentLogCallback();
            if (fallback.first) fallback.first(stage, 1, fallback.second);
        } catch (...) {
        }
    }
}
