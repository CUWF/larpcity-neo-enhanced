// More recording threads than the title's build has: eight, or what
// `LARP_SUBRENDER_WORKERS` asks (6 to 8; 5 leaves the title as it is). Port
// of the Rust front end's subrender.rs; the build's table is
// larp/game/subrender.h, the mechanisms are the loader's (relocate, replay,
// after, detour). What is done about each of the title's per-thread arrays,
// counts and encodings is told at the top of subrender.cpp.
#pragma once

#include <array>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "larp/core/base.h"
#include "larp/game/subrender.h"

namespace larp::app::subrender {

// Gives the title in the image at `base` the recording threads asked for, if
// it is a build we have the table for. Call before any other hook is placed
// (a detour's moved instructions would keep an address this aims elsewhere)
// and before the title runs.
void recording_threads(std::string_view blake3_hex, uptr base);

namespace detail {

// The build's recording threads, and the elements it has by slot.
inline constexpr usize kBuilt = 5;

using game::subrender::By;
using game::subrender::Subrender;
using game::subrender::Table;

// The element of an added thread (its number among the added ones, its index
// byte) in an array addressed by `by`.
[[nodiscard]] usize element(By by, usize k, u8 index) noexcept;
// The elements the build has in an array, and the elements it gets.
[[nodiscard]] std::pair<usize, usize> elements(By by, u8 highest) noexcept;
// The bytes a moved array gets: every row where it is, and the last one as
// long as the highest element needs.
[[nodiscard]] usize room(const Table& t, u8 highest) noexcept;

// The particle manager's three arrays at its end, (offset, bytes, fill), and
// the object's size with them.
struct ParticleArray {
  usize at, bytes;
  u8 fill;
};
[[nodiscard]] std::pair<std::array<ParticleArray, 3>, usize> particle_arrays(const Subrender& s) noexcept;
// The async queue's length with an event for every slot.
[[nodiscard]] usize async_queue_size(const Subrender& s) noexcept;
// The stubs written over the index byte's store and the waiter's tag.
[[nodiscard]] std::vector<u8> index_store_stub(const Subrender& s);
[[nodiscard]] std::vector<u8> tag_stub(const Subrender& s);
// The recording threads to run, if more than the build's: what `text` (the
// value of LARP_SUBRENDER_WORKERS, if set) asks for, else `most`. `bad` is
// set where the text is no count from the build's to `most`.
[[nodiscard]] std::optional<usize> asked(std::optional<std::string_view> text, usize most, bool* bad) noexcept;

}  // namespace detail

}  // namespace larp::app::subrender
