#pragma once

// The recorded batches a renderer is done with, kept for the memory of their lists: a flip records hundreds of batches,
// and allocating their lists anew each time was most of the drawing thread's allocations. Kept is what the next flips
// take again, no more: entries whose lists were moved away are not kept (they filled the pool and were handed out
// first, so every batch allocated again), a list with far more room than it was used for gives it back (each one
// ended up as long as the longest batch it ever held), and entries beyond what flips take are let go.

#include <algorithm>
#include <cstddef>
#include <utility>
#include <vector>

namespace mhf::psp::interpolation {

// Entry has the lists `vertices`, `origins` and `raw`, and moving from it leaves them empty.
template <class Entry> class EntryPool {
public:
    // An entry with room from an earlier one (its lists may still hold old elements), or a new one.
    [[nodiscard]] Entry take() {
        ++taken_;
        if (entries_.empty()) return Entry{};
        Entry e = std::move(entries_.back());
        entries_.pop_back();
        return e;
    }
    // Takes over the entries of `entries` and empties it (it keeps its own memory).
    void give_back(std::vector<Entry> &entries) {
        for (Entry &e : entries) {
            fit(e.vertices);
            fit(e.origins);
            fit(e.raw);
            if (e.vertices.capacity() + e.origins.capacity() + e.raw.capacity() == 0) continue;
            entries_.push_back(std::move(e));
        }
        entries.clear();
    }
    // Once a flip: lets go of the entries flips do not take. The count follows a busier flip at once, a quieter one slowly.
    void end_flip() {
        usual_ = std::max(taken_, usual_ - (usual_ + 63u) / 64u);
        taken_ = 0;
        const std::size_t keep = usual_ + 32u;
        if (entries_.size() > keep) entries_.erase(entries_.begin(), entries_.end() - static_cast<std::ptrdiff_t>(keep));
    }
    [[nodiscard]] const std::vector<Entry> &entries() const noexcept { return entries_; }

private:
    template <class T> static void fit(std::vector<T> &list) {
        if (list.capacity() * sizeof(T) > 32768u && list.capacity() / 4u > list.size()) std::vector<T>().swap(list);
    }
    std::vector<Entry> entries_;
    std::size_t taken_ = 0, usual_ = 0;
};

} // namespace mhf::psp::interpolation
