DYNAMIC_FILTER_EXPORT void set_script_log_callback(DynamicFilterLogCallback callback, void* userData) {
    _dynamicFilterSetLogCallback(callback, userData);
}

DYNAMIC_FILTER_EXPORT void set_script_frame_output_callback(DynamicFilterFrameOutputCallback callback, void* userData) {
    _dynamicFilterFrameOutputCallback = callback;
    _dynamicFilterFrameOutputUserData = userData;
}

DYNAMIC_FILTER_EXPORT void set_script_frame_metadata_output_callback_v1(DynamicFilterFrameMetadataOutputCallback callback, void* userData) {
    _dynamicFilterFrameMetadataOutputCallback = callback;
    _dynamicFilterFrameMetadataOutputUserData = userData;
}

DYNAMIC_FILTER_EXPORT void release_script_image_output(std::uint64_t leaseId) {
    (void)leaseId; // Output snapshots are copied before the callback returns.
}

// Tells the runtime that the image views of this library have the field.
DYNAMIC_FILTER_EXPORT std::int32_t script_images_carry_significant_bits() noexcept { return 1; }
