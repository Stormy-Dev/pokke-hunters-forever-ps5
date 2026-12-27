#include "adhoc_link_local.hpp"

#include <cstdio>

namespace mhf::psp::adhoc {

namespace local {

namespace {
constexpr const char *kHex = "0123456789ABCDEF";

int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
} // namespace

net::RoomDescription description(int max_members) {
    net::RoomDescription d;
    d.game_id = "psp-adhoc";
    d.mode = net::Mode::Packets;
    d.max_members = max_members;
    return d;
}

std::string member_name(const Mac &mac, const std::string &nickname) {
    std::string name;
    for (const std::uint8_t b : mac) {
        name.push_back(kHex[b >> 4]);
        name.push_back(kHex[b & 15]);
    }
    return name + nickname;
}

bool parse_member_name(const std::string &name, Mac &mac, std::string &nickname) {
    if (name.size() < 12) return false;
    for (std::size_t i = 0; i < mac.size(); ++i) {
        const int high = hex_digit(name[2 * i]), low = hex_digit(name[2 * i + 1]);
        if (high < 0 || low < 0) return false;
        mac[i] = static_cast<std::uint8_t>(high << 4 | low);
    }
    nickname = name.substr(12);
    return true;
}

std::string group_code(const GroupName &group) {
    std::string code = kGroupPrefix;
    for (const char c : group) {
        const auto b = static_cast<std::uint8_t>(c);
        code.push_back(kHex[b >> 4]);
        code.push_back(kHex[b & 15]);
    }
    return code;
}

std::unique_ptr<net::Room> enter(net::LocalNetwork &network, const std::string &code, int max_members, const std::string &name) {
    // Another console may create or empty the room between the two calls: try again then.
    for (int attempt = 0; attempt < 8; ++attempt) {
        net::JoinError error{};
        if (auto room = network.join(code, description(max_members), name, &error)) return room;
        if (error != net::JoinError::NoSuchRoom) return nullptr;
        if (auto room = network.create(code, description(max_members), name, &error)) return room;
        if (error != net::JoinError::AlreadyExists) return nullptr;
    }
    return nullptr;
}

} // namespace local

namespace {

GroupName group_of(const std::string &code) {
    GroupName group{};
    const std::size_t start = std::char_traits<char>::length(local::kGroupPrefix);
    if (code.size() != start + 2 * group.size()) return group;
    for (std::size_t i = 0; i < group.size(); ++i) {
        const char high = code[start + 2 * i], low = code[start + 2 * i + 1];
        const auto digit = [](char c) { return c >= 'A' ? c - 'A' + 10 : c - '0'; };
        group[i] = static_cast<char>(digit(high) << 4 | digit(low));
    }
    return group;
}

} // namespace

LocalLink::LocalLink(Config config) : config_(std::move(config)) {}

LocalLink::~LocalLink() { leave_group(); }

void LocalLink::leave_group() {
    std::lock_guard lock(mutex_);
    group_.reset(); // the others see this console leave
}

void LocalLink::request_connect(const GroupName &group) {
    leave_group();
    if (!config_.network) return;
    auto room = local::enter(*config_.network, local::group_code(group), local::kMaxGroupMembers,
                             local::member_name(config_.mac, config_.nickname));
    std::lock_guard lock(mutex_);
    if (!room) {
        // The group is full: as when a server refuses it, the game hears it was cut off.
        LinkEvent e;
        e.kind = LinkEvent::Kind::Error;
        events_.push_back(e);
        return;
    }
    // As a server says it: every member already there, then who leads the group (the first to come, still in it).
    Mac leader = config_.mac;
    bool first = true;
    for (const net::Member &m : room->members()) {
        Mac mac{};
        std::string nickname;
        if (!local::parse_member_name(m.name, mac, nickname)) continue;
        if (first) leader = mac;
        first = false;
        if (m.id == room->self()) continue;
        if (mac == config_.mac) std::fprintf(stderr, "[net] another console in this group has the same MAC: give each one its own\n");
        LinkEvent e;
        e.kind = LinkEvent::Kind::Connect;
        e.mac = mac;
        e.id = m.id;
        e.nickname = nickname;
        events_.push_back(e);
    }
    LinkEvent e;
    e.kind = LinkEvent::Kind::LeaderMac;
    e.mac = leader;
    events_.push_back(e);
    group_ = std::move(room);
}

void LocalLink::request_disconnect() { leave_group(); }

void LocalLink::request_scan() {
    std::vector<net::RoomListing> rooms;
    if (config_.network) rooms = config_.network->rooms(local::kGroupPrefix);
    std::lock_guard lock(mutex_);
    for (const net::RoomListing &room : rooms) {
        Mac leader{};
        std::string nickname;
        if (room.members.empty() || !local::parse_member_name(room.members.front().name, leader, nickname)) continue;
        LinkEvent e;
        e.kind = LinkEvent::Kind::Scan;
        e.group = group_of(room.code);
        e.mac = leader;
        events_.push_back(e);
    }
    LinkEvent done;
    done.kind = LinkEvent::Kind::ScanComplete;
    events_.push_back(done);
}

void LocalLink::request_chat(const std::string &message) {
    std::lock_guard lock(mutex_);
    if (!group_) return;
    group_->send(net::kEveryone, net::Delivery::Reliable, {reinterpret_cast<const std::uint8_t *>(message.data()), message.size()});
}

std::vector<LinkEvent> LocalLink::take_events() {
    std::lock_guard lock(mutex_);
    while (group_) { // a group's room carries only the chat (the sockets have a room of their own)
        const auto message = group_->receive();
        if (!message) break;
        LinkEvent e;
        e.kind = LinkEvent::Kind::Chat;
        e.message.assign(message->data.begin(), message->data.end());
        for (const net::Member &m : group_->members()) {
            Mac mac{};
            if (m.id == message->from) (void)local::parse_member_name(m.name, mac, e.nickname);
        }
        events_.push_back(std::move(e));
    }
    while (group_) {
        const auto change = group_->next_event();
        if (!change) break;
        LinkEvent e;
        e.id = change->member.id;
        if (change->kind == net::RoomEvent::Kind::Joined) {
            e.kind = LinkEvent::Kind::Connect;
            if (!local::parse_member_name(change->member.name, e.mac, e.nickname)) continue;
        } else {
            e.kind = LinkEvent::Kind::Disconnect;
        }
        events_.push_back(e);
    }
    std::vector<LinkEvent> out;
    out.swap(events_);
    return out;
}

} // namespace mhf::psp::adhoc
