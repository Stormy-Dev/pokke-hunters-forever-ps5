#pragma once

// Helper threads for the drawing threads' parallel work (frame interpolation: interpolation_replay.hpp), one set
// for the whole process. Split screen runs one drawing thread per player; with a set of helpers each, four players
// made four sets (twelve threads) that woke together on every picture, more than the cores left beside the players'
// own threads. One shared set, sized for the renderers alive (helper_budget), keeps the work in parallel without
// crowding the cores, and one player keeps exactly the helpers it always had.

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace mhf::psp::interpolation {

// How many helpers the process keeps for `renderers` drawing threads on a machine with `cores` hardware threads: up to
// three for one renderer (two hardware threads stay for its drawing thread and the game's), one more for each further
// renderer, and never more than the cores beside two threads per renderer (its drawing and game thread). 0 renderers
// or an unknown count of cores (0): none.
[[nodiscard]] std::size_t helper_budget(std::size_t renderers, std::size_t cores);

// The shared helpers. A caller's tasks go to whichever helpers are free and to the caller itself: it runs task 0, then
// every task no helper has taken yet, and then waits only for the helpers still busy with its tasks (never for one that
// has not woken up yet). Several callers at once share the helpers; each one's tasks all run exactly once.
class HelperPool {
    struct Job {
        const std::function<void(std::size_t)> *task;
        std::size_t next, count, running;
        std::condition_variable done;
    };

public:
    explicit HelperPool(std::size_t helpers);
    HelperPool(const HelperPool &) = delete;
    HelperPool &operator=(const HelperPool &) = delete;
    ~HelperPool();

    // Runs task(0) .. task(count - 1), on the calling thread and the helpers. Returns when all are done.
    void run(std::size_t count, const std::function<void(std::size_t)> &task);
    // A piece of work that runs while its caller goes on (post), on the first helper free; finish() runs it on the
    // caller when no helper has taken it yet, else waits for it. With no helpers it runs at finish().
    class Background {
    public:
        Background() = default;
        Background(const Background &) = delete;
        Background &operator=(const Background &) = delete;
        // Whether posted work is still to be finished (finish() must come before the background is posted again).
        [[nodiscard]] bool pending() const { return pending_; }

    private:
        friend class HelperPool;
        std::function<void(std::size_t)> task_;
        Job job_{&task_, 0, 0, 0, {}};
        bool pending_ = false;
        bool queued_ = false; // handed to the helpers
    };
    void post(Background &work, std::function<void()> task);
    // Whether posted work is a helper's, waiting for one or running (finish() would then do it or wait for it); not
    // once it is done, nor when there are no helpers (finish() does it).
    [[nodiscard]] bool busy(const Background &work) const;
    // Returns once the posted work is done. Work no helper has taken yet the caller does itself, at once or, with
    // `patience`, once no helper has taken it in that time (a caller with nothing else to do leaves it to a helper).
    void finish(Background &work, std::chrono::microseconds patience = std::chrono::microseconds{0});
    // How many helpers take work from now on (threads are made when first needed and kept; extra ones sleep).
    void set_helpers(std::size_t helpers);
    [[nodiscard]] std::size_t helpers() const;
    // Threads made so far (tests).
    [[nodiscard]] std::size_t threads() const;

private:
    void serve(std::size_t index);
    void start_threads(); // with mutex_ held: the helpers' threads, made when first needed
    [[nodiscard]] Job *open_job() const; // with mutex_ held: the oldest job with a task left, or nullptr

    mutable std::mutex mutex_;
    std::condition_variable start_;
    std::vector<Job *> jobs_; // the callers' jobs with tasks left, oldest first
    std::vector<std::thread> threads_;
    std::size_t helpers_;
    bool quit_ = false;
};

// A drawing thread's handle on the process's helpers (Replay::tasks): while one is alive the helpers stay, and their
// number follows the count of handles alive (helper_budget with std::thread::hardware_concurrency). Several drawing
// threads use the helpers at once; none waits for another's work.
class TaskPool {
public:
    TaskPool();
    TaskPool(const TaskPool &) = delete;
    TaskPool &operator=(const TaskPool &) = delete;
    ~TaskPool();

    void run(std::size_t count, const std::function<void(std::size_t)> &task) { pool_->run(count, task); }
    void post(HelperPool::Background &work, std::function<void()> task) { pool_->post(work, std::move(task)); }
    [[nodiscard]] bool busy(const HelperPool::Background &work) const { return pool_->busy(work); }
    void finish(HelperPool::Background &work, std::chrono::microseconds patience = std::chrono::microseconds{0}) {
        pool_->finish(work, patience);
    }
    // How many threads a share of work may use at most: the caller and the helpers.
    [[nodiscard]] std::size_t lanes() const { return pool_->helpers() + 1; }

private:
    std::shared_ptr<HelperPool> pool_;
};

} // namespace mhf::psp::interpolation
