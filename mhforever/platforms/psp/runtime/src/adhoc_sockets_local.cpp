#include "adhoc_sockets_local.hpp"

#include "adhoc_link_local.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <random>

namespace mhf::psp::adhoc {

namespace {

// The messages between two consoles' sockets: a kind, then its fields (little endian), then any data. A key names one
// end of a stream on the console that made it.
enum Kind : std::uint8_t {
    kDatagram = 1, // source MAC, source port, destination port, data
    kRequest = 2,  // the connecting end's key, its MAC, its port, the port it connects to
    kAccept = 3,   // the connecting end's key, the accepting end's key
    kRefuse = 4,   // the connecting end's key
    kData = 5,     // the receiving end's key, data
    kCredit = 6,   // the sending end's key, bytes read
    kClose = 7,    // the other end's key
};

class Writer {
public:
    explicit Writer(Kind kind) { bytes.push_back(kind); }
    Writer &u16(std::uint16_t v) {
        bytes.push_back(static_cast<std::uint8_t>(v));
        bytes.push_back(static_cast<std::uint8_t>(v >> 8));
        return *this;
    }
    Writer &u32(std::uint32_t v) {
        for (int i = 0; i < 4; ++i) bytes.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
        return *this;
    }
    Writer &mac(const Mac &m) {
        bytes.insert(bytes.end(), m.begin(), m.end());
        return *this;
    }
    Writer &data(const std::uint8_t *p, std::size_t n) {
        bytes.insert(bytes.end(), p, p + n);
        return *this;
    }
    std::vector<std::uint8_t> bytes;
};

class Reader {
public:
    explicit Reader(const std::vector<std::uint8_t> &b) : bytes_(b) {}
    bool u16(std::uint16_t &v) {
        if (left() < 2) return false;
        v = static_cast<std::uint16_t>(bytes_[at_] | bytes_[at_ + 1] << 8);
        at_ += 2;
        return true;
    }
    bool u32(std::uint32_t &v) {
        if (left() < 4) return false;
        v = 0;
        for (int i = 0; i < 4; ++i) v |= static_cast<std::uint32_t>(bytes_[at_ + static_cast<std::size_t>(i)]) << (8 * i);
        at_ += 4;
        return true;
    }
    bool mac(Mac &m) {
        if (left() < m.size()) return false;
        std::copy_n(bytes_.begin() + static_cast<std::ptrdiff_t>(at_), m.size(), m.begin());
        at_ += m.size();
        return true;
    }
    [[nodiscard]] const std::uint8_t *rest() const { return bytes_.data() + at_; }
    [[nodiscard]] std::size_t left() const { return bytes_.size() - at_; }

private:
    const std::vector<std::uint8_t> &bytes_;
    std::size_t at_ = 1; // after the kind
};

bool is_zero(const Mac &mac) {
    return std::all_of(mac.begin(), mac.end(), [](std::uint8_t b) { return b == 0; });
}

} // namespace

struct LocalSockets::Socket {
    enum Kind { Pdp, PtpClient, PtpListen, PtpAccepted } kind = Pdp;
    std::uint16_t local_port = 0;
    Mac peer{};
    std::uint16_t peer_port = 0;
    PtpState state = PtpState::Closed;

    struct Datagram {
        Mac from{};
        std::uint16_t port = 0;
        std::vector<std::uint8_t> data;
    };
    std::deque<Datagram> datagrams; // PDP

    // Streams.
    std::uint32_t key = 0;
    net::MemberId peer_member = 0;
    std::uint32_t peer_key = 0;
    std::deque<std::uint8_t> received;
    std::uint32_t in_flight = 0; // sent, not yet read by the other end
    bool peer_closed = false;    // the other end closed, or its console left
    bool refused = false;        // a connection request nobody took

    struct Request {
        net::MemberId member = 0;
        Mac mac{};
        std::uint16_t port = 0;
        std::uint32_t key = 0;
    };
    std::deque<Request> backlog; // listening
};

LocalSockets::LocalSockets(Config config) : config_(std::move(config)) {
    if (config_.network) {
        room_ = local::enter(*config_.network, local::kSocketsRoom, local::kMaxConsoles, local::member_name(config_.mac, config_.nickname));
    }
    if (room_) {
        for (const net::Member &m : room_->members()) {
            Mac mac{};
            std::string nickname;
            if (m.id != room_->self() && local::parse_member_name(m.name, mac, nickname) && mac == config_.mac) {
                std::fprintf(stderr, "[net] another console on this local network has the same MAC: give each one its own\n");
            }
        }
    }
}

LocalSockets::~LocalSockets() {
    close_all();
    room_.reset(); // the others see this console leave: its streams end
}

// ---------------------------------------------------------------- the table

LocalSockets::Socket *LocalSockets::find(int id) const {
    if (id < 1 || id > kMaxSockets) return nullptr;
    return table_[static_cast<std::size_t>(id - 1)].get();
}

LocalSockets::Socket *LocalSockets::find_key(std::uint32_t key, net::MemberId from) const {
    for (const auto &s : table_) {
        if (s && s->key == key && s->kind != Socket::Pdp && s->kind != Socket::PtpListen && s->peer_member == from) return s.get();
    }
    return nullptr;
}

int LocalSockets::allocate(std::unique_ptr<Socket> socket) {
    for (int i = 0; i < kMaxSockets; ++i) {
        if (!table_[static_cast<std::size_t>(i)]) {
            table_[static_cast<std::size_t>(i)] = std::move(socket);
            return i + 1;
        }
    }
    return 0;
}

bool LocalSockets::port_in_use(int kind, std::uint16_t port) const {
    return std::any_of(table_.begin(), table_.end(), [&](const std::unique_ptr<Socket> &s) { return s && s->kind == kind && s->local_port == port; });
}

std::uint16_t LocalSockets::ephemeral_port() const {
    static thread_local std::mt19937 rng{std::random_device{}()};
    for (int attempt = 0; attempt < 100; ++attempt) {
        const auto port = static_cast<std::uint16_t>(40000 + rng() % 10000);
        if (!port_in_use(Socket::Pdp, port)) return port;
    }
    return 40000;
}

bool LocalSockets::empty() const {
    std::lock_guard lock(mutex_);
    return std::all_of(table_.begin(), table_.end(), [](const std::unique_ptr<Socket> &s) { return s == nullptr; });
}

// ---------------------------------------------------------------- the network

std::optional<net::MemberId> LocalSockets::member_of(const Mac &mac) const {
    if (!room_) return std::nullopt;
    for (const net::Member &m : room_->members()) {
        Mac found{};
        std::string nickname;
        if (m.id != room_->self() && local::parse_member_name(m.name, found, nickname) && found == mac) return m.id;
    }
    return std::nullopt;
}

bool LocalSockets::post(net::MemberId to, const std::vector<std::uint8_t> &message) {
    return room_ && room_->send(to, net::Delivery::Reliable, message);
}

void LocalSockets::pump() {
    if (!room_) return;
    while (const auto change = room_->next_event()) {
        if (change->kind != net::RoomEvent::Kind::Left) continue;
        // A console that left takes its ends of every stream with it.
        for (const auto &s : table_) {
            if (!s) continue;
            if (s->kind == Socket::PtpListen) {
                std::erase_if(s->backlog, [&](const Socket::Request &r) { return r.member == change->member.id; });
            } else if (s->kind != Socket::Pdp && s->peer_member == change->member.id) {
                if (s->state == PtpState::SynSent) s->refused = true;
                s->peer_closed = true;
            }
        }
    }
    while (const auto message = room_->receive()) take_in(message->from, message->data);
}

void LocalSockets::take_in(net::MemberId from, const std::vector<std::uint8_t> &message) {
    if (message.empty()) return;
    Reader in(message);
    switch (message[0]) {
    case kDatagram: {
        Socket::Datagram d;
        std::uint16_t to_port = 0;
        if (!in.mac(d.from) || !in.u16(d.port) || !in.u16(to_port)) return;
        for (const auto &s : table_) {
            if (!s || s->kind != Socket::Pdp || s->local_port != to_port) continue;
            // A full queue drops what comes, as a PSP's full receive buffer does.
            if (s->datagrams.size() >= kMaxQueuedDatagrams) return;
            d.data.assign(in.rest(), in.rest() + in.left());
            s->datagrams.push_back(std::move(d));
            return;
        }
        return; // nobody on that port: lost, as on the relay
    }
    case kRequest: {
        Socket::Request r;
        r.member = from;
        std::uint16_t to_port = 0;
        if (!in.u32(r.key) || !in.mac(r.mac) || !in.u16(r.port) || !in.u16(to_port)) return;
        for (const auto &s : table_) {
            if (s && s->kind == Socket::PtpListen && s->local_port == to_port && s->backlog.size() < kMaxBacklog) {
                s->backlog.push_back(r);
                return;
            }
        }
        (void)post(from, Writer(kRefuse).u32(r.key).bytes);
        return;
    }
    case kAccept: {
        std::uint32_t key = 0, peer_key = 0;
        if (!in.u32(key) || !in.u32(peer_key)) return;
        Socket *s = find_key(key, from);
        if (s != nullptr && s->state == PtpState::SynSent) {
            s->peer_key = peer_key;
            s->state = PtpState::Established;
        } else {
            (void)post(from, Writer(kClose).u32(peer_key).bytes); // given up meanwhile
        }
        return;
    }
    case kRefuse: {
        std::uint32_t key = 0;
        if (!in.u32(key)) return;
        if (Socket *s = find_key(key, from); s != nullptr && s->state == PtpState::SynSent) s->refused = true;
        return;
    }
    case kData: {
        std::uint32_t key = 0;
        if (!in.u32(key)) return;
        if (Socket *s = find_key(key, from); s != nullptr && !s->peer_closed) s->received.insert(s->received.end(), in.rest(), in.rest() + in.left());
        return;
    }
    case kCredit: {
        std::uint32_t key = 0, bytes = 0;
        if (!in.u32(key) || !in.u32(bytes)) return;
        if (Socket *s = find_key(key, from)) s->in_flight -= std::min(bytes, s->in_flight);
        return;
    }
    case kClose: {
        std::uint32_t key = 0;
        if (!in.u32(key)) return;
        if (Socket *s = find_key(key, from)) {
            if (s->state == PtpState::SynSent) s->refused = true;
            s->peer_closed = true;
        }
        return;
    }
    default: return;
    }
}

void LocalSockets::pump_writes() {
    std::lock_guard lock(mutex_);
    pump();
}

void LocalSockets::close(int id) {
    Socket *s = find(id);
    if (s == nullptr) return;
    if (s->kind == Socket::PtpListen) {
        for (const Socket::Request &r : s->backlog) (void)post(r.member, Writer(kRefuse).u32(r.key).bytes);
    } else if (s->kind != Socket::Pdp && !s->peer_closed && s->peer_member != 0) {
        // Also a request not yet answered: an accept that comes later is closed again (take_in, kAccept).
        if (s->state == PtpState::Established) (void)post(s->peer_member, Writer(kClose).u32(s->peer_key).bytes);
    }
    table_[static_cast<std::size_t>(id - 1)].reset();
}

void LocalSockets::close_all() {
    std::lock_guard lock(mutex_);
    for (int id = 1; id <= kMaxSockets; ++id) close(id);
}

// ---------------------------------------------------------------- PDP

std::int64_t LocalSockets::pdp_create(std::uint16_t port) {
    std::lock_guard lock(mutex_);
    if (!room_) return as_status(sockerr::kNoSpace);
    if (port != 0 && port_in_use(Socket::Pdp, port)) return as_status(sockerr::kPortInUse);
    auto s = std::make_unique<Socket>();
    s->kind = Socket::Pdp;
    s->local_port = port != 0 ? port : ephemeral_port();
    const int id = allocate(std::move(s));
    return id != 0 ? id : as_status(sockerr::kNoSpace);
}

std::uint32_t LocalSockets::pdp_delete(int id) {
    std::lock_guard lock(mutex_);
    const Socket *s = find(id);
    if (s == nullptr || s->kind != Socket::Pdp) return sockerr::kInvalidSocketId;
    close(id);
    return 0;
}

std::uint32_t LocalSockets::pdp_send(int id, const Mac &destination, std::uint16_t port, const std::uint8_t *data, std::uint32_t length) {
    std::lock_guard lock(mutex_);
    const Socket *s = find(id);
    if (s == nullptr || s->kind != Socket::Pdp) return sockerr::kInvalidSocketId;
    if (port == 0) return sockerr::kInvalidPort;
    if (is_zero(destination)) return sockerr::kInvalidAddr;
    pump();
    const auto message = Writer(kDatagram).mac(config_.mac).u16(s->local_port).u16(port).data(data, length).bytes;
    if (destination == config_.mac) {
        take_in(0, message); // to this console's own socket
        return 0;
    }
    // A console that is not (or no longer) there loses it, as the relay does.
    if (const auto member = member_of(destination)) (void)post(*member, message);
    return 0;
}

std::uint32_t LocalSockets::pdp_recv(int id, Mac &source, std::uint16_t &port, std::uint8_t *buffer, std::uint32_t &length) {
    std::lock_guard lock(mutex_);
    Socket *s = find(id);
    if (s == nullptr || s->kind != Socket::Pdp) return sockerr::kInvalidSocketId;
    pump();
    if (s->datagrams.empty()) return sockerr::kWouldBlock;
    Socket::Datagram &d = s->datagrams.front();
    if (d.data.size() > length) {
        length = static_cast<std::uint32_t>(d.data.size()); // it stays for a bigger buffer
        return sockerr::kNotEnoughSpace;
    }
    std::copy(d.data.begin(), d.data.end(), buffer);
    length = static_cast<std::uint32_t>(d.data.size());
    source = d.from;
    port = d.port;
    s->datagrams.pop_front();
    return 0;
}

// ---------------------------------------------------------------- PTP

std::int64_t LocalSockets::ptp_open(std::uint16_t source_port, const Mac &destination, std::uint16_t destination_port) {
    std::lock_guard lock(mutex_);
    if (!room_) return as_status(sockerr::kNoSpace);
    auto s = std::make_unique<Socket>();
    s->kind = Socket::PtpClient;
    s->local_port = source_port != 0 ? source_port : ephemeral_port();
    s->peer = destination;
    s->peer_port = destination_port;
    s->key = next_key_++;
    const int id = allocate(std::move(s));
    return id != 0 ? id : as_status(sockerr::kNoSpace);
}

std::int64_t LocalSockets::ptp_listen(std::uint16_t source_port) {
    std::lock_guard lock(mutex_);
    if (!room_) return as_status(sockerr::kNoSpace);
    if (source_port != 0 && port_in_use(Socket::PtpListen, source_port)) return as_status(sockerr::kPortInUse);
    auto s = std::make_unique<Socket>();
    s->kind = Socket::PtpListen;
    s->local_port = source_port != 0 ? source_port : ephemeral_port();
    s->state = PtpState::Listen;
    const int id = allocate(std::move(s));
    return id != 0 ? id : as_status(sockerr::kNoSpace);
}

std::uint32_t LocalSockets::ptp_connect(int id) {
    std::lock_guard lock(mutex_);
    Socket *s = find(id);
    if (s == nullptr || s->kind != Socket::PtpClient) return s ? sockerr::kNotOpened : sockerr::kInvalidSocketId;
    if (s->state == PtpState::Established) return 0;
    pump();
    if (s->state == PtpState::Established) return 0;
    if (s->state == PtpState::SynSent) {
        if (!s->refused) return sockerr::kWouldBlock;
        // Nobody was listening there (yet): the game decides whether to try again.
        s->state = PtpState::Closed;
        s->refused = s->peer_closed = false;
        s->peer_member = 0;
        return sockerr::kConnectionRefused;
    }
    const auto member = member_of(s->peer);
    if (!member) return sockerr::kConnectionRefused;
    s->peer_member = *member;
    s->key = next_key_++; // an answer to an earlier attempt finds nobody
    if (!post(*member, Writer(kRequest).u32(s->key).mac(config_.mac).u16(s->local_port).u16(s->peer_port).bytes)) {
        return sockerr::kConnectionRefused;
    }
    s->state = PtpState::SynSent;
    return sockerr::kWouldBlock;
}

std::int64_t LocalSockets::ptp_accept(int id, Mac &peer, std::uint16_t &port) {
    std::lock_guard lock(mutex_);
    Socket *listener = find(id);
    if (listener == nullptr || listener->kind != Socket::PtpListen) {
        return as_status(listener ? sockerr::kNotListened : sockerr::kInvalidSocketId);
    }
    pump();
    while (!listener->backlog.empty()) {
        const Socket::Request r = listener->backlog.front();
        listener->backlog.pop_front();
        auto connection = std::make_unique<Socket>();
        connection->kind = Socket::PtpAccepted;
        connection->local_port = listener->local_port;
        connection->peer = r.mac;
        connection->peer_port = r.port;
        connection->peer_member = r.member;
        connection->peer_key = r.key;
        connection->key = next_key_++;
        connection->state = PtpState::Established;
        const std::uint32_t key = connection->key;
        const int new_id = allocate(std::move(connection));
        if (new_id == 0) {
            (void)post(r.member, Writer(kRefuse).u32(r.key).bytes);
            return as_status(sockerr::kNoSpace);
        }
        if (!post(r.member, Writer(kAccept).u32(r.key).u32(key).bytes)) { // the other console left meanwhile
            table_[static_cast<std::size_t>(new_id - 1)].reset();
            continue;
        }
        peer = r.mac;
        port = r.port;
        return new_id;
    }
    return as_status(sockerr::kWouldBlock);
}

std::uint32_t LocalSockets::ptp_send(int id, const std::uint8_t *data, std::uint32_t &length) {
    std::lock_guard lock(mutex_);
    Socket *s = find(id);
    if (s == nullptr || s->kind == Socket::Pdp || s->kind == Socket::PtpListen) return s ? sockerr::kNotConnected : sockerr::kInvalidSocketId;
    pump();
    if (s->state == PtpState::SynSent && !s->refused) return sockerr::kWouldBlock; // the pairing is still going on
    if (s->state != PtpState::Established) return sockerr::kNotConnected;
    if (s->peer_closed) {
        s->state = PtpState::Closed;
        return sockerr::kDisconnected;
    }
    const std::uint32_t room = kStreamWindow - std::min(kStreamWindow, s->in_flight);
    const std::uint32_t chunk = std::min({length, room, kStreamChunk});
    if (chunk == 0) return length == 0 ? 0 : sockerr::kWouldBlock;
    if (!post(s->peer_member, Writer(kData).u32(s->peer_key).data(data, chunk).bytes)) {
        s->state = PtpState::Closed;
        return sockerr::kDisconnected;
    }
    s->in_flight += chunk;
    length = chunk;
    return 0;
}

std::uint32_t LocalSockets::ptp_recv(int id, std::uint8_t *buffer, std::uint32_t &length) {
    std::lock_guard lock(mutex_);
    Socket *s = find(id);
    if (s == nullptr || s->kind == Socket::Pdp || s->kind == Socket::PtpListen) return s ? sockerr::kNotConnected : sockerr::kInvalidSocketId;
    pump();
    if (!s->received.empty()) {
        // What the other end sent before it closed can still be read.
        const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(length, s->received.size()));
        std::copy_n(s->received.begin(), n, buffer);
        s->received.erase(s->received.begin(), s->received.begin() + n);
        if (!s->peer_closed) (void)post(s->peer_member, Writer(kCredit).u32(s->peer_key).u32(n).bytes);
        length = n;
        return 0;
    }
    if (s->state == PtpState::SynSent && !s->refused) return sockerr::kWouldBlock;
    if (s->state != PtpState::Established) return sockerr::kNotConnected;
    if (!s->peer_closed) return sockerr::kWouldBlock;
    s->state = PtpState::Closed;
    return sockerr::kDisconnected;
}

std::uint32_t LocalSockets::ptp_flush(int id) {
    std::lock_guard lock(mutex_);
    Socket *s = find(id);
    if (s == nullptr || s->kind == Socket::Pdp || s->kind == Socket::PtpListen) return s ? sockerr::kNotConnected : sockerr::kInvalidSocketId;
    pump();
    if (s->state != PtpState::Established) return 0;
    if (!s->peer_closed) return 0; // what was sent is already with the other console
    s->state = PtpState::Closed;
    return sockerr::kDisconnected;
}

std::uint32_t LocalSockets::ptp_close(int id) {
    std::lock_guard lock(mutex_);
    const Socket *s = find(id);
    if (s == nullptr || s->kind == Socket::Pdp) return sockerr::kInvalidSocketId;
    close(id);
    return 0;
}

std::vector<PtpStat> LocalSockets::ptp_stats() {
    std::lock_guard lock(mutex_);
    pump();
    std::vector<PtpStat> out;
    for (int id = 1; id <= kMaxSockets; ++id) {
        const Socket *s = find(id);
        if (s == nullptr || s->kind == Socket::Pdp) continue;
        PtpStat stat;
        stat.id = id;
        stat.local = config_.mac;
        stat.peer = s->peer;
        stat.local_port = s->local_port;
        stat.peer_port = s->peer_port;
        stat.state = s->state;
        stat.send_pending = 0; // a send is with the other console at once
        stat.recv_available = static_cast<std::uint32_t>(s->received.size());
        out.push_back(stat);
    }
    return out;
}

} // namespace mhf::psp::adhoc
