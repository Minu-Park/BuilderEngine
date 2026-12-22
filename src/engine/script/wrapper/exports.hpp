DYNAMIC_FILTER_EXPORT void set_script_log_callback(DynamicFilterLogCallback callback, void* userData) {
    _dynamicFilterSetLogCallback(callback, userData);
}

DYNAMIC_FILTER_EXPORT void set_script_frame_output_callback(DynamicFilterFrameOutputCallback callback, void* userData) {
    _dynamicFilterFrameOutputCallback = callback;
    _dynamicFilterFrameOutputUserData = userData;
}

DYNAMIC_FILTER_EXPORT void release_script_image_output(std::uint64_t leaseId) {
    (void)leaseId; // Output snapshots are copied before the callback returns.
}
