#pragma once

#include <cstdint>
#include <filesystem>
#include <ios>
#include <span>

namespace mhf::psp::hle::savedata {

// Keep the stream status through close: a buffered write can fail after write() returns.
template <typename Stream>
bool write_and_close(Stream &stream, std::span<const std::uint8_t> data) {
    if (!data.empty()) {
        stream.write(reinterpret_cast<const char *>(data.data()), static_cast<std::streamsize>(data.size()));
    }
    stream.flush();
    stream.close();
    return static_cast<bool>(stream);
}

// Keeps `from` a second time as `to`, replacing what was there. The copy is made beside it and takes its place only once
// it is whole: with the disk full, or the program ended meanwhile, the earlier `to` stays as it was. `link`: by a hard
// link where the file system has them (only for a file that is replaced, never written in place).
bool keep_copy(const std::filesystem::path &from, const std::filesystem::path &to, bool link);

} // namespace mhf::psp::hle::savedata
