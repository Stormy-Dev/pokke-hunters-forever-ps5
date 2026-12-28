// Only region metadata: generates region data headers without reading game files.
//   mhfu_test_region_data <symbols.toml> <out> <disc>|unmapped        one release
//   mhfu_test_region_data --choice <out> <symbols.toml> <symbols.toml>...   a program that chooses one of these at its start
#include "emitter.hpp"
#include <filesystem>
#include <string_view>
#include <vector>

int main(int argc, char **argv) {
    using namespace mhf::psp::recomp;
    if (argc >= 5 && std::string_view(argv[1]) == "--choice") {
        std::vector<DiscRegionData> discs;
        for (int i = 3; i < argc; ++i) {
            const auto map = std::filesystem::absolute(argv[i]);
            discs.push_back({map.parent_path().filename().string(), region_data_entries(map)}); // regions/<disc>/symbols.toml
        }
        std::filesystem::create_directories(argv[2]);
        emit_region_choice("mhfu", discs, argv[2]);
        return 0;
    }
    if (argc != 4) return 2;
    std::filesystem::create_directories(argv[2]);
    auto entries = region_data_entries(argv[1]);
    if (std::string_view(argv[3]) == "unmapped") {
        for (auto &[name, address] : entries) address.reset();
    }
    emit_region_data("mhfu", entries, argv[2]);
}
