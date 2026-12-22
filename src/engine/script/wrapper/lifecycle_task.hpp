struct DynamicFilterScriptTask {
    struct promise_type;
    using Handle = std::coroutine_handle<promise_type>;

    struct promise_type {
        std::exception_ptr exception;
        DynamicFilterScriptTask get_return_object() noexcept;
        std::suspend_always initial_suspend() const noexcept { return {}; }
        std::suspend_always final_suspend() const noexcept { return {}; }
        void return_void() const noexcept {}
        void unhandled_exception() noexcept { exception = std::current_exception(); }
    };

    explicit DynamicFilterScriptTask(Handle taskHandle) noexcept : handle(taskHandle) {}
    DynamicFilterScriptTask() noexcept = default;
    DynamicFilterScriptTask(const DynamicFilterScriptTask&) = delete;
    DynamicFilterScriptTask& operator=(const DynamicFilterScriptTask&) = delete;
    DynamicFilterScriptTask(DynamicFilterScriptTask&& other) noexcept : handle(other.handle) {
        other.handle = nullptr;
    }
    DynamicFilterScriptTask& operator=(DynamicFilterScriptTask&& other) noexcept {
        if (this != &other) {
            reset();
            handle = other.handle;
            other.handle = nullptr;
        }
        return *this;
    }
    ~DynamicFilterScriptTask() { reset(); }

    bool valid() const noexcept { return handle != nullptr; }
    bool done() const noexcept { return !handle || handle.done(); }
    void reset() noexcept {
        if (handle) {
            handle.destroy();
            handle = nullptr;
        }
    }
    void resume() {
        if (!handle || handle.done()) return;
        handle.resume();
        if (handle.promise().exception) {
            const std::exception_ptr exception = handle.promise().exception;
            handle.promise().exception = nullptr;
            std::rethrow_exception(exception);
        }
    }

    Handle handle = nullptr;
};

inline DynamicFilterScriptTask DynamicFilterScriptTask::promise_type::get_return_object() noexcept {
    return DynamicFilterScriptTask{Handle::from_promise(*this)};
}

static DynamicFilterScriptTask _dynamicFilterScriptTask;
static bool _dynamicFilterScriptInitialized = false;
static bool _dynamicFilterScriptReleaseRequested = false;
static bool _dynamicFilterScriptInvocationFailed = false;
static const double* _dynamicFilterScriptParams = nullptr;
static int _dynamicFilterScriptParamCount = 0;
