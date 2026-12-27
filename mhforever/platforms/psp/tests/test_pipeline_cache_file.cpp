// The pipeline cache's file (frontend/pipeline_cache_file.hpp): what was packed comes back; a file with any byte changed,
// cut short, longer or from before there was a header gives nothing. And its writer: never in the caller's way, nothing
// written twice.

#include "pipeline_cache_file.hpp"

#include "check.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <sys/stat.h>
#endif

namespace {

namespace fs = std::filesystem;
using namespace mhf::psp::vk;

std::vector<char> bytes(const fs::path &path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

void check_writer(const std::vector<char> &data) {
    const fs::path dir = fs::temp_directory_path() / ("mhf_pipeline_cache_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir);
    const std::string path = (dir / "pipelines.bin").string();
    std::vector<char> more = data;
    more.push_back('x');
    {
        PipelineCacheWriter writer;
        MHF_CHECK(writer.write(path, data));
        writer.finish();
        MHF_CHECK(!writer.busy());
        MHF_CHECK(bytes(path) == pack_pipeline_cache(data));
        MHF_CHECK(!fs::exists(path + ".tmp"));
        MHF_CHECK(!writer.write(path, data)); // the file has it
        MHF_CHECK(writer.write(path, more));
    } // the destructor waits for the write
    MHF_CHECK(bytes(path) == pack_pipeline_cache(more));
    {
        PipelineCacheWriter writer;
        writer.holds(more); // read when the program started
        MHF_CHECK(!writer.write(path, more));
        // Where nothing can be written the next try is made again, though the data is the same.
        const std::string nowhere = (dir / "missing" / "pipelines.bin").string();
        MHF_CHECK(writer.write(nowhere, data));
        MHF_CHECK(writer.write(nowhere, data));
    }
#ifndef _WIN32
    { // A disk that stands still: a pipe takes nothing until it is read. The caller goes on meanwhile.
        const std::string slow = (dir / "slow.bin").string();
        MHF_CHECK(mkfifo((slow + ".tmp").c_str(), 0600) == 0);
        PipelineCacheWriter writer;
        MHF_CHECK(writer.write(slow, data));
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        MHF_CHECK(writer.busy());
        MHF_CHECK(bytes(slow + ".tmp") == pack_pipeline_cache(data));
        writer.finish();
        MHF_CHECK(!writer.busy());
    }
#endif
    std::error_code ec;
    fs::remove_all(dir, ec);
}

} // namespace

int main() {
    std::vector<char> data(3000);
    for (std::size_t i = 0; i < data.size(); ++i) data[i] = static_cast<char>(i * 7 + i / 256);
    const std::vector<char> file = pack_pipeline_cache(data);
    const auto back = unpack_pipeline_cache(file);
    MHF_CHECK(back.size() == data.size() && std::equal(back.begin(), back.end(), data.begin()));

    bool refused = true;
    for (std::size_t i = 0; i < file.size(); ++i) {
        for (const int bit : {0, 3, 7}) {
            std::vector<char> damaged = file;
            damaged[i] = static_cast<char>(damaged[i] ^ (1 << bit));
            refused = refused && unpack_pipeline_cache(damaged).empty();
        }
    }
    MHF_CHECK(refused);
    bool cut = true;
    for (std::size_t size = 0; size < file.size(); ++size) cut = cut && unpack_pipeline_cache(std::span(file).first(size)).empty();
    MHF_CHECK(cut);
    std::vector<char> longer = file;
    longer.push_back(0);
    MHF_CHECK(unpack_pipeline_cache(longer).empty());
    // Blocks that never reached the disk read as zeros.
    std::vector<char> holes = file;
    std::fill(holes.begin() + 1024, holes.begin() + 2048, '\0');
    MHF_CHECK(unpack_pipeline_cache(holes).empty());
    MHF_CHECK(unpack_pipeline_cache(data).empty()); // the driver's data alone: a file from before
    check_writer(data);
    return mhf::test::finish("test_pipeline_cache_file");
}
