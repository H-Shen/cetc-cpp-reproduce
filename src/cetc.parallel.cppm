// Worker pool for the parallel kernels: C++26 senders (stdexec, the P2300 reference
// implementation) on a fixed-size thread pool. stdexec stays in the implementation unit; this
// interface is type-erased with std::function_ref, so importers never see its headers.
export module cetc.parallel;
import std;

export namespace cetc::par {

// Sets the worker count and starts the pool; 0 selects the number of CPUs this process may run
// on, as OpenMP did. Call before any parallel kernel, not concurrently with one.
void set_threads(unsigned count);

// The worker count parallel kernels use.
unsigned threads();

// Runs task(worker) once for every logical worker index in [0, threads()) and waits for all of
// them. Indices are not bound to distinct threads (two may run on one thread, one after the
// other), so a task must never wait for another. With one worker the task runs on the calling
// thread. A task's exception reaches the caller.
void run_on_workers(std::function_ref<void(unsigned)> task);

}  // namespace cetc::par
