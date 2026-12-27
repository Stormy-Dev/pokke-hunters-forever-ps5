// The process's helper threads for the drawing threads (helper_pool.hpp).

#include "helper_pool.hpp"

#include "backend.hpp"

#include <algorithm>

namespace mhf::psp::interpolation {

std::size_t helper_budget(std::size_t renderers, std::size_t cores) {
    if (renderers == 0 || cores <= 2 * renderers) return 0;
    return std::min(renderers + 2, cores - 2 * renderers);
}

HelperPool::HelperPool(std::size_t helpers) : helpers_(helpers) {}

HelperPool::~HelperPool() {
    {
        std::lock_guard lock(mutex_);
        quit_ = true;
    }
    start_.notify_all();
    for (std::thread &t : threads_) t.join();
}

void HelperPool::set_helpers(std::size_t helpers) {
    std::lock_guard lock(mutex_);
    helpers_ = helpers;
}

std::size_t HelperPool::helpers() const {
    std::lock_guard lock(mutex_);
    return helpers_;
}

std::size_t HelperPool::threads() const {
    std::lock_guard lock(mutex_);
    return threads_.size();
}

HelperPool::Job *HelperPool::open_job() const {
    for (Job *job : jobs_) {
        if (job->next < job->count) return job;
    }
    return nullptr;
}

void HelperPool::run(std::size_t count, const std::function<void(std::size_t)> &task) {
    if (count == 0) return;
    Job job{&task, 1, count, 0, {}};
    std::size_t wake = 0;
    bool spare_threads = false;
    if (count > 1) {
        std::lock_guard lock(mutex_);
        wake = std::min(count - 1, helpers_);
        if (wake != 0) {
            start_threads();
            spare_threads = threads_.size() > helpers_;
            jobs_.push_back(&job);
        }
    }
    if (spare_threads) start_.notify_all(); // some helpers no longer take work: a single wake could reach one of them
    else for (std::size_t k = 0; k < wake; ++k) start_.notify_one();
    task(0);
    if (wake == 0) {
        for (std::size_t k = 1; k < count; ++k) task(k);
        return;
    }
    // The tasks no helper has taken: the caller's too.
    std::unique_lock lock(mutex_);
    while (job.next < job.count) {
        const std::size_t k = job.next++;
        lock.unlock();
        task(k);
        lock.lock();
    }
    jobs_.erase(std::find(jobs_.begin(), jobs_.end(), &job));
    job.done.wait(lock, [&] { return job.running == 0; });
}

void HelperPool::start_threads() {
    // Made when first needed (making threads for every picture is slow on some systems), then kept.
    while (threads_.size() < helpers_) {
        const std::size_t index = threads_.size();
        threads_.emplace_back([this, index] { serve(index); });
    }
}

void HelperPool::post(Background &work, std::function<void()> task) {
    finish(work); // the work posted before, if the caller did not finish it
    work.task_ = [task = std::move(task)](std::size_t) { task(); };
    work.job_.next = 0;
    work.job_.count = 1;
    work.job_.running = 0;
    work.pending_ = true;
    work.queued_ = false;
    bool spare_threads = false;
    {
        std::lock_guard lock(mutex_);
        if (helpers_ == 0) return; // done at finish()
        start_threads();
        spare_threads = threads_.size() > helpers_;
        jobs_.push_back(&work.job_);
        work.queued_ = true;
    }
    if (spare_threads) start_.notify_all();
    else start_.notify_one();
}

bool HelperPool::busy(const Background &work) const {
    if (!work.pending_ || !work.queued_) return false;
    std::lock_guard lock(mutex_);
    return work.job_.next < work.job_.count || work.job_.running != 0;
}

void HelperPool::finish(Background &work, std::chrono::microseconds patience) {
    if (!work.pending_) return;
    work.pending_ = false;
    std::unique_lock lock(mutex_);
    if (patience.count() > 0 && work.queued_ && helpers_ != 0) {
        // Told by the helper that ends it (serve), or given up when the time has passed.
        work.job_.done.wait_for(lock, patience, [&] { return work.job_.next >= work.job_.count && work.job_.running == 0; });
    }
    const auto queued = std::find(jobs_.begin(), jobs_.end(), &work.job_);
    if (queued != jobs_.end()) jobs_.erase(queued);
    if (work.job_.next < work.job_.count) { // no helper has taken it: the caller does it now
        work.job_.next = work.job_.count;
        lock.unlock();
        work.task_(0);
        return;
    }
    work.job_.done.wait(lock, [&] { return work.job_.running == 0; });
}

void HelperPool::serve(std::size_t index) {
    if (gpu::work_thread_started != nullptr) gpu::work_thread_started(gpu::WorkThread::Helper);
    std::unique_lock lock(mutex_);
    for (;;) {
        Job *job = nullptr;
        start_.wait(lock, [&] { return quit_ || (index < helpers_ && (job = open_job()) != nullptr); });
        if (quit_) return;
        const std::size_t k = job->next++;
        ++job->running;
        const std::function<void(std::size_t)> &task = *job->task;
        lock.unlock();
        task(k);
        lock.lock();
        // Told with the lock held: the caller's job (on its stack) is gone as soon as it sees no helper running.
        if (--job->running == 0 && job->next >= job->count) job->done.notify_one();
    }
}

namespace {

// The process's pool and how many handles (drawing threads) use it. Never destroyed (plain pointers): no destructor
// runs at exit while a drawing thread may still be ending.
std::mutex &registry_mutex() {
    static auto *m = new std::mutex;
    return *m;
}
std::weak_ptr<HelperPool> *g_pool = nullptr;
std::size_t g_handles = 0;

std::size_t hardware_threads() { return std::thread::hardware_concurrency(); }

} // namespace

TaskPool::TaskPool() {
    std::lock_guard lock(registry_mutex());
    if (g_pool == nullptr) g_pool = new std::weak_ptr<HelperPool>;
    pool_ = g_pool->lock();
    ++g_handles;
    const std::size_t helpers = helper_budget(g_handles, hardware_threads());
    if (pool_) pool_->set_helpers(helpers);
    else {
        pool_ = std::make_shared<HelperPool>(helpers);
        *g_pool = pool_;
    }
}

TaskPool::~TaskPool() {
    std::shared_ptr<HelperPool> pool;
    {
        std::lock_guard lock(registry_mutex());
        --g_handles;
        if (g_handles != 0) pool_->set_helpers(helper_budget(g_handles, hardware_threads()));
        pool.swap(pool_);
    }
    // The last handle joins the helpers, outside the registry's lock.
}

} // namespace mhf::psp::interpolation
