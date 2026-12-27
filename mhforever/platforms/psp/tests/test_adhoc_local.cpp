// Ad hoc play over a network inside the process (core/net LocalNetwork), without a server: the control library's link
// (groups, peers, scans), the sockets (datagrams and streams, with what the HLE expects of them: sizes, would-block,
// refusals, disconnects), and two runtimes on threads of their own meeting in a group and exchanging a datagram and a
// stream through the HLE calls, as split screen runs them. A synthetic guest, no game.

#include "adhoc_link_local.hpp"
#include "adhoc_sockets_local.hpp"
#include "adhocctl.hpp"
#include "hle_net.hpp"

#include "check.hpp"
#include "mhf/psp/runtime.hpp"

#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace mhf::psp::adhoc;
using mhf::net::LocalNetwork;

const Mac kAlice{0x02, 0x4D, 0x48, 0x46, 0, 1}, kBob{0x02, 0x4D, 0x48, 0x46, 0, 2}, kCarol{0x02, 0x4D, 0x48, 0x46, 0, 3};

GroupName group(const char *name) {
    GroupName g{};
    std::memcpy(g.data(), name, std::min<std::size_t>(std::strlen(name), g.size()));
    return g;
}

std::unique_ptr<LocalLink> link(const std::shared_ptr<LocalNetwork> &network, const Mac &mac, const char *nickname) {
    LocalLink::Config config;
    config.network = network;
    config.mac = mac;
    config.nickname = nickname;
    return std::make_unique<LocalLink>(config);
}

std::unique_ptr<LocalSockets> sockets(const std::shared_ptr<LocalNetwork> &network, const Mac &mac) {
    LocalSockets::Config config;
    config.network = network;
    config.mac = mac;
    return std::make_unique<LocalSockets>(config);
}

void test_member_names() {
    const std::string name = local::member_name(kAlice, "Alice");
    MHF_CHECK(name == "024D48460001Alice");
    Mac mac{};
    std::string nickname;
    MHF_CHECK(local::parse_member_name(name, mac, nickname) && mac == kAlice && nickname == "Alice");
    MHF_CHECK(!local::parse_member_name("02:4D:48", mac, nickname));
    MHF_CHECK(local::group_code(group("MHP2Q000")) == "psp-adhoc/group/4D48503251303030");
}

// The control library over local links: joining, peers, leader, scans, leaving.
void test_link() {
    const auto network = std::make_shared<LocalNetwork>();
    const auto alice_link = link(network, kAlice, "Alice"), bob_link = link(network, kBob, "Bob");
    Adhocctl alice(alice_link.get()), bob(bob_link.get());
    MHF_CHECK(alice.init() == 0 && bob.init() == 0);
    MHF_CHECK(alice.online());

    // Nothing to find yet.
    MHF_CHECK(alice.scan() == 0);
    auto events = alice.poll();
    MHF_CHECK(events.size() == 1 && events[0].event == kEventScan && alice.groups().empty());

    // Alice makes the hall, Bob finds it and joins; both see each other, Alice leads.
    MHF_CHECK(alice.connect(group("MHP2Q000")) == 0);
    events = alice.poll();
    MHF_CHECK(events.size() == 1 && events[0].event == kEventConnect && alice.state() == State::Connected);
    MHF_CHECK(alice.peers().empty() && alice.leader() == kAlice);
    MHF_CHECK(bob.scan() == 0);
    events = bob.poll();
    MHF_CHECK(events.size() == 1 && events[0].event == kEventScan);
    MHF_CHECK(bob.groups().size() == 1 && bob.groups()[0].name == group("MHP2Q000") && bob.groups()[0].leader == kAlice);
    MHF_CHECK(bob.connect(group("MHP2Q000")) == 0);
    events = bob.poll();
    MHF_CHECK(events.size() == 1 && events[0].event == kEventConnect && bob.leader() == kAlice);
    MHF_CHECK(bob.peers().size() == 1 && bob.peers()[0].mac == kAlice && bob.peers()[0].nickname == "Alice");
    (void)alice.poll();
    MHF_CHECK(alice.peers().size() == 1 && alice.peers()[0].mac == kBob && alice.peers()[0].nickname == "Bob");

    // The chat reaches the others of the hall, and not who wrote it.
    MHF_CHECK(alice.send_chat("Ready?"));
    (void)alice.poll();
    (void)bob.poll();
    const auto heard = bob.take_chat();
    MHF_CHECK(heard.size() == 1 && heard[0].nickname == "Alice" && heard[0].text == "Ready?");
    MHF_CHECK(alice.take_chat().empty() && bob.take_chat().empty());

    // Another hall is another group: Carol there sees neither.
    const auto carol_link = link(network, kCarol, "Carol");
    Adhocctl carol(carol_link.get());
    MHF_CHECK(carol.init() == 0 && carol.connect(group("MHP2Q001")) == 0);
    (void)carol.poll();
    MHF_CHECK(carol.state() == State::Connected && carol.peers().empty());
    MHF_CHECK(alice.poll().empty() && alice.peers().size() == 1);

    // A private room's halls are renamed and shown under the game's names to those with the code only.
    MHF_CHECK(carol.disconnect() == 0);
    (void)carol.poll();
    carol.set_room("K7QF29XM");
    carol.add_hall_prefix({'M', 'H', 'P', '2', 'Q', '0'});
    MHF_CHECK(carol.connect(group("MHP2Q005")) == 0);
    (void)carol.poll();
    MHF_CHECK(bob.disconnect() == 0);
    (void)bob.poll();
    MHF_CHECK(bob.scan() == 0);
    (void)bob.poll();
    MHF_CHECK(bob.groups().size() == 2); // Alice's hall and the private one under its server name
    const auto dave_link = link(network, Mac{0x02, 0, 0, 0, 0, 4}, "Dave");
    Adhocctl dave(dave_link.get());
    MHF_CHECK(dave.init() == 0);
    dave.set_room("K7QF29XM");
    dave.add_hall_prefix({'M', 'H', 'P', '2', 'Q', '0'});
    MHF_CHECK(dave.scan() == 0);
    (void)dave.poll();
    MHF_CHECK(dave.groups().size() == 1 && dave.groups()[0].name == group("MHP2Q005") && dave.groups()[0].leader == kCarol);

    // Bob left: Alice sees him go. Back in, he sees her go when she leaves the library.
    (void)alice.poll();
    MHF_CHECK(alice.peers().empty() && alice.state() == State::Connected);
    MHF_CHECK(bob.connect(group("MHP2Q000")) == 0);
    (void)bob.poll();
    (void)alice.poll();
    MHF_CHECK(bob.peers().size() == 1 && alice.peers().size() == 1);
    MHF_CHECK(alice.term() == 0);
    (void)bob.poll();
    MHF_CHECK(bob.peers().empty() && bob.state() == State::Connected);
}

void test_datagrams() {
    const auto network = std::make_shared<LocalNetwork>();
    const auto alice = sockets(network, kAlice), bob = sockets(network, kBob);
    const auto a = alice->pdp_create(10000), b = bob->pdp_create(10000);
    MHF_CHECK(a > 0 && b > 0);
    MHF_CHECK(alice->pdp_create(10000) == as_status(sockerr::kPortInUse));
    const auto spare = alice->pdp_create(0); // any free port
    MHF_CHECK(spare > 0 && alice->pdp_delete(static_cast<int>(spare)) == 0);

    const std::uint8_t hello[] = {'h', 'e', 'l', 'l', 'o'};
    MHF_CHECK(alice->pdp_send(static_cast<int>(a), kBob, 10000, hello, sizeof(hello)) == 0);
    std::uint8_t buffer[64] = {};
    Mac from{};
    std::uint16_t port = 0;
    std::uint32_t length = sizeof(buffer);
    MHF_CHECK(bob->pdp_recv(static_cast<int>(b), from, port, buffer, length) == 0);
    MHF_CHECK(length == 5 && std::memcmp(buffer, "hello", 5) == 0 && from == kAlice && port == 10000);
    length = sizeof(buffer);
    MHF_CHECK(bob->pdp_recv(static_cast<int>(b), from, port, buffer, length) == sockerr::kWouldBlock);

    // Too big for the buffer: its size is reported and it stays.
    const std::uint8_t big[40] = {7};
    MHF_CHECK(bob->pdp_send(static_cast<int>(b), kAlice, 10000, big, sizeof(big)) == 0);
    std::uint8_t small[8] = {};
    length = sizeof(small);
    MHF_CHECK(alice->pdp_recv(static_cast<int>(a), from, port, small, length) == sockerr::kNotEnoughSpace && length == 40);
    length = sizeof(buffer);
    MHF_CHECK(alice->pdp_recv(static_cast<int>(a), from, port, buffer, length) == 0 && length == 40 && buffer[0] == 7 && from == kBob);

    // To nobody, or to a port nobody has open: lost, as on the relay. Bad arguments are refused.
    MHF_CHECK(alice->pdp_send(static_cast<int>(a), kCarol, 10000, hello, sizeof(hello)) == 0);
    MHF_CHECK(alice->pdp_send(static_cast<int>(a), kBob, 10001, hello, sizeof(hello)) == 0);
    length = sizeof(buffer);
    MHF_CHECK(bob->pdp_recv(static_cast<int>(b), from, port, buffer, length) == sockerr::kWouldBlock);
    MHF_CHECK(alice->pdp_send(static_cast<int>(a), kBob, 0, hello, sizeof(hello)) == sockerr::kInvalidPort);
    MHF_CHECK(alice->pdp_send(static_cast<int>(a), Mac{}, 10000, hello, sizeof(hello)) == sockerr::kInvalidAddr);
    MHF_CHECK(alice->pdp_send(99, kBob, 10000, hello, sizeof(hello)) == sockerr::kInvalidSocketId);

    // A reader that never reads loses what does not fit in its queue, and nothing else.
    for (std::size_t i = 0; i < LocalSockets::kMaxQueuedDatagrams + 10; ++i) {
        const auto n = static_cast<std::uint8_t>(i);
        MHF_CHECK(alice->pdp_send(static_cast<int>(a), kBob, 10000, &n, 1) == 0);
    }
    std::size_t got = 0;
    for (;;) {
        length = sizeof(buffer);
        if (bob->pdp_recv(static_cast<int>(b), from, port, buffer, length) != 0) break;
        MHF_CHECK(buffer[0] == static_cast<std::uint8_t>(got));
        ++got;
    }
    MHF_CHECK(got == LocalSockets::kMaxQueuedDatagrams);
    MHF_CHECK(alice->pdp_delete(static_cast<int>(a)) == 0 && alice->empty() && !bob->empty());
}

void test_streams() {
    const auto network = std::make_shared<LocalNetwork>();
    const auto alice = sockets(network, kAlice);
    auto bob = sockets(network, kBob);

    // Nobody listening: refused (after one "would block" while the request is out), and the game may try again.
    const auto client = alice->ptp_open(0, kBob, 20001);
    MHF_CHECK(client > 0);
    MHF_CHECK(alice->ptp_connect(static_cast<int>(client)) == sockerr::kWouldBlock);
    bob->pump_writes();
    MHF_CHECK(alice->ptp_connect(static_cast<int>(client)) == sockerr::kConnectionRefused);
    // To a console that is not there: refused at once.
    const auto nowhere = alice->ptp_open(0, kCarol, 20001);
    MHF_CHECK(alice->ptp_connect(static_cast<int>(nowhere)) == sockerr::kConnectionRefused);
    MHF_CHECK(alice->ptp_close(static_cast<int>(nowhere)) == 0);

    const auto listener = bob->ptp_listen(20001);
    MHF_CHECK(listener > 0 && bob->ptp_listen(20001) == as_status(sockerr::kPortInUse));
    Mac peer{};
    std::uint16_t peer_port = 0;
    MHF_CHECK(bob->ptp_accept(static_cast<int>(listener), peer, peer_port) == as_status(sockerr::kWouldBlock));
    MHF_CHECK(alice->ptp_connect(static_cast<int>(client)) == sockerr::kWouldBlock);
    std::uint32_t length = 4;
    MHF_CHECK(alice->ptp_send(static_cast<int>(client), reinterpret_cast<const std::uint8_t *>("ping"), length) == sockerr::kWouldBlock);
    const auto accepted = bob->ptp_accept(static_cast<int>(listener), peer, peer_port);
    MHF_CHECK(accepted > 0 && peer == kAlice && peer_port != 0);
    MHF_CHECK(alice->ptp_connect(static_cast<int>(client)) == 0);
    MHF_CHECK(alice->ptp_connect(static_cast<int>(client)) == 0);

    // A stream: in order, in whatever pieces the reader asks for.
    length = 4;
    MHF_CHECK(alice->ptp_send(static_cast<int>(client), reinterpret_cast<const std::uint8_t *>("ping"), length) == 0 && length == 4);
    length = 3;
    MHF_CHECK(alice->ptp_send(static_cast<int>(client), reinterpret_cast<const std::uint8_t *>("!!!"), length) == 0);
    const auto stats = bob->ptp_stats();
    MHF_CHECK(stats.size() == 2); // the listener and the connection
    MHF_CHECK(stats.size() == 2 && stats[1].state == PtpState::Established && stats[1].recv_available == 7 && stats[1].peer == kAlice);
    std::uint8_t buffer[16] = {};
    length = 5;
    MHF_CHECK(bob->ptp_recv(static_cast<int>(accepted), buffer, length) == 0 && length == 5 && std::memcmp(buffer, "ping!", 5) == 0);
    length = sizeof(buffer);
    MHF_CHECK(bob->ptp_recv(static_cast<int>(accepted), buffer, length) == 0 && length == 2);
    length = sizeof(buffer);
    MHF_CHECK(bob->ptp_recv(static_cast<int>(accepted), buffer, length) == sockerr::kWouldBlock);
    MHF_CHECK(bob->ptp_flush(static_cast<int>(accepted)) == 0);

    // A writer ahead of its reader by the window waits ("would block") until the reader catches up.
    std::vector<std::uint8_t> lot(LocalSockets::kStreamWindow + 100, 0x5A);
    std::uint32_t sent = 0;
    for (int i = 0; i < 100 && sent < lot.size(); ++i) {
        length = static_cast<std::uint32_t>(lot.size() - sent);
        const auto result = alice->ptp_send(static_cast<int>(client), lot.data() + sent, length);
        if (result != 0) {
            MHF_CHECK(result == sockerr::kWouldBlock);
            break;
        }
        MHF_CHECK(length <= LocalSockets::kStreamChunk);
        sent += length;
    }
    MHF_CHECK(sent == LocalSockets::kStreamWindow);
    std::vector<std::uint8_t> sink(LocalSockets::kStreamWindow);
    length = static_cast<std::uint32_t>(sink.size());
    MHF_CHECK(bob->ptp_recv(static_cast<int>(accepted), sink.data(), length) == 0 && length == LocalSockets::kStreamWindow);
    length = 100;
    MHF_CHECK(alice->ptp_send(static_cast<int>(client), lot.data(), length) == 0 && length == 100);

    // The writer closes: what it sent can still be read, then the reader hears the end.
    MHF_CHECK(alice->ptp_close(static_cast<int>(client)) == 0);
    length = sizeof(buffer);
    MHF_CHECK(bob->ptp_recv(static_cast<int>(accepted), buffer, length) == 0 && length == sizeof(buffer));
    sink.assign(200, 0);
    length = 200;
    MHF_CHECK(bob->ptp_recv(static_cast<int>(accepted), sink.data(), length) == 0 && length == 84);
    length = sizeof(buffer);
    MHF_CHECK(bob->ptp_recv(static_cast<int>(accepted), buffer, length) == sockerr::kDisconnected);
    length = 1;
    MHF_CHECK(bob->ptp_send(static_cast<int>(accepted), buffer, length) == sockerr::kNotConnected);
    MHF_CHECK(bob->ptp_close(static_cast<int>(accepted)) == 0);

    // The other console goes away (its program ended): its streams end with it.
    const auto again = alice->ptp_open(0, kBob, 20001);
    MHF_CHECK(alice->ptp_connect(static_cast<int>(again)) == sockerr::kWouldBlock);
    const auto second = bob->ptp_accept(static_cast<int>(listener), peer, peer_port);
    MHF_CHECK(second > 0 && alice->ptp_connect(static_cast<int>(again)) == 0);
    bob.reset();
    length = sizeof(buffer);
    MHF_CHECK(alice->ptp_recv(static_cast<int>(again), buffer, length) == sockerr::kDisconnected);
    length = sizeof(buffer);
    MHF_CHECK(alice->ptp_recv(static_cast<int>(again), buffer, length) == sockerr::kNotConnected);
    alice->close_all();
    MHF_CHECK(alice->empty());
}

// ---------------------------------------------------------------- two runtimes, through the HLE

constexpr std::uint32_t kParams = 0x08A00000u;
constexpr std::uint32_t kPeerMac = kParams + 0x40, kPort = kParams + 0x48, kLength = kParams + 0x4C;
constexpr std::uint32_t kData = kParams + 0x100, kBuffer = kParams + 0x200, kOwnMac = kParams + 0x300;
constexpr std::uint32_t kSecond = 1'000'000;

std::mutex g_checks; // MHF_CHECK from the runtimes' threads
#define GUEST_CHECK(expr)                     \
    do {                                      \
        const bool passed = (expr);           \
        std::lock_guard check_lock(g_checks); \
        MHF_CHECK(passed && #expr);           \
    } while (0)

std::uint32_t call(mhf::psp::Runtime &rt, mhf::psp::Context &ctx, const char *library, std::uint32_t nid,
                   std::initializer_list<std::uint32_t> args) {
    const auto *function = rt.find_hle(library, nid);
    GUEST_CHECK(function != nullptr);
    if (function == nullptr) return 0xFFFFFFFFu;
    std::uint32_t r = 4;
    for (const std::uint32_t a : args) ctx.gpr[r++] = a;
    function->handler(rt, ctx);
    return ctx.gpr[2];
}

void delay(mhf::psp::Runtime &rt, mhf::psp::Context &ctx, std::uint32_t us) { (void)call(rt, ctx, "ThreadManForUser", 0xCEADEB47u, {us}); }

void put(mhf::psp::Runtime &rt, std::uint32_t address, const void *data, std::size_t n) {
    rt.memory().copy_in(address, std::span<const std::uint8_t>(static_cast<const std::uint8_t *>(data), n));
}

void put_mac(mhf::psp::Runtime &rt, std::uint32_t address, const Mac &mac) { put(rt, address, mac.data(), mac.size()); }

std::string take(mhf::psp::Runtime &rt, std::uint32_t address, std::uint32_t n) {
    std::string out(n, '\0');
    for (std::uint32_t i = 0; i < n; ++i) out[i] = static_cast<char>(rt.memory().load8(address + i));
    return out;
}

// Both consoles: the ad hoc libraries up, in the hall, until the other one is there.
bool enter_hall(mhf::psp::Runtime &rt, mhf::psp::Context &ctx) {
    GUEST_CHECK(call(rt, ctx, "sceNetAdhoc", 0xE1D621D7u, {}) == 0);    // sceNetAdhocInit
    GUEST_CHECK(call(rt, ctx, "sceNetAdhocctl", 0xE26F226Eu, {}) == 0); // sceNetAdhocctlInit
    auto &library = *mhf::psp::hle::net_state(rt).adhocctl;
    GUEST_CHECK(library.connect(group("MHP2Q000")) == 0); // what the netconf dialog does
    for (int i = 0; i < 3000; ++i) {
        if (library.state() == State::Connected && library.peers().size() == 1) return true;
        delay(rt, ctx, 1000);
    }
    GUEST_CHECK(!"the other console never came into the hall");
    return false;
}

// Alice: waits for Bob's datagram, answers it to everyone in the hall, then listens for his stream.
void alice_main(mhf::psp::Runtime &rt, mhf::psp::Context &ctx) {
    if (!enter_hall(rt, ctx)) return;
    // The peer list as the game reads it.
    rt.memory().store32(kLength, 152);
    GUEST_CHECK(call(rt, ctx, "sceNetAdhocctl", 0xE162CB14u, {kLength, kBuffer}) == 0);
    GUEST_CHECK(take(rt, kBuffer + 4, 4) == std::string("Bob\0", 4));
    GUEST_CHECK(take(rt, kBuffer + 132, 6) == std::string(kBob.begin(), kBob.end()));

    const std::uint32_t pdp = call(rt, ctx, "sceNetAdhoc", 0x6F92741Bu, {kOwnMac, 10000, 8192, 0});
    GUEST_CHECK(static_cast<std::int32_t>(pdp) > 0);
    rt.memory().store32(kLength, 64);
    GUEST_CHECK(call(rt, ctx, "sceNetAdhoc", 0xDFE53E03u, {pdp, kPeerMac, kPort, kBuffer, kLength, 3 * kSecond, 0}) == 0);
    GUEST_CHECK(take(rt, kBuffer, rt.memory().load32(kLength)) == "ready");
    GUEST_CHECK(rt.memory().load8(kPeerMac + 5) == kBob[5] && rt.memory().load16(kPort) == 10000);
    put_mac(rt, kPeerMac, Mac{0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF});
    put(rt, kData, "hall", 4);
    GUEST_CHECK(call(rt, ctx, "sceNetAdhoc", 0xABED3790u, {pdp, kPeerMac, 10000, kData, 4, 0, 1}) == 0);

    const std::uint32_t listener = call(rt, ctx, "sceNetAdhoc", 0xE08BDAC1u, {kOwnMac, 20001, 8192, 250000, 100, 3, 0});
    GUEST_CHECK(static_cast<std::int32_t>(listener) > 0);
    const std::uint32_t connection = call(rt, ctx, "sceNetAdhoc", 0x9DF81198u, {listener, kPeerMac, kPort, 3 * kSecond, 0});
    GUEST_CHECK(static_cast<std::int32_t>(connection) > 0);
    GUEST_CHECK(rt.memory().load8(kPeerMac + 5) == kBob[5]);
    rt.memory().store32(kLength, 64);
    GUEST_CHECK(call(rt, ctx, "sceNetAdhoc", 0x8BEA2B3Eu, {connection, kBuffer, kLength, 3 * kSecond, 0}) == 0);
    GUEST_CHECK(take(rt, kBuffer, rt.memory().load32(kLength)) == "quest");
    put(rt, kData, "ok", 2);
    rt.memory().store32(kLength, 2);
    GUEST_CHECK(call(rt, ctx, "sceNetAdhoc", 0x4DA4C788u, {connection, kData, kLength, 0, 0}) == 0); // blocking, no timeout
    // Bob closes: the next receive hears it.
    rt.memory().store32(kLength, 64);
    GUEST_CHECK(call(rt, ctx, "sceNetAdhoc", 0x8BEA2B3Eu, {connection, kBuffer, kLength, 3 * kSecond, 0}) == sockerr::kDisconnected);
    GUEST_CHECK(call(rt, ctx, "sceNetAdhoc", 0x157E6225u, {connection, 0}) == 0);
    GUEST_CHECK(call(rt, ctx, "sceNetAdhoc", 0xA62C6F57u, {}) == 0); // sceNetAdhocTerm
}

// Bob: says he is ready until the hall's answer comes, then connects to Alice (again while she is not listening yet).
void bob_main(mhf::psp::Runtime &rt, mhf::psp::Context &ctx) {
    if (!enter_hall(rt, ctx)) return;
    const std::uint32_t pdp = call(rt, ctx, "sceNetAdhoc", 0x6F92741Bu, {kOwnMac, 10000, 8192, 0});
    GUEST_CHECK(static_cast<std::int32_t>(pdp) > 0);
    bool answered = false;
    for (int i = 0; i < 300 && !answered; ++i) {
        put_mac(rt, kPeerMac, Mac{0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF});
        put(rt, kData, "ready", 5);
        GUEST_CHECK(call(rt, ctx, "sceNetAdhoc", 0xABED3790u, {pdp, kPeerMac, 10000, kData, 5, 0, 1}) == 0);
        rt.memory().store32(kLength, 64);
        answered = call(rt, ctx, "sceNetAdhoc", 0xDFE53E03u, {pdp, kPeerMac, kPort, kBuffer, kLength, 10'000, 0}) == 0;
    }
    GUEST_CHECK(answered && take(rt, kBuffer, rt.memory().load32(kLength)) == "hall");
    GUEST_CHECK(rt.memory().load8(kPeerMac + 5) == kAlice[5]);

    put_mac(rt, kPeerMac, kAlice);
    const std::uint32_t client = call(rt, ctx, "sceNetAdhoc", 0x877F6D66u, {kOwnMac, 0, kPeerMac, 20001, 8192, 250000, 100, 0});
    GUEST_CHECK(static_cast<std::int32_t>(client) > 0);
    std::uint32_t connected = sockerr::kConnectionRefused;
    for (int i = 0; i < 300 && connected == sockerr::kConnectionRefused; ++i) {
        connected = call(rt, ctx, "sceNetAdhoc", 0xFC6FC07Bu, {client, kSecond, 0});
        if (connected == sockerr::kConnectionRefused) delay(rt, ctx, 10'000);
    }
    GUEST_CHECK(connected == 0);
    put(rt, kData, "quest", 5);
    rt.memory().store32(kLength, 5);
    GUEST_CHECK(call(rt, ctx, "sceNetAdhoc", 0x4DA4C788u, {client, kData, kLength, 0, 0}) == 0);
    GUEST_CHECK(rt.memory().load32(kLength) == 5);
    rt.memory().store32(kLength, 64);
    GUEST_CHECK(call(rt, ctx, "sceNetAdhoc", 0x8BEA2B3Eu, {client, kBuffer, kLength, 3 * kSecond, 0}) == 0);
    GUEST_CHECK(take(rt, kBuffer, rt.memory().load32(kLength)) == "ok");
    GUEST_CHECK(call(rt, ctx, "sceNetAdhoc", 0x157E6225u, {client, 0}) == 0);
    // Stay in the hall until Alice has heard the end of the stream (her Term would otherwise come first).
    delay(rt, ctx, 200'000);
}

void test_two_runtimes() {
    const auto network = std::make_shared<LocalNetwork>();
    const auto options = [&](const Mac &mac, const char *nickname) {
        mhf::psp::RuntimeOptions o;
        o.adhoc_local = network;
        o.adhoc_mac = mac;
        o.adhoc_nickname = nickname;
        o.adhoc_product_code = "ULUS10391";
        return o;
    };
    mhf::psp::Runtime alice(options(kAlice, "Alice")), bob(options(kBob, "Bob"));
    // Made here, before the threads (the table of the runtimes' network state is not shared safely yet).
    (void)mhf::psp::hle::net_state(alice);
    (void)mhf::psp::hle::net_state(bob);
    constexpr mhf::psp::FunctionEntry alice_entry{0x08800000u, &alice_main}, bob_entry{0x08800000u, &bob_main};
    const mhf::psp::Program alice_program{"local ad hoc fixture (Alice)", alice_entry.address, 0, {&alice_entry, 1}, {}};
    const mhf::psp::Program bob_program{"local ad hoc fixture (Bob)", bob_entry.address, 0, {&bob_entry, 1}, {}};
    int alice_result = -1, bob_result = -1;
    std::thread alice_thread([&] { alice_result = alice.run(alice_program, "ms0:/adhoc-local-test"); });
    std::thread bob_thread([&] { bob_result = bob.run(bob_program, "ms0:/adhoc-local-test"); });
    alice_thread.join();
    bob_thread.join();
    MHF_CHECK(alice_result == 0 && bob_result == 0);
    MHF_CHECK(network->rooms("psp-adhoc/group/").size() == 1); // both still in the hall: neither left the control library
}

} // namespace

int main() {
    test_member_names();
    test_link();
    test_datagrams();
    test_streams();
    test_two_runtimes();
    return mhf::test::finish("adhoc_local");
}
