// Implementation of cetc.parallel on stdexec: schedule onto a static_thread_pool, fan out with
// bulk (one index per worker), and block in sync_wait until every worker has finished.
module;
#include <sched.h>

#include <exec/static_thread_pool.hpp>
#include <stdexec/execution.hpp>
module cetc.parallel;
import std;

namespace cetc::par {
namespace {

unsigned available_cpus() {
    cpu_set_t set;
    if (sched_getaffinity(0, sizeof set, &set) == 0) return static_cast<unsigned>(CPU_COUNT(&set));
    return std::max(1u, std::thread::hardware_concurrency());
}

unsigned worker_count = 0;
std::unique_ptr<exec::static_thread_pool> worker_pool;

}  // namespace

// The pool is created here, outside any timed region, and reused by every kernel.
void set_threads(unsigned count) {
    const unsigned n = count != 0 ? count : available_cpus();
    if (n == worker_count && (worker_pool || n == 1)) return;
    worker_pool.reset();
    worker_count = n;
    if (n > 1) worker_pool = std::make_unique<exec::static_thread_pool>(n);
}

unsigned threads() {
    if (worker_count == 0) worker_count = available_cpus();
    return worker_count;
}

void run_on_workers(std::function_ref<void(unsigned)> task) {
    const unsigned n = threads();
    if (n == 1) {
        task(0);
        return;
    }
    if (!worker_pool) set_threads(n);
    // One bulk index per logical worker. bulk promises one call per index, not one thread per
    // index: the pinned stdexec's static_thread_pool happens to give each index its own pool
    // thread (the fuzz test checks four distinct threads), but other schedulers need not.
    // Nothing relies on that mapping: tasks never wait for one another, and each index owns its
    // scratch and partial sum, so indices that share a thread just run one after the other.
    stdexec::sync_wait(stdexec::schedule(worker_pool->get_scheduler()) |
                       stdexec::bulk(stdexec::par, n, [task](unsigned worker) { task(worker); }));
}

}  // namespace cetc::par
