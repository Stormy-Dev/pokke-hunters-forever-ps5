// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The disc's textures sharpened while the game plays (sharp_textures.hpp), as the game's menu asks for it: textures::Making, MHForever.

#include "setup_flow.hpp"
#include "texture_making.hpp"

#include <atomic>
#include <functional>
#include <mutex>
#include <string>

#include <pthread.h>

namespace mhf::ps5 {

class SharpBehind {
public:
    // `wish`: keeps what the player decided for the next start. All three outlive this.
    SharpBehind(SharpTextures &sharp, const ReadyGame &game, SharpStrength strength, std::function<void(SharpWish)> wish, std::function<void(const std::string &)> log);
    ~SharpBehind(); // stops, and waits until it has
    SharpBehind(const SharpBehind &) = delete;
    SharpBehind &operator=(const SharpBehind &) = delete;

    [[nodiscard]] psp::textures::Making &making() { return making_; }
    void start(int after_seconds = 0); // the game's own start comes first

private:
    void work();
    void end_thread(); // under mutex_
    SharpTextures &sharp_;
    const ReadyGame &game_;
    std::function<void(SharpWish)> wish_;
    std::function<void(const std::string &)> log_;
    psp::textures::Making making_;
    std::mutex mutex_; // the players' menus are on threads of their own
    pthread_t thread_{};
    bool running_{};
    int after_{};
    std::atomic<bool> stop_{false};
};

} // namespace mhf::ps5
