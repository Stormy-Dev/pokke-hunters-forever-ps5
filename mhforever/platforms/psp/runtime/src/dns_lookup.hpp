#pragma once

// A name's IPv4 address straight from a DNS server, for systems whose C library cannot resolve names for the program
// (the PS5: getaddrinfo fails there, while UDP to a public resolver works). Only one A question, over UDP, no cache;
// AemuLink::resolve_ipv4 asks it when getaddrinfo fails and the build turned it on (MHF_DNS_FALLBACK).

#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace mhf::psp::adhoc::dns {

// The question for the A record of `name` (letters, digits, '-', '.'; each label 1 to 63 bytes); empty if it cannot
// be asked.
std::vector<std::uint8_t> a_query(std::string_view name, std::uint16_t id);

// The first A record's address (network byte order) in `reply` to the question `id`; nothing if it holds none, is cut
// short or answers another question.
std::optional<std::uint32_t> a_answer(const std::uint8_t *reply, std::size_t size, std::uint16_t id);

// Asks the servers (IPv4 addresses, network byte order) in turn, each up to `timeout_ms`.
std::optional<std::uint32_t> lookup_a(std::string_view name, const std::vector<std::uint32_t> &servers, int timeout_ms);

} // namespace mhf::psp::adhoc::dns
