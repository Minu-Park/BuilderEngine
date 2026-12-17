#pragma once

#include <functional>
#include <thread>

// Shared retire pattern for editor worker threads (LanguageClient,
// BuildClient): a client whose worker is still shutting down is destroyed
// without waiting on the GUI thread; the thread is joined once it reports
// finished (when another worker retires) and in any case once at
// QCoreApplication teardown, so no worker outlives Qt.
namespace editor_detail {

// Moves `thread` into the retired registry. `finished` reports whether the
// worker's work is done; it is probed while holding the registry mutex, so
// it must take only the owning core's own mutex and never block.
void retireWorkerThread(std::thread thread, std::function<bool()> finished);

} // namespace editor_detail
