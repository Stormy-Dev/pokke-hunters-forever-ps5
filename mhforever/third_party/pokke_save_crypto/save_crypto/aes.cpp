#include "save_crypto/aes.hpp"

#include <algorithm>

namespace pokke::save_crypto {

namespace {

std::uint8_t xtime(std::uint8_t x) { return static_cast<std::uint8_t>((x << 1) ^ ((x & 0x80) ? 0x1B : 0)); }

std::uint8_t multiply(std::uint8_t a, std::uint8_t b) {
    std::uint8_t product = 0;
    while (b != 0) {
        if (b & 1) product ^= a;
        a = xtime(a);
        b >>= 1;
    }
    return product;
}

// The S-box from its definition: the multiplicative inverse in GF(2^8),
// then the affine transform.
struct Tables {
    std::array<std::uint8_t, 256> sbox{}, inverse{};
    // Lookup tables for a whole round of one column (SubBytes and MixColumns at once), one per row: te for encryption,
    // td for decryption. A column is a 32-bit word with row 0 in its top byte.
    std::array<std::array<std::uint32_t, 256>, 4> te{}, td{};
    Tables() {
        for (int x = 0; x < 256; ++x) {
            std::uint8_t inv = 0;
            if (x != 0)
                for (int y = 1; y < 256; ++y)
                    if (multiply(static_cast<std::uint8_t>(x), static_cast<std::uint8_t>(y)) == 1) {
                        inv = static_cast<std::uint8_t>(y);
                        break;
                    }
            std::uint8_t s = inv;
            for (int shift = 1; shift <= 4; ++shift)
                s ^= static_cast<std::uint8_t>((inv << shift) | (inv >> (8 - shift)));
            s ^= 0x63;
            sbox[static_cast<std::size_t>(x)] = s;
            inverse[s] = static_cast<std::uint8_t>(x);
        }
        const auto column = [](std::uint8_t a, std::uint8_t b, std::uint8_t c, std::uint8_t d) {
            return (std::uint32_t{a} << 24) | (std::uint32_t{b} << 16) | (std::uint32_t{c} << 8) | d;
        };
        for (std::size_t x = 0; x < 256; ++x) {
            const std::uint8_t s = sbox[x], i = inverse[x];
            te[0][x] = column(multiply(s, 2), s, s, multiply(s, 3));
            td[0][x] = column(multiply(i, 14), multiply(i, 9), multiply(i, 13), multiply(i, 11));
            for (std::size_t r = 1; r < 4; ++r) {
                te[r][x] = (te[r - 1][x] >> 8) | (te[r - 1][x] << 24);
                td[r][x] = (td[r - 1][x] >> 8) | (td[r - 1][x] << 24);
            }
        }
    }
};

const Tables &tables() {
    static const Tables t;
    return t;
}

std::uint32_t load(const std::uint8_t *p) {
    return (std::uint32_t{p[0]} << 24) | (std::uint32_t{p[1]} << 16) | (std::uint32_t{p[2]} << 8) | p[3];
}

void store(std::uint8_t *p, std::uint32_t w) {
    p[0] = static_cast<std::uint8_t>(w >> 24);
    p[1] = static_cast<std::uint8_t>(w >> 16);
    p[2] = static_cast<std::uint8_t>(w >> 8);
    p[3] = static_cast<std::uint8_t>(w);
}

std::uint8_t byte(std::uint32_t w, int row) { return static_cast<std::uint8_t>(w >> (24 - 8 * row)); }

std::uint32_t sub_word(const std::array<std::uint8_t, 256> &box, std::uint32_t w) {
    return (std::uint32_t{box[byte(w, 0)]} << 24) | (std::uint32_t{box[byte(w, 1)]} << 16) |
           (std::uint32_t{box[byte(w, 2)]} << 8) | box[byte(w, 3)];
}

} // namespace

Aes128::Aes128(const Block &key) {
    const auto &t = tables();
    for (int i = 0; i < 4; ++i) enc_[static_cast<std::size_t>(i)] = load(&key[static_cast<std::size_t>(i * 4)]);
    std::uint8_t rcon = 1;
    for (std::size_t i = 4; i < 44; ++i) {
        std::uint32_t temp = enc_[i - 1];
        if (i % 4 == 0) {
            temp = sub_word(t.sbox, (temp << 8) | (temp >> 24)) ^ (std::uint32_t{rcon} << 24);
            rcon = xtime(rcon);
        }
        enc_[i] = enc_[i - 4] ^ temp;
    }
    // The equivalent inverse cipher (FIPS-197 5.3.5): InvMixColumns applied to the inner round keys.
    dec_ = enc_;
    for (std::size_t i = 4; i < 40; ++i) {
        const std::uint32_t w = enc_[i];
        dec_[i] = t.td[0][t.sbox[byte(w, 0)]] ^ t.td[1][t.sbox[byte(w, 1)]] ^ t.td[2][t.sbox[byte(w, 2)]] ^
                  t.td[3][t.sbox[byte(w, 3)]];
    }
}

Block Aes128::encrypt(const Block &in) const {
    const auto &t = tables();
    std::array<std::uint32_t, 4> w{}, n{};
    for (std::size_t c = 0; c < 4; ++c) w[c] = load(&in[c * 4]) ^ enc_[c];
    for (std::size_t round = 1; round < 10; ++round) {
        for (std::size_t c = 0; c < 4; ++c)
            n[c] = t.te[0][byte(w[c], 0)] ^ t.te[1][byte(w[(c + 1) & 3], 1)] ^ t.te[2][byte(w[(c + 2) & 3], 2)] ^
                   t.te[3][byte(w[(c + 3) & 3], 3)] ^ enc_[round * 4 + c];
        w = n;
    }
    Block out{};
    for (std::size_t c = 0; c < 4; ++c)
        store(&out[c * 4], ((std::uint32_t{t.sbox[byte(w[c], 0)]} << 24) |
                            (std::uint32_t{t.sbox[byte(w[(c + 1) & 3], 1)]} << 16) |
                            (std::uint32_t{t.sbox[byte(w[(c + 2) & 3], 2)]} << 8) | t.sbox[byte(w[(c + 3) & 3], 3)]) ^
                               enc_[40 + c]);
    return out;
}

Block Aes128::decrypt(const Block &in) const {
    const auto &t = tables();
    std::array<std::uint32_t, 4> w{}, n{};
    for (std::size_t c = 0; c < 4; ++c) w[c] = load(&in[c * 4]) ^ enc_[40 + c];
    for (std::size_t round = 9; round >= 1; --round) {
        for (std::size_t c = 0; c < 4; ++c)
            n[c] = t.td[0][byte(w[c], 0)] ^ t.td[1][byte(w[(c + 3) & 3], 1)] ^ t.td[2][byte(w[(c + 2) & 3], 2)] ^
                   t.td[3][byte(w[(c + 1) & 3], 3)] ^ dec_[round * 4 + c];
        w = n;
    }
    Block out{};
    for (std::size_t c = 0; c < 4; ++c)
        store(&out[c * 4], ((std::uint32_t{t.inverse[byte(w[c], 0)]} << 24) |
                            (std::uint32_t{t.inverse[byte(w[(c + 3) & 3], 1)]} << 16) |
                            (std::uint32_t{t.inverse[byte(w[(c + 2) & 3], 2)]} << 8) | t.inverse[byte(w[(c + 1) & 3], 3)]) ^
                               enc_[c]);
    return out;
}

Block xor_blocks(const Block &a, const Block &b) {
    Block out{};
    for (std::size_t i = 0; i < 16; ++i) out[i] = static_cast<std::uint8_t>(a[i] ^ b[i]);
    return out;
}

namespace {

// Doubling in GF(2^128), the CMAC subkey step.
Block twice(const Block &b) {
    Block out{};
    for (std::size_t i = 0; i < 16; ++i)
        out[i] = static_cast<std::uint8_t>((b[i] << 1) | (i + 1 < 16 ? b[i + 1] >> 7 : 0));
    if (b[0] & 0x80) out[15] ^= 0x87;
    return out;
}

} // namespace

Block cmac(const Block &key, std::span<const std::uint8_t> message) {
    const Aes128 aes(key);
    const Block k1 = twice(aes.encrypt(Block{}));
    const Block k2 = twice(k1);
    const std::size_t blocks = message.empty() ? 1 : (message.size() + 15) / 16;
    const bool complete = !message.empty() && message.size() % 16 == 0;
    Block chain{};
    for (std::size_t n = 0; n < blocks; ++n) {
        Block block{};
        const std::size_t start = n * 16;
        const std::size_t take = std::min<std::size_t>(16, message.size() > start ? message.size() - start : 0);
        for (std::size_t i = 0; i < take; ++i) block[i] = message[start + i];
        if (n + 1 == blocks) {
            if (complete) {
                block = xor_blocks(block, k1);
            } else {
                block[take] = 0x80;
                block = xor_blocks(block, k2);
            }
        }
        chain = aes.encrypt(xor_blocks(chain, block));
    }
    return chain;
}

} // namespace pokke::save_crypto
