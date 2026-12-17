#include "WorkerRetirement.h"

#include <QCoreApplication>

#include <mutex>
#include <utility>
#include <vector>

namespace editor_detail {
namespace {

struct RetiredWorker {
    std::function<bool()> finished;
    std::thread thread;
};

struct RetiredWorkers {
    std::mutex mutex;
    std::vector<RetiredWorker> workers;
};

// Leaked on purpose: workers may retire during static destruction, after
// function-local statics would already be gone.
RetiredWorkers& retiredWorkers() {
    static RetiredWorkers* instance = new RetiredWorkers();
    return *instance;
}

void joinRetiredWorkers() {
    std::vector<RetiredWorker> workers;
    {
        std::lock_guard<std::mutex> lock(retiredWorkers().mutex);
        workers.swap(retiredWorkers().workers);
    }
    for (RetiredWorker& worker : workers) {
        if (worker.thread.joinable()) {
            worker.thread.join();
        }
    }
}

} // namespace

void retireWorkerThread(std::thread thread, std::function<bool()> finished) {
    static std::once_flag registered;
    std::call_once(registered, [] { qAddPostRoutine(joinRetiredWorkers); });
    std::vector<RetiredWorker> done;
    {
        std::lock_guard<std::mutex> lock(retiredWorkers().mutex);
        auto& workers = retiredWorkers().workers;
        for (auto it = workers.begin(); it != workers.end();) {
            if (!it->finished || it->finished()) {
                done.push_back(std::move(*it));
                it = workers.erase(it);
            } else {
                ++it;
            }
        }
        workers.push_back(RetiredWorker{std::move(finished), std::move(thread)});
    }
    for (RetiredWorker& worker : done) {
        if (worker.thread.joinable()) {
            worker.thread.join(); // its work is done; join returns promptly
        }
    }
}

} // namespace editor_detail
