#pragma once

// The ad hoc sockets of the PSP over a network inside this process (core/net LocalNetwork), for several runtimes in one
// program (split screen). Every console is a member of one room of the network, named after its MAC; datagrams and the
// streams' packets are messages between members. Nothing waits: a call that cannot be done yet says "would block", as
// over the relay. docs/08-multiplayer.md section 1.7.

#include "adhoc_sockets.hpp"

#include "net/local_network.hpp"

#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace mhf::psp::adhoc {

class LocalSockets final : public Sockets {
public:
    struct Config {
        std::shared_ptr<net::LocalNetwork> network;
        Mac mac{};            // this console's virtual MAC (each console its own)
        std::string nickname; // only for the name of the member
    };

    // What a datagram waits in and what a stream may have under way before its reader catches up.
    static constexpr std::size_t kMaxQueuedDatagrams = 256;
    static constexpr std::uint32_t kStreamWindow = 256 * 1024;
    static constexpr std::uint32_t kStreamChunk = 50 * 1024; // as much as one send of the relay takes
    static constexpr std::size_t kMaxBacklog = 16;

    explicit LocalSockets(Config config);
    ~LocalSockets() override;
    LocalSockets(const LocalSockets &) = delete;
    LocalSockets &operator=(const LocalSockets &) = delete;

    [[nodiscard]] std::int64_t pdp_create(std::uint16_t port) override;
    [[nodiscard]] std::uint32_t pdp_delete(int id) override;
    [[nodiscard]] std::uint32_t pdp_send(int id, const Mac &destination, std::uint16_t port, const std::uint8_t *data, std::uint32_t length) override;
    [[nodiscard]] std::uint32_t pdp_recv(int id, Mac &source, std::uint16_t &port, std::uint8_t *buffer, std::uint32_t &length) override;

    [[nodiscard]] std::int64_t ptp_open(std::uint16_t source_port, const Mac &destination, std::uint16_t destination_port) override;
    [[nodiscard]] std::int64_t ptp_listen(std::uint16_t source_port) override;
    [[nodiscard]] std::uint32_t ptp_connect(int id) override;
    [[nodiscard]] std::int64_t ptp_accept(int id, Mac &peer, std::uint16_t &port) override;
    [[nodiscard]] std::uint32_t ptp_send(int id, const std::uint8_t *data, std::uint32_t &length) override;
    [[nodiscard]] std::uint32_t ptp_recv(int id, std::uint8_t *buffer, std::uint32_t &length) override;
    [[nodiscard]] std::uint32_t ptp_flush(int id) override;
    [[nodiscard]] std::uint32_t ptp_close(int id) override;
    [[nodiscard]] std::vector<PtpStat> ptp_stats() override;

    void close_all() override;
    void pump_writes() override;
    [[nodiscard]] bool empty() const override;

    struct Socket;

private:
    [[nodiscard]] Socket *find(int id) const;
    [[nodiscard]] Socket *find_key(std::uint32_t key, net::MemberId from) const;
    [[nodiscard]] int allocate(std::unique_ptr<Socket> socket); // 0 when full
    [[nodiscard]] bool port_in_use(int kind, std::uint16_t port) const;
    [[nodiscard]] std::uint16_t ephemeral_port() const;
    [[nodiscard]] std::optional<net::MemberId> member_of(const Mac &mac) const;
    bool post(net::MemberId to, const std::vector<std::uint8_t> &message);
    void take_in(net::MemberId from, const std::vector<std::uint8_t> &message);
    void pump();
    void close(int id);

    Config config_;
    std::unique_ptr<net::Room> room_; // null when the network has no room for one more console
    mutable std::mutex mutex_;
    std::array<std::unique_ptr<Socket>, kMaxSockets> table_{};
    std::uint32_t next_key_ = 1;
};

} // namespace mhf::psp::adhoc
