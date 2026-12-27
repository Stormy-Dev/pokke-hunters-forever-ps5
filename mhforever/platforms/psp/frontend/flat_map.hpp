#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace mhf::psp {

// A small map from a key (never 0) to a plain value, for what the drawing thread looks up in every drawing command: key and
// value lie together in one table, so a lookup reads one place in memory where std::unordered_map follows a chain of them
// (with four players that alone was 6 % of their drawing threads). Nothing is ever taken out but everything at once.
template <class V> class FlatMap {
public:
    [[nodiscard]] bool empty() const { return size_ == 0; }
    [[nodiscard]] std::size_t size() const { return size_; }
    void clear() {
        if (size_ == 0) return;
        for (Slot &s : slots_) s.key = 0;
        size_ = 0;
    }
    [[nodiscard]] const V *find(std::uint64_t key) const {
        if (size_ == 0) return nullptr;
        const Slot &s = slots_[place(key)];
        return s.key == key ? &s.value : nullptr;
    }
    // The key's value; a new one as V makes it.
    V &operator[](std::uint64_t key) {
        if ((size_ + 1) * 2 > slots_.size()) grow();
        Slot &s = slots_[place(key)];
        if (s.key != key) {
            s.key = key;
            s.value = V{};
            ++size_;
        }
        return s.value;
    }

private:
    struct Slot {
        std::uint64_t key{};
        V value{};
    };
    [[nodiscard]] std::size_t place(std::uint64_t key) const {
        const std::size_t mask = slots_.size() - 1;
        std::size_t at = static_cast<std::size_t>((key * 0x9E3779B97F4A7C15ull) >> 32u) & mask;
        while (slots_[at].key != 0 && slots_[at].key != key) at = (at + 1) & mask;
        return at;
    }
    void grow() {
        std::vector<Slot> old(slots_.empty() ? 64 : slots_.size() * 2);
        old.swap(slots_);
        for (Slot &s : old) {
            if (s.key != 0) slots_[place(s.key)] = std::move(s);
        }
    }
    std::vector<Slot> slots_; // a power of two, at most half full
    std::size_t size_{};
};

} // namespace mhf::psp
