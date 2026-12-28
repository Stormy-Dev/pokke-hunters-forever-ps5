#include "files.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <fstream>
#include <memory>
#include <system_error>
#include <utility>
#include <vector>

namespace mhf::psp::setup {

namespace fs = std::filesystem;

namespace {

constexpr std::uint64_t kMargin = 64ull << 20; // left free for saves and logs

SetupError cannot_read(const fs::path &what) {
    return {SetupErrorCode::disc_gone, "Could not read " + shown(what) + ".",
            "If it is on a USB drive, connect the drive again. Otherwise copy the file again."};
}

constexpr const char *kMakeRoom = "Delete games or files you no longer need, then try again.";

// A new file, whose errors keep their reason (a stream's do not).
class Output {
public:
    explicit Output(const fs::path &file) {
        errno = 0;
#ifdef _WIN32
        file_.reset(_wfopen(file.c_str(), L"wb"));
#else
        file_.reset(std::fopen(file.c_str(), "wb"));
#endif
        note(file_ != nullptr);
    }
    void write(const void *data, std::size_t bytes) {
        if (error_ != 0) return;
        errno = 0;
        note(std::fwrite(data, 1, bytes, file_.get()) == bytes);
    }
    // 0, or the errno of what failed first. The last bytes may only fail here.
    int close() {
        if (file_ != nullptr) {
            errno = 0;
            const bool closed = std::fclose(file_.release()) == 0;
            if (error_ == 0) note(closed);
        }
        return error_;
    }
    [[nodiscard]] int error() const { return error_; }

private:
    struct Close {
        void operator()(std::FILE *f) const { std::fclose(f); }
    };
    void note(bool ok) {
        if (!ok) error_ = errno != 0 ? errno : EIO;
    }
    std::unique_ptr<std::FILE, Close> file_;
    int error_ = 0;
};

// Gives the finished .part its name; without one, or with an error, it is removed.
SetupError put_in_place(const fs::path &part, const fs::path &file, SetupError error) {
    std::error_code ec;
    if (!error) {
        fs::rename(part, file, ec);
        if (!ec) return {};
        error = write_error(ec.default_error_condition().value(), file);
    }
    fs::remove(part, ec);
    return error;
}

fs::path part_of(const fs::path &file) {
    fs::path part = file;
    part += ".part";
    return part;
}

} // namespace

std::string shown(const fs::path &path) {
    const std::u8string text = path.u8string();
    return {text.begin(), text.end()};
}

SetupError check_space(const fs::path &folder, std::uint64_t bytes) {
    std::error_code ec;
    fs::path there = folder;
    while (!fs::exists(there, ec) && there.has_relative_path()) there = there.parent_path();
    const fs::space_info space = fs::space(there, ec);
    if (ec || space.available == static_cast<std::uintmax_t>(-1) || space.capacity == 0) return {};
    if (space.available >= bytes + kMargin) return {};
    const auto mb = [](std::uint64_t n) { return std::to_string((n + (1ull << 20) - 1) >> 20) + " MB"; };
    return {SetupErrorCode::no_space, "Not enough free space: " + mb(bytes + kMargin) + " are needed, " + mb(space.available) + " are free.",
            kMakeRoom};
}

SetupError write_error(int code, const fs::path &file) {
    bool full = code == ENOSPC;
#ifdef EDQUOT
    full = full || code == EDQUOT;
#endif
    if (full) return {SetupErrorCode::no_space, "There is not enough free space to write " + shown(file) + ".", kMakeRoom};
    return {SetupErrorCode::write_failed, "Could not write to " + shown(file) + ".", "Check that the drive is still connected, then try again."};
}

SetupError write_whole(const fs::path &file, std::span<const std::uint8_t> data) {
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    const fs::path part = part_of(file);
    Output out(part);
    out.write(data.data(), data.size());
    const int code = out.close();
    return put_in_place(part, file, code != 0 ? write_error(code, file) : SetupError{});
}

SetupError copy_whole(const fs::path &from, const fs::path &to, const Control &control) {
    std::error_code ec;
    const std::uint64_t size = fs::file_size(from, ec);
    if (ec) return cannot_read(from);
    if (fs::equivalent(from, to, ec)) return {};
    if (SetupError error = check_space(to.parent_path(), size)) return error;
    fs::create_directories(to.parent_path(), ec);
    const fs::path part = part_of(to);
    const auto copy = [&]() -> SetupError {
        std::ifstream in(from, std::ios::binary);
        if (!in) return cannot_read(from);
        Output out(part);
        if (out.error() != 0) return write_error(out.error(), to);
        std::vector<char> buffer(4u << 20);
        for (std::uint64_t done = 0; done != size;) {
            if (control.stopped()) return stopped_error();
            const auto n = static_cast<std::size_t>(std::min<std::uint64_t>(size - done, buffer.size()));
            in.read(buffer.data(), static_cast<std::streamsize>(n));
            if (static_cast<std::size_t>(in.gcount()) != n) return cannot_read(from);
            out.write(buffer.data(), n);
            if (out.error() != 0) return write_error(out.error(), to);
            done += n;
            control.tell(SetupStep::copy_files, done, size, shown(from.filename()));
        }
        const int code = out.close();
        return code != 0 ? write_error(code, to) : SetupError{};
    };
    return put_in_place(part, to, copy());
}

} // namespace mhf::psp::setup
