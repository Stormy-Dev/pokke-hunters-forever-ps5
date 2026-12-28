// Region data for several releases in one program (mhf/psp/region_data.hpp), with made-up entries. Run once per release:
// what is the same on every disc is a constant, the rest is the chosen disc's, the choice is made once, and a value read
// before it ends the program (`unchosen`).

#include "mhf/psp/region_data.hpp"

#include "check.hpp"

#include <csignal>
#include <string_view>

namespace {

using Entry = mhf::psp::RegionEntry<2>;
using Value = std::optional<std::uint32_t>;
constexpr std::array<std::string_view, 2> kDiscs{"TEST00001", "TEST00002"};
constexpr Entry kSame{{0x100u, 0x100u}};
constexpr Entry kDiffers{{0x200u, 0x300u}};
constexpr Entry kOnlyFirst{{0x400u, std::nullopt}};
constexpr Entry kNowhere{{std::nullopt, std::nullopt}};

// Constants, as in a program for one release.
static_assert(kSame && *kSame == 0x100u && kSame.value_or(0) == 0x100u && Value(kSame) == 0x100u);
static_assert(kDiffers.has_value() && kDiffers);
static_assert(!kNowhere && kNowhere.value_or(7) == 7u && !Value(kNowhere));

// Whether an expression with `entry` is a constant one.
template <const Entry &entry> concept ConstantPresence = requires { typename std::bool_constant<(static_cast<void>(entry.has_value()), true)>; };
template <const Entry &entry> concept ConstantValue = requires { typename std::bool_constant<(static_cast<void>(entry.value_or(0)), true)>; };
static_assert(ConstantPresence<kSame> && ConstantPresence<kDiffers> && ConstantPresence<kNowhere>);
static_assert(ConstantValue<kSame> && ConstantValue<kNowhere>);
static_assert(!ConstantPresence<kOnlyFirst> && !ConstantValue<kOnlyFirst> && !ConstantValue<kDiffers>);

} // namespace

int main(int argc, char **argv) {
    const std::string_view run = argc == 2 ? argv[1] : "";
    if (run == "unchosen") {
        std::signal(SIGABRT, [](int) { std::_Exit(0); });
        (void)kDiffers.value_or(0);
        return 1; // it went on with a value of no release
    }
    if (run != "first" && run != "second") return 2;
    const std::size_t index = run == "first" ? 0 : 1;
    MHF_CHECK(!mhf::psp::choose_release(kDiscs, ""));
    MHF_CHECK(!mhf::psp::choose_release(kDiscs, "TEST00003")); // leaves nothing chosen
    MHF_CHECK(mhf::psp::choose_release(kDiscs, kDiscs[index]));
    MHF_CHECK(mhf::psp::choose_release(kDiscs, kDiscs[index]));      // the same again is fine
    MHF_CHECK(!mhf::psp::choose_release(kDiscs, kDiscs[1 - index])); // another is not
    MHF_CHECK(mhf::psp::chosen_release() == index);

    MHF_CHECK(*kSame == 0x100u);
    MHF_CHECK(*kDiffers == (index == 0 ? 0x200u : 0x300u));
    MHF_CHECK(kOnlyFirst.has_value() == (index == 0));
    MHF_CHECK(kOnlyFirst.value_or(9) == (index == 0 ? 0x400u : 9u));
    Value value = kDiffers;
    MHF_CHECK(value == *kDiffers);
    value = kOnlyFirst;
    MHF_CHECK(value.has_value() == (index == 0));
    return mhf::test::finish("region_choice");
}
