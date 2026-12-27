#pragma once

// AdhocLink over a network inside this process (core/net LocalNetwork): several runtimes in one program meet without an
// ad hoc server, as split screen needs them. Every ad hoc group is a room of the network; scanning lists those rooms.
// docs/08-multiplayer.md section 1.7.

#include "adhocctl.hpp"

#include "net/local_network.hpp"

#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace mhf::psp::adhoc {

// How the PSP adapter uses a local network: the codes of its rooms and what a member's name holds.
namespace local {
inline constexpr const char *kGroupPrefix = "psp-adhoc/group/"; // + the group name's 8 bytes in hex
inline constexpr const char *kSocketsRoom = "psp-adhoc/sockets"; // every console's sockets, whatever its group
inline constexpr int kMaxGroupMembers = 16;
inline constexpr int kMaxConsoles = 64;
// Every PSP room has this description, so any two consoles of one network meet (the games tell their halls apart).
[[nodiscard]] net::RoomDescription description(int max_members);
// A member is named after its console: the MAC in 12 hex digits, then the nickname.
[[nodiscard]] std::string member_name(const Mac &mac, const std::string &nickname);
// False when `name` does not start with a MAC.
[[nodiscard]] bool parse_member_name(const std::string &name, Mac &mac, std::string &nickname);
[[nodiscard]] std::string group_code(const GroupName &group);
// Joins the room `code`, or creates it when nobody is in it. Null when it is full.
[[nodiscard]] std::unique_ptr<net::Room> enter(net::LocalNetwork &network, const std::string &code, int max_members,
                                               const std::string &name);
} // namespace local

class LocalLink final : public AdhocLink {
public:
    struct Config {
        std::shared_ptr<net::LocalNetwork> network;
        std::string nickname;
        Mac mac{};
    };

    explicit LocalLink(Config config);
    ~LocalLink() override;
    LocalLink(const LocalLink &) = delete;
    LocalLink &operator=(const LocalLink &) = delete;

    void request_connect(const GroupName &group) override;
    void request_disconnect() override;
    void request_scan() override;
    void request_chat(const std::string &message) override;
    std::vector<LinkEvent> take_events() override;
    [[nodiscard]] bool online() const override { return config_.network != nullptr; }

private:
    void leave_group();

    Config config_;
    std::mutex mutex_;
    std::unique_ptr<net::Room> group_; // the group joined, if any
    std::vector<LinkEvent> events_;
};

} // namespace mhf::psp::adhoc
