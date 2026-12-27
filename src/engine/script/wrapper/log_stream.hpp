struct DynamicFilterLogEndl {
    template <typename CharT, typename Traits>
    std::basic_ostream<CharT, Traits>& operator()(std::basic_ostream<CharT, Traits>& stream) const {
        stream.put(stream.widen('\n'));
        stream.flush();
        return stream;
    }
    template <typename CharT, typename Traits>
    friend std::basic_ostream<CharT, Traits>& operator<<(std::basic_ostream<CharT, Traits>& stream, DynamicFilterLogEndl) {
        return DynamicFilterLogEndl{}(stream);
    }
};
class DynamicFilterLogStream {
public:
    explicit DynamicFilterLogStream(bool isError) : _isError(isError) {}
    template <typename T>
    DynamicFilterLogStream& operator<<(const T& value) {
        std::lock_guard<std::recursive_mutex> lock(_mutex);
        _buffers[std::this_thread::get_id()] << value;
        return *this;
    }
    DynamicFilterLogStream& operator<<(DynamicFilterLogEndl) { flush(); return *this; }
    using OstreamManipulator = std::ostream& (*)(std::ostream&);
    DynamicFilterLogStream& operator<<(OstreamManipulator manipulator) {
        if (manipulator == static_cast<OstreamManipulator>(std::flush)) {
            flush();
        } else {
            std::lock_guard<std::recursive_mutex> lock(_mutex);
            _buffers[std::this_thread::get_id()] << manipulator;
        }
        return *this;
    }
    void flush() {
        std::string message;
        {
            std::lock_guard<std::recursive_mutex> lock(_mutex);
            std::ostringstream& buffer = _buffers[std::this_thread::get_id()];
            message = buffer.str();
            buffer.str("");
            buffer.clear();
        }
        if (message.empty()) return;
        const auto current = _dynamicFilterCurrentLogCallback();
        if (current.first) current.first(message.c_str(), _isError ? 1 : 0, current.second);
    }
    void flushAll() {
        std::vector<std::string> messages;
        {
            std::lock_guard<std::recursive_mutex> lock(_mutex);
            const std::thread::id self = std::this_thread::get_id();
            for (auto it = _buffers.begin(); it != _buffers.end();) {
                if (!it->second.str().empty()) messages.push_back(it->second.str());
                if (it->first == self) {
                    it->second.str("");
                    it->second.clear();
                    ++it;
                } else {
                    it = _buffers.erase(it);
                }
            }
        }
        if (messages.empty()) return;
        const auto current = _dynamicFilterCurrentLogCallback();
        if (!current.first) return;
        for (const std::string& message : messages) {
            current.first(message.c_str(), _isError ? 1 : 0, current.second);
        }
    }
private:
    bool _isError;
    std::recursive_mutex _mutex;
    std::map<std::thread::id, std::ostringstream> _buffers;
};
static DynamicFilterLogStream _dynamicFilterCout(false);
static DynamicFilterLogStream _dynamicFilterCerr(true);
static void _dynamicFilterFlushLogs() noexcept {
    try { _dynamicFilterCout.flushAll(); } catch (...) {}
    try { _dynamicFilterCerr.flushAll(); } catch (...) {}
}

namespace std {
    inline DynamicFilterLogStream& _dynamicFilterCout = ::_dynamicFilterCout;
    inline DynamicFilterLogStream& _dynamicFilterCerr = ::_dynamicFilterCerr;
    using DynamicFilterLogEndl = ::DynamicFilterLogEndl;
}
