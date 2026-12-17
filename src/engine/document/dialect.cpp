#include "builder/engine/dialect.hpp"

#include <algorithm>

namespace builder::engine {

const BlockMarker* EditingDialect::markerForLine(std::string_view trimmedLine) const noexcept {
    for (const BlockMarker& marker : blockMarkers) {
        if (marker.open == trimmedLine || marker.close == trimmedLine) {
            return &marker;
        }
    }
    return nullptr;
}

std::string_view EditingDialect::closerFor(std::string_view opener) const noexcept {
    for (const BlockMarker& marker : blockMarkers) {
        if (marker.open == opener) {
            return marker.close;
        }
    }
    return {};
}

std::size_t EditingDialect::markerIndexForLine(std::string_view trimmedLine) const noexcept {
    for (std::size_t i = 0; i < blockMarkers.size(); ++i) {
        if (blockMarkers[i].open == trimmedLine || blockMarkers[i].close == trimmedLine) {
            return i;
        }
    }
    return std::string_view::npos;
}

bool EditingDialect::isEmphasizedCall(std::string_view name) const noexcept {
    return std::find(emphasizedCalls.begin(), emphasizedCalls.end(), name) != emphasizedCalls.end();
}

bool EditingDialect::takesNoParameters(std::string_view completion) const noexcept {
    return std::find(noParameterCompletions.begin(), noParameterCompletions.end(), completion)
        != noParameterCompletions.end();
}

} // namespace builder::engine
