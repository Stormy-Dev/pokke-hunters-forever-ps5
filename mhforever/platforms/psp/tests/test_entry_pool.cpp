// The pool of recorded batches (frontend/entry_pool.hpp) keeps the memory flips take again, and no more.
#include "check.hpp"
#include "entry_pool.hpp"

#include <cstdio>
#include <random>
#include <vector>

namespace {
struct Entry {
    std::vector<int> vertices, origins, raw;
};
using Pool = mhf::psp::interpolation::EntryPool<Entry>;

std::size_t room(const std::vector<Entry> &entries) {
    std::size_t n = 0;
    for (const Entry &e : entries) n += e.vertices.capacity() + e.origins.capacity() + e.raw.capacity();
    return n * sizeof(int);
}
} // namespace

int main() {
    { // what was moved from is not kept
        Pool pool;
        std::vector<Entry> tape(3), mine;
        for (Entry &e : tape) e.vertices.assign(100, 1);
        mine.push_back(std::move(tape[1]));
        pool.give_back(tape);
        MHF_CHECK(tape.empty());
        MHF_CHECK(pool.entries().size() == 2);
        MHF_CHECK(pool.take().vertices.capacity() >= 100);
    }
    { // a list with far more room than it was used for gives it back, a small one and a used one stay
        Pool pool;
        std::vector<Entry> tape(1);
        tape[0].raw.reserve(1u << 20);
        tape[0].raw.assign(10, 1);
        tape[0].vertices.reserve(64);
        tape[0].origins.assign(50000, 1);
        pool.give_back(tape);
        const Entry e = pool.take();
        MHF_CHECK(e.raw.capacity() == 0);
        MHF_CHECK(e.vertices.capacity() == 64);
        MHF_CHECK(e.origins.capacity() >= 50000);
    }
    { // flips as the renderer makes them: batches of very different sizes, for a long fight; the memory stays near what is used
        Pool pool;
        std::mt19937 random(1);
        std::vector<Entry> tape, mine, previous, before;
        std::vector<int> batch;
        std::size_t used = 0, most = 0, new_lists = 0;
        const auto flip = [&](std::size_t batches) {
            std::size_t now = 0;
            for (std::size_t i = 0; i < batches; ++i) {
                batch.assign(random() % 50 == 0 ? 40000 : random() % 400 + 1, 1);
                now += batch.size() * sizeof(int);
                Entry e = pool.take();
                new_lists += e.vertices.capacity() == 0 ? 1 : 0;
                e.vertices.swap(batch);
                tape.push_back(std::move(e));
            }
            used = std::max(used, now);
            mine.clear();
            for (Entry &e : tape) mine.push_back(std::move(e));
            pool.give_back(before);
            before.swap(previous);
            previous.swap(mine);
            pool.give_back(tape);
            pool.end_flip();
            most = std::max(most, room(pool.entries()) + room(before) + room(previous));
        };
        for (int i = 0; i < 2000; ++i) flip(300);
        MHF_CHECK(pool.entries().size() <= 332);
        MHF_CHECK(most < used * 6); // three flips' batches are alive at once
        MHF_CHECK(new_lists < 2000 * 300 / 20);
        // A quiet place after it: the pool shrinks with the flips.
        for (int i = 0; i < 600; ++i) flip(10);
        MHF_CHECK(pool.entries().size() <= 42 + 64);
        std::printf("entry pool: most %zu KiB, a flip uses %zu KiB, new lists %zu of 600000\n", most / 1024, used / 1024, new_lists);
    }
    return mhf::test::finish("psp_entry_pool");
}
