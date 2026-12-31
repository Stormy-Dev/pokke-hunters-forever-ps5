// The textures that come out worse with the first of the two networks (4x, then halved and given to the second): it draws a pattern into
// what is smooth (skies, fog, beams of light), wipes out small bright points (stars, sparks) and roughens the hunter's skin. They go through
// the second alone. By the end of their key (texels and palette); the American and the European disc have the same ones. Chosen by eye.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <string_view>

namespace mhf::ps5 {

inline constexpr std::array<std::uint64_t, 171> kOnceOnly{{ // sorted
    0x021c7de85de97794, 0x051a273435909976, 0x06944caae1540ea3, 0x073597725375cd0b, 0x084b0000bf6f1147, 0x09bee51081c70889,
    0x0a454e68374d2237, 0x0a60216201c704cf, 0x0b2c0eba8a602141, 0x0b5cd290f6a0e51d, 0x0c0bc1f25c7a440b, 0x0e1ecc8e51aa366d,
    0x0ebd54351ad0f53a, 0x0ef5ce498c8be196, 0x1063d42bd55e11d9, 0x17161b169aba1541, 0x1786136439b2253c, 0x18c97858864671b1,
    0x1930717658c37aec, 0x20525907941952f8, 0x22a42afcad623df4, 0x23d178c1f141e29a, 0x23d7fe66f2a8a9fd, 0x25cb1fc2adbbaa85,
    0x268b2f7d400c9fe0, 0x2a940ee43b1d72b9, 0x2c268355a212447e, 0x2c268355f131fa05, 0x2c268355fc665518, 0x2d5b94c89d22b3c7,
    0x2e290d934e57fb4a, 0x2ebb490ef64e0937, 0x2f3558a2ac113236, 0x306dbec0ac426ae5, 0x30e7c557910442d7, 0x3163013e98ff7376,
    0x3564e5f8ca0bd83f, 0x35d188fbbbeff2a2, 0x35f6a88500ae11b2, 0x3b01fcbf5761221e, 0x3bb7f44843816346, 0x3cd95dbb8978038c,
    0x3e2c67ce9b3d6eef, 0x3ff34ea92f6756c8, 0x40ce3a0e9117f051, 0x43a74d6ae7ac75e3, 0x4651f5f9cb5f4043, 0x46b647a87d177ce8,
    0x47bf682d7d465107, 0x48aca6a93546b656, 0x4a760cb310faf895, 0x4afdeef57f4bc010, 0x4b74315d8294b799, 0x4b9c02d2f930b936,
    0x4ba0698719f5f8ff, 0x4bfa80b907b66234, 0x4c1acae28b417f27, 0x4c1acae2c4a6e9ac, 0x4d06d04b9be2f5b3, 0x4d9a71deee7006db,
    0x4f57aec9f8f3700c, 0x4fdcd93c2b7f7bea, 0x503897572f88b56b, 0x51e43b862d6152ac, 0x5360d132311968ae, 0x53a443fd3b140fe7,
    0x54446749a4857b19, 0x553316addeac5a8e, 0x56d3672dee0c4fca, 0x590ec519b596ea65, 0x5b01633368ae7c84, 0x5b7106e58d8a4ed9,
    0x5d1ea1964c4070a9, 0x5ee5b5b54fdc0558, 0x5f81c67c2db5bf96, 0x62f921217ead73ce, 0x62fb978b15380a9c, 0x63562a198b10fa1c,
    0x63a8be0bbadc0995, 0x63f4e9002bbe93aa, 0x655cd8cdb2035247, 0x66feaeab71b3eaa7, 0x66feaeabb716ca79, 0x6a1837632671fcab,
    0x6b73531e9ecc16c0, 0x728d9eb271c5866f, 0x747616e629da58e1, 0x74bd60c947ffa8ed, 0x7849622119d2ced8, 0x7d12833b3836d30b,
    0x7d390da6d22d1128, 0x7dbf62c8456b0fd6, 0x80b6882bf21edf4a, 0x80fb697792ce6813, 0x8181f52966173906, 0x82ace7341b512b27,
    0x82c23dd96f058e4f, 0x867490ac2540ee16, 0x8822987db14db3cc, 0x88da86f862aac412, 0x8a5747f221647c75, 0x8c8044f7eefd962e,
    0x8c80567b51756a9e, 0x8ca1e73310798fad, 0x8fdfbf26687f211e, 0x918a8b012729aba8, 0x945cad78344e23df, 0x96539f2c42c28644,
    0x97a5139c466a0f3b, 0x991a2f7cfd802508, 0x9cc02bbb5ba38c60, 0x9dd477540df1f49d, 0x9e66f61eeb3d47ca, 0xa27bfcef235792d5,
    0xa3cd84fb34064167, 0xa40a0b0cdd3fb416, 0xa435e2533494ca3f, 0xa49602bfd4d56e09, 0xa62478f0dc6b9eda, 0xa63ef58e4c0cf00c,
    0xa760176ea0e9ffc0, 0xa82b40daa3705f6e, 0xab0b724e88d064a0, 0xac1510ac2abb959a, 0xadc0e983a3c2edf3, 0xb0f14b04ce149e3b,
    0xb345c364c6eeb400, 0xb3a161aced05cebb, 0xb570b3120816cbda, 0xb6bbc7097bbd17f3, 0xb70de02844c3b6f2, 0xb94f2647fbe666eb,
    0xbb0c69bcfc485dcc, 0xbe3f0c50714d87f3, 0xc0a952114b0e5617, 0xc238ef09720b361f, 0xc5e08f6ceb1670bc, 0xc6aa4c1d78e0cdce,
    0xc73d52f94f7e6f94, 0xc7d53cf94a02f56f, 0xcce15e5da87a807f, 0xcdf6e5cbbe287266, 0xd01bff233c035ebf, 0xd33fd6d089781651,
    0xd365446db40ee671, 0xd65483e3fb273ea3, 0xd68b0022d3b943d6, 0xd7a879f3fe65cec6, 0xd8e2adbbfa41e5d9, 0xdc15061f3e849e33,
    0xde8d56d29f2b3333, 0xdf7bc0224f68b3e5, 0xe589886c9ab33a06, 0xe616d2884b2db87a, 0xe764bec732712b53, 0xe81a76e4dedcbac2,
    0xea5904951702f3d9, 0xee66176ee65cf51f, 0xf04968eafbb829fe, 0xf305fafe669d2848, 0xf4206599086aa795, 0xf46c4f33a3b71871,
    0xfb6d19d1ab690858, 0xfbbf7fe3220d305f, 0xfbfebd8003bc4304, 0xfc71e9c931d56309, 0xfe1e441829794a36, 0xfe666015d59c9b61,
    0xffd9f209909dd2e8, 0xffd9f209b1db0adb, 0xffd9f30833d2b53d,
}};
static_assert(std::is_sorted(kOnceOnly.begin(), kOnceOnly.end()));

// `name`: DiscTexture::names[0].
[[nodiscard]] inline bool once_only(std::string_view name) {
    if (name.size() < 16) return false;
    std::uint64_t key = 0;
    for (const char c : name.substr(name.size() - 16)) key = key << 4 | static_cast<std::uint64_t>(c <= '9' ? c - '0' : c - 'a' + 10);
    return std::binary_search(kOnceOnly.begin(), kOnceOnly.end(), key);
}

} // namespace mhf::ps5
