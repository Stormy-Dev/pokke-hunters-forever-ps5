// State kept per runtime (Runtime::state): one per runtime and type, made on first use, gone with its runtime; several
// runtimes side by side, as split screen runs them.
#include "mhf/psp/runtime.hpp"
#include "check.hpp"

#include <string>
#include <thread>
#include <vector>

namespace {

using mhf::psp::Runtime;

struct Counter {
    int value = 0;
};

int g_alive = 0;
struct Tracked {
    Runtime *owner;
    explicit Tracked(Runtime &rt) : owner(&rt) { ++g_alive; }
    ~Tracked() { --g_alive; }
};

// A state made by another's constructor is made first, so it outlives the one that uses it.
std::vector<const char *> g_gone;
struct Inner {
    ~Inner() { g_gone.push_back("inner"); }
};
struct Outer {
    Inner &inner;
    explicit Outer(Runtime &rt) : inner(rt.state<Inner>()) {}
    ~Outer() { g_gone.push_back("outer"); }
};

} // namespace

int main() {
    {
        Runtime a{{}};
        Runtime b{{}};
        a.state<Counter>().value = 3;
        MHF_CHECK(a.state<Counter>().value == 3);   // the same object each time
        MHF_CHECK(b.state<Counter>().value == 0);   // another runtime's own
        MHF_CHECK(&a.state<Tracked>() != &b.state<Tracked>());
        MHF_CHECK(a.state<Tracked>().owner == &a);  // made from its runtime
        MHF_CHECK(g_alive == 2);

        // Two runtimes' threads at once, each with its own.
        std::vector<std::thread> threads;
        for (Runtime *rt : {&a, &b}) {
            threads.emplace_back([rt] {
                for (int i = 0; i < 10000; ++i) ++rt->state<Counter>().value;
            });
        }
        for (std::thread &t : threads) t.join();
        MHF_CHECK(a.state<Counter>().value == 10003);
        MHF_CHECK(b.state<Counter>().value == 10000);

        // Each runtime's interrupts are its own.
        a.interrupt_flag().store(false);
        b.interrupt_flag().store(false);
        a.interrupt_flag().store(true);
        MHF_CHECK(!b.interrupt_flag().load());
    }
    MHF_CHECK(g_alive == 0); // gone with their runtimes

    {
        Runtime rt{{}};
        MHF_CHECK(rt.find_state<Outer>() == nullptr); // nothing made yet
        Outer &outer = rt.state<Outer>();
        MHF_CHECK(rt.find_state<Outer>() == &outer);
        MHF_CHECK(&outer.inner == rt.find_state<Inner>());
    }
    MHF_CHECK(g_gone.size() == 2 && std::string(g_gone[0]) == "outer" && std::string(g_gone[1]) == "inner");
    return mhf::test::finish("test_runtime_state");
}
