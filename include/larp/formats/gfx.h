// UI movies: the `GFX` container around a SWF tag stream (port of
// larp-formats gfx.rs of the released Rust build, 06c7b857).
//
// Reads an uncompressed movie's shapes, sprites, placements and class
// names, writes solid vector shapes, and builds a copy of a movie with some
// of its shapes replaced. It does not read compressed (`CFX`) movies, and it
// does not interpret scripts, fonts, bitmaps or placement matrices.
#pragma once

#include <array>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include "larp/core/base.h"

namespace larp::gfx {

/// Tag codes of the SWF tag stream.
inline constexpr u16 END = 0;
inline constexpr u16 SHOW_FRAME = 1;
inline constexpr u16 PLACE_OBJECT = 4;
inline constexpr u16 REMOVE_OBJECT = 5;
inline constexpr u16 DEFINE_BUTTON = 7;
inline constexpr u16 PLACE_OBJECT_2 = 26;
inline constexpr u16 REMOVE_OBJECT_2 = 28;
inline constexpr u16 DEFINE_SHAPE_3 = 32;
inline constexpr u16 DEFINE_BUTTON_2 = 34;
inline constexpr u16 DEFINE_SPRITE = 39;
inline constexpr u16 PLACE_OBJECT_3 = 70;
inline constexpr u16 SYMBOL_CLASS = 76;

/// The bytes of a movie's header: `GFX`, a version and the movie's length.
inline constexpr usize HEADER_BYTES = 8;

/// A position in twips (a twentieth of a pixel), y down.
struct Point {
  i32 x = 0;
  i32 y = 0;
  friend constexpr bool operator==(const Point&, const Point&) = default;
};

/// One edge of a contour, from where the previous one ended, in points of
/// some kind `P` (twips for a shape): a line to `to`, or a quadratic curve.
template <class P = Point>
struct Edge {
  bool curve = false;
  /// A line's control is its end.
  P control{};
  P to{};

  [[nodiscard]] static constexpr Edge line(P end) { return Edge{false, end, end}; }
  [[nodiscard]] static constexpr Edge curved(P control_point, P end) { return Edge{true, control_point, end}; }

  /// The same edge with every point moved by `place`.
  template <class F>
  [[nodiscard]] auto map(F&& place) const -> Edge<decltype(place(to))> {
    using Q = decltype(place(to));
    if (!curve) return Edge<Q>::line(place(to));
    return Edge<Q>::curved(place(control), place(to));
  }

  friend constexpr bool operator==(const Edge&, const Edge&) = default;
};

/// One closed outline, in points of some kind `P` (twips for a shape).
template <class P = Point>
struct Contour {
  P start{};
  std::vector<Edge<P>> edges;

  /// Its start, then each edge's control and end.
  [[nodiscard]] std::vector<P> points() const {
    std::vector<P> found;
    found.reserve(1 + 2 * edges.size());
    found.push_back(start);
    for (const Edge<P>& edge : edges) {
      found.push_back(edge.control);
      found.push_back(edge.to);
    }
    return found;
  }

  /// The same outline with every point moved by `place`.
  template <class F>
  [[nodiscard]] auto map(F&& place) const -> Contour<decltype(place(start))> {
    Contour<decltype(place(start))> moved;
    moved.start = place(start);
    moved.edges.reserve(edges.size());
    for (const Edge<P>& edge : edges) moved.edges.push_back(edge.map(place));
    return moved;
  }

  /// Whether its last edge ends where it starts.
  [[nodiscard]] bool closed() const { return !edges.empty() && edges.back().to == start; }

  friend bool operator==(const Contour&, const Contour&) = default;
};

/// The body of a `DefineShape3` tag, made by shape(). It carries the id of
/// the shape it defines.
struct ShapeBody {
  u16 id = 0;
  std::vector<u8> bytes;
  friend bool operator==(const ShapeBody&, const ShapeBody&) = default;
};

/// What one placement tag does at its depth.
struct Change {
  enum class Kind : u8 {
    /// A character placed at a free depth.
    Place,
    /// A character placed at a free depth as a mask over deeper ones.
    Mask,
    /// The character at the depth replaced by this one.
    Replace,
    /// The character at the depth moved or recoloured.
    Modify,
    /// The character at the depth removed.
    Remove,
    /// A placement this module does not read (`PlaceObject3`).
    Unread,
  };
  Kind kind = Kind::Unread;
  /// The character of Place, Mask and Replace; 0 otherwise.
  u16 character = 0;

  [[nodiscard]] static constexpr Change place(u16 c) { return {Kind::Place, c}; }
  [[nodiscard]] static constexpr Change mask(u16 c) { return {Kind::Mask, c}; }
  [[nodiscard]] static constexpr Change replace(u16 c) { return {Kind::Replace, c}; }
  [[nodiscard]] static constexpr Change modify() { return {Kind::Modify, 0}; }
  [[nodiscard]] static constexpr Change remove() { return {Kind::Remove, 0}; }
  [[nodiscard]] static constexpr Change unread() { return {Kind::Unread, 0}; }

  friend constexpr bool operator==(const Change&, const Change&) = default;
};

/// One placement tag of a timeline. `depth`: deeper characters are drawn
/// first.
struct Placement {
  /// The frame it is in, counted from 0.
  u16 frame = 0;
  u16 depth = 0;
  Change change;
  friend constexpr bool operator==(const Placement&, const Placement&) = default;
};

/// A sprite and its own timeline.
struct Sprite {
  u16 id = 0;
  std::vector<Placement> placements;
  friend bool operator==(const Sprite&, const Sprite&) = default;
};

/// One tag of a tag stream: its code, where its header starts and its body
/// (`body_start` up to `body_end`).
struct Tag {
  u16 code = 0;
  usize start = 0;
  usize body_start = 0;
  usize body_end = 0;
  friend constexpr bool operator==(const Tag&, const Tag&) = default;
};

/// The tags in `start..end` of `bytes`, up to and including the first end
/// tag. nullopt when the range is out of bounds (including `start > end`) or
/// a tag runs past the range.
[[nodiscard]] std::optional<std::vector<Tag>> tags(std::span<const u8> bytes, usize start, usize end);

/// Whether `header` starts an uncompressed movie `len` bytes long.
[[nodiscard]] bool names_movie(std::span<const u8, HEADER_BYTES> header, usize len) noexcept;

/// A defined shape seen from outside: its bounds in twips, and the colour of
/// its first fill style when that fill is solid.
struct ShapeLook {
  /// The left and top edges.
  Point low;
  /// The right and bottom edges.
  Point high;
  std::optional<std::array<u8, 4>> rgba;
  friend constexpr bool operator==(const ShapeLook&, const ShapeLook&) = default;
};

/// An uncompressed movie with its top-level tags listed. It views the bytes
/// it was parsed from, which must outlive it.
class Movie {
 public:
  /// Lists the tags of `bytes`. nullopt when they are not an uncompressed
  /// movie, the length in the header is not theirs, or a tag runs past the
  /// end.
  [[nodiscard]] static std::optional<Movie> parse(std::span<const u8> bytes);

  /// Where the first tag starts, after the header.
  [[nodiscard]] usize first() const noexcept { return first_; }
  [[nodiscard]] std::span<const Tag> tags() const noexcept { return tags_; }

  /// How many `DefineShape3` tags define each shape id.
  [[nodiscard]] const std::unordered_map<u16, usize>& shape_counts() const noexcept { return shape_counts_; }

  /// The bounds and the first fill of the shape `id`, when one
  /// `DefineShape3` defines it and its fields can be read.
  [[nodiscard]] std::optional<ShapeLook> shape_look(u16 id) const;

  /// Whether the movie defines buttons, whose records place characters this
  /// module does not read.
  [[nodiscard]] bool defines_buttons() const noexcept;

  /// The placements of the movie's own timeline. nullopt when one is too
  /// short for its fields.
  [[nodiscard]] std::optional<std::vector<Placement>> timeline() const;

  /// The movie's sprites: an id, a frame count, then tags of their own.
  /// nullopt when a sprite's tags run past its body or a placement is too
  /// short.
  [[nodiscard]] std::optional<std::vector<Sprite>> sprites() const;

  /// The class name the movie gives each character it exports, without its
  /// NUL: a count, then a character id and a name each. nullopt when a table
  /// is cut short.
  [[nodiscard]] std::optional<std::vector<std::pair<u16, std::span<const u8>>>> classes() const;

  /// A copy of the movie in which each body replaces the shape it names, and
  /// every other tag is as it was. nullopt when two bodies name one shape,
  /// or a body names no `DefineShape3` or more than one.
  [[nodiscard]] std::optional<std::vector<u8>> replace_shapes(std::span<const ShapeBody> bodies) const;

 private:
  Movie() = default;

  std::span<const u8> bytes_;
  usize first_ = 0;
  std::vector<Tag> tags_;
  std::unordered_map<u16, usize> shape_counts_;
};

/// A `DefineShape3` body: `contours` filled with one solid colour, holes
/// running the other way to the outer contours. Every edge carries the
/// colour as fill style 0. nullopt when a contour does not end where it
/// starts, or a coordinate does not fit the record's fields.
[[nodiscard]] std::optional<ShapeBody> shape(u16 id, std::array<u8, 4> rgba, std::span<const Contour<Point>> contours);

}  // namespace larp::gfx
