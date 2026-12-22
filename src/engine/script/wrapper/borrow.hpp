static std::atomic<std::uint64_t> _dynamicFilterEpochCounter{0};
static thread_local std::uint64_t _dynamicFilterThreadActiveEpoch = 0;
static bool _dynamicFilterBorrowValid(std::uint64_t epoch) {
    return epoch != 0 && _dynamicFilterThreadActiveEpoch == epoch;
}
static void _dynamicFilterRequireBorrow(std::uint64_t epoch) {
    if (epoch != 0 && !_dynamicFilterBorrowValid(epoch)) throw std::logic_error("Borrowed input handle expired or used outside the active frame invocation; call clone() to keep an owned copy.");
}
static std::uint64_t _dynamicFilterCurrentEpoch() {
    const std::uint64_t epoch = _dynamicFilterThreadActiveEpoch;
    if (epoch != 0) return epoch;
    throw std::logic_error("get() requires an active frame invocation on the processing thread.");
}
