// mhfu_find_poison: where the quest's code takes the poison's damage (poison_write.hpp), for poison_map.py.
//
// usage: mhfu_find_poison <file> <offset> <size>     prints "<index of the instruction> <register>"
#include "poison_write.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <vector>

int main(int argc, char **argv) {
    if (argc != 4) {
        std::fprintf(stderr, "usage: %s <file> <offset> <size>\n", argv[0]);
        return 2;
    }
    const std::size_t size = std::strtoul(argv[3], nullptr, 0) / 4u * 4u;
    std::vector<char> bytes(size);
    std::ifstream in(argv[1], std::ios::binary);
    in.seekg(std::strtol(argv[2], nullptr, 0));
    if (!in.read(bytes.data(), static_cast<std::streamsize>(size))) {
        std::fprintf(stderr, "cannot read %s\n", argv[1]);
        return 1;
    }
    std::vector<std::uint32_t> code(size / 4u);
    std::memcpy(code.data(), bytes.data(), size);
    const auto write = mhf::mhfu::find_poison_write(code);
    if (!write) {
        std::fprintf(stderr, "expected one poison write\n");
        return 1;
    }
    std::printf("%zu %u\n", write->index, write->monster);
    return 0;
}
