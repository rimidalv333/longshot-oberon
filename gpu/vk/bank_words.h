// (2026-12-22, TURBO7 / BW1) RX_VK_BANK_WORDS (on with RX_VK_TURBO=1; =0 off, =2 every word compared): a word of a driver bank (c0, c2) read where it comes
// from (_tools/tests/bank_words_test.cpp).
//
// A draw or dispatch asks a dozen words and more of them, for its storage buffers' addresses and its textures' handles, and each went
// through vk_bank.cpp driver_bank_word's rules anew: for a compute program its layout first, under a lock and in a map, which made most of a
// dispatch's 8 us (turbo6.log). But nearly every word is a copy of one word of the bound state, always the same one for a stage (for
// c0 of compute, for a program). Which one is found by asking driver_bank_word itself once, with a state whose every word says where
// it is; what it answers from anything else is asked of it each time, as before.
#pragma once
#include <cstdint>
#include <cstring>
#include <memory>
#include <type_traits>

namespace bank_words {

constexpr uint32_t kWords = 0xA00 / 4;   // (a bank's)

/// State: the bound state (trivially copied); Ask(state, bank, stage, offset): the word; Fix(state, now): what the probe takes of the state
/// asked about (its program), and what must not be a mark. One thread
template <class State, class Ask, class Fix>
class Map {
    static_assert(std::is_trivially_copyable_v<State> && sizeof(State) % 4 == 0 && sizeof(State) / 4 < 32000);

public:
    /// The word's place in the state, in words, + 1; -1: ask. compute0: c0 of a compute program, laid out by its serial
    int place(const State& s, int bank, int stage, uint32_t offset, uint64_t serial, bool compute0) {
        int16_t* at;
        if (compute0) {
            Compute& c = compute_[(size_t)(serial * 0x9E3779B97F4A7C15ull >> 56)];
            if (c.serial != serial) {
                c.serial = serial;
                std::memset(c.at, 0, sizeof c.at);
            }
            at = &c.at[offset / 4];
        } else {
            at = &fixed_[bank == 2][stage][offset / 4];
        }
        if (!*at) *at = find(s, bank, stage, offset);
        return *at;
    }
    static uint32_t word(const State& s, int place) {
        uint32_t v;
        std::memcpy(&v, reinterpret_cast<const char*>(&s) + (size_t)(place - 1) * 4, 4);
        return v;
    }
    int64_t asked = 0, found = 0, wrong = 0;

private:
    static constexpr uint32_t kMark[2] = {0x9E370000u, 0x61C90000u};
    struct Compute {
        uint64_t serial = ~0ull;
        int16_t at[kWords]{};
    };
    int16_t fixed_[2][8][kWords]{};
    std::unique_ptr<Compute[]> compute_{new Compute[256]()};
    std::unique_ptr<State> probe_[2];
    int16_t find(const State& s, int bank, int stage, uint32_t offset) {
        asked++;
        uint32_t w[2];
        for (int i = 0; i < 2; i++) {
            if (!probe_[i]) {
                probe_[i] = std::make_unique<State>();
                uint32_t* p = reinterpret_cast<uint32_t*>(probe_[i].get());
                for (uint32_t k = 0; k < sizeof(State) / 4; k++) p[k] = kMark[i] + k;
            }
            Fix()(*probe_[i], s);
            w[i] = Ask()(*probe_[i], bank, stage, offset) - kMark[i];
        }
        if (w[0] != w[1] || w[0] >= sizeof(State) / 4) return -1;
        if (word(s, (int)w[0] + 1) != Ask()(s, bank, stage, offset)) {   // (and it holds for the state asked about)
            wrong++;
            return -1;
        }
        found++;
        return (int16_t)(w[0] + 1);
    }
};

}   // namespace bank_words
