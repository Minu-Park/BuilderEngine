DYNAMIC_FILTER_EXPORT std::int32_t initialize_script() noexcept {
    if (_dynamicFilterScriptInitialized) return _dynamicFilterStatusOk;
    _dynamicFilterScriptReleaseRequested = false;
    _dynamicFilterScriptInvocationFailed = false;
    _dynamicFilterScriptTask.reset();
    try {
        _dynamicFilterScriptTask = runDynamicFilterScript();
        _dynamicFilterScriptTask.resume();
        _dynamicFilterScriptInitialized = true;
        _dynamicFilterFlushLogs();
        return _dynamicFilterStatusOk;
    } catch (const std::exception& exception) {
        _dynamicFilterReportException("Script @init", exception.what());
    } catch (...) {
        _dynamicFilterReportException("Script @init", "unknown exception type");
    }
    _dynamicFilterScriptTask.reset();
    _dynamicFilterScriptInitialized = false;
    _dynamicFilterFlushLogs();
    return _dynamicFilterStatusFailed;
}

DYNAMIC_FILTER_EXPORT std::int32_t release_script() noexcept {
    _dynamicFilterScriptReleaseRequested = true;
    std::int32_t status = _dynamicFilterStatusOk;
    try {
        if (_dynamicFilterScriptTask.valid() && !_dynamicFilterScriptTask.done()) _dynamicFilterScriptTask.resume();
    } catch (const std::exception& exception) {
        _dynamicFilterReportException("Script @release", exception.what());
        status = _dynamicFilterStatusFailed;
    } catch (...) {
        _dynamicFilterReportException("Script @release", "unknown exception type");
        status = _dynamicFilterStatusFailed;
    }
    _dynamicFilterScriptTask.reset();
    _dynamicFilterScriptInitialized = false;
    _dynamicFilterScriptReleaseRequested = false;
    _dynamicFilterFlushLogs();
    return status;
}
