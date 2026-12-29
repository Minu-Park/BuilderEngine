using DynamicFilterClock = std::chrono::steady_clock;
static thread_local DynamicFilterClock::time_point _dynamicFilterInvocationStart;
static thread_local DynamicFilterClock::time_point _dynamicFilterLastCheckpoint;

void checkpoint(const char* label = nullptr) {
    const auto now = DynamicFilterClock::now();
    const double totalMs = std::chrono::duration<double, std::milli>(now - _dynamicFilterInvocationStart).count();
    const double deltaMs = std::chrono::duration<double, std::milli>(now - _dynamicFilterLastCheckpoint).count();
    _dynamicFilterLastCheckpoint = now;
    const auto current = _dynamicFilterCurrentLogCallback();
    if (!current.first) return;
    std::ostringstream message;
    message << "[checkpoint]";
    if (label && label[0] != '\0') message << " " << label;
    message << ": total=" << totalMs << " ms, delta=" << deltaMs << " ms";
    const std::string text = message.str();
    current.first(text.c_str(), 0, current.second);
}
void checkpoint(const std::string& label) {
    checkpoint(label.c_str());
}
