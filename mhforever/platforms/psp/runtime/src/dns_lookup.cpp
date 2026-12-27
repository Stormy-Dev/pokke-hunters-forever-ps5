#include "dns_lookup.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <random>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace mhf::psp::adhoc::dns {
namespace {

constexpr std::size_t kHeader = 12;
constexpr std::size_t kMaxReply = 512;

std::uint16_t be16(const std::uint8_t *p) { return static_cast<std::uint16_t>(p[0] << 8 | p[1]); }

// Past the name at `at` (labels or a pointer), or 0 if it runs past `size`.
std::size_t skip_name(const std::uint8_t *m, std::size_t size, std::size_t at) {
    while (at < size) {
        const std::uint8_t len = m[at];
        if (len == 0) return at + 1;
        if ((len & 0xC0) == 0xC0) return at + 2 <= size ? at + 2 : 0;
        if ((len & 0xC0) != 0) return 0;
        at += 1u + len;
    }
    return 0;
}

} // namespace

std::vector<std::uint8_t> a_query(std::string_view name, std::uint16_t id) {
    if (!name.empty() && name.back() == '.') name.remove_suffix(1);
    if (name.empty() || name.size() > 253) return {};
    std::vector<std::uint8_t> q{static_cast<std::uint8_t>(id >> 8), static_cast<std::uint8_t>(id), 0x01, 0x00, // recursion
                                0, 1, 0, 0, 0, 0, 0, 0};
    for (std::size_t start = 0; start <= name.size();) {
        const std::size_t dot = std::min(name.find('.', start), name.size());
        const std::size_t len = dot - start;
        if (len == 0 || len > 63) return {};
        q.push_back(static_cast<std::uint8_t>(len));
        for (std::size_t i = start; i < dot; ++i) {
            const char c = name[i];
            const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
            if (!ok) return {};
            q.push_back(static_cast<std::uint8_t>(c));
        }
        start = dot + 1;
    }
    q.insert(q.end(), {0, 0, 1, 0, 1}); // end of name, type A, class IN
    return q;
}

std::optional<std::uint32_t> a_answer(const std::uint8_t *m, std::size_t size, std::uint16_t id) {
    if (size < kHeader || be16(m) != id || (m[2] & 0x80) == 0 || (m[3] & 0x0F) != 0) return std::nullopt;
    const unsigned questions = be16(m + 4), answers = be16(m + 6);
    std::size_t at = kHeader;
    for (unsigned i = 0; i < questions; ++i) {
        at = skip_name(m, size, at);
        if (at == 0 || at + 4 > size) return std::nullopt;
        at += 4;
    }
    for (unsigned i = 0; i < answers; ++i) {
        at = skip_name(m, size, at);
        if (at == 0 || at + 10 > size) return std::nullopt;
        const std::uint16_t type = be16(m + at), klass = be16(m + at + 2), length = be16(m + at + 8);
        at += 10;
        if (at + length > size) return std::nullopt;
        if (type == 1 && klass == 1 && length == 4) { // a CNAME before it is skipped
            std::uint32_t address = 0;
            std::memcpy(&address, m + at, 4);
            return address;
        }
        at += length;
    }
    return std::nullopt;
}

std::optional<std::uint32_t> lookup_a(std::string_view name, const std::vector<std::uint32_t> &servers, int timeout_ms) {
    static thread_local std::minstd_rand ids(static_cast<std::uint32_t>(std::chrono::steady_clock::now().time_since_epoch().count()));
    for (const std::uint32_t server : servers) {
        const auto id = static_cast<std::uint16_t>(ids());
        const std::vector<std::uint8_t> q = a_query(name, id);
        if (q.empty()) return std::nullopt;
#if defined(_WIN32)
        const SOCKET fd = socket(AF_INET, SOCK_DGRAM, 0);
        if (fd == INVALID_SOCKET) continue;
#else
        const int fd = socket(AF_INET, SOCK_DGRAM, 0);
        if (fd < 0) continue;
#endif
        sockaddr_in to{};
        to.sin_family = AF_INET;
        to.sin_port = htons(53);
        to.sin_addr.s_addr = server;
        std::optional<std::uint32_t> found;
        if (sendto(fd, reinterpret_cast<const char *>(q.data()), static_cast<int>(q.size()), 0, reinterpret_cast<const sockaddr *>(&to),
                   sizeof to) == static_cast<int>(q.size())) {
            const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
            for (;;) { // a late reply to an earlier question is not this one's
                const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(until - std::chrono::steady_clock::now()).count();
                if (left <= 0) break;
#if defined(_WIN32)
                WSAPOLLFD p{fd, POLLIN, 0};
                if (WSAPoll(&p, 1, static_cast<int>(left)) != 1) break;
#else
                pollfd p{fd, POLLIN, 0};
                if (poll(&p, 1, static_cast<int>(left)) != 1) break;
#endif
                std::uint8_t reply[kMaxReply];
                const auto got = recv(fd, reinterpret_cast<char *>(reply), sizeof reply, 0);
                if (got <= 0) break;
                found = a_answer(reply, static_cast<std::size_t>(got), id);
                if (found) break;
            }
        }
#if defined(_WIN32)
        closesocket(fd);
#else
        close(fd);
#endif
        if (found) return found;
    }
    return std::nullopt;
}

} // namespace mhf::psp::adhoc::dns
