// Glyph outlines from the host's fonts, for the key caps' labels (port of
// larp-game prompts/font.rs, 06c7b857). It reads outlines through GDI and
// draws nothing. The outline reader itself is prompts.cpp's
// detail::outline_contours.
#include "larp/game/prompts.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <span>

namespace larp::game::prompts {
namespace {

/// The faces to ask for, in order. Letters: Segoe UI in bold, heavy like the
/// letters of the title's own button pictures. Signs: Segoe UI Symbol, for
/// the signs of Enter and Backspace, which the first face lacks. Wine has
/// neither Segoe face; it has Tahoma, and the Linux fonts it can see often
/// include DejaVu Sans, which has both signs. MS Gothic, which Proton ships,
/// has the sign of Enter.
constexpr const wchar_t* LETTER_FACES[] = {L"Segoe UI", L"Tahoma"};
constexpr const wchar_t* SIGN_FACES[] = {L"Segoe UI Symbol", L"DejaVu Sans", L"MS Gothic"};

/// The largest outline taken.
constexpr DWORD LARGEST_OUTLINE_BYTES = 1u << 20;
/// The glyph index GDI gives a character the font lacks.
constexpr WORD MISSING_GLYPH = 0xFFFF;

struct Opened {
  HDC dc = nullptr;
  HFONT font = nullptr;
};

void close(Opened& opened) {
  if (opened.dc != nullptr) DeleteDC(opened.dc);
  if (opened.font != nullptr) DeleteObject(opened.font);
  opened = {};
}

std::optional<Opened> open_named(const wchar_t* face) {
  const HDC dc = CreateCompatibleDC(nullptr);
  if (dc == nullptr) return std::nullopt;
  const HFONT font = CreateFontW(-detail::EM_PIXELS, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, 0, 0, face);
  if (font == nullptr) {
    DeleteDC(dc);
    return std::nullopt;
  }
  SelectObject(dc, font);
  return Opened{dc, font};
}

wchar_t ascii_lower(wchar_t c) { return (c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c + (L'a' - L'A')) : c; }

/// Whether GDI gave this font the face `name` asked for.
bool is_named(const Opened& opened, const wchar_t* name) {
  wchar_t got[64] = {};
  const int count = GetTextFaceW(opened.dc, static_cast<int>(std::size(got)), got);
  usize len = std::min<usize>(count > 0 ? static_cast<usize>(count) : 0, std::size(got));
  while (len > 0 && got[len - 1] == L'\0') --len;
  const usize wanted = wcslen(name);
  if (len != wanted) return false;
  for (usize i = 0; i < len; ++i) {
    if (ascii_lower(got[i]) != ascii_lower(name[i])) return false;
  }
  return true;
}

/// The first of the face's names the host has, or the first name, which GDI
/// then draws with a face of its own choosing.
std::optional<Opened> open_face(std::span<const wchar_t* const> names) {
  for (const wchar_t* name : names) {
    std::optional<Opened> opened = open_named(name);
    if (!opened) continue;
    if (is_named(*opened, name)) return opened;
    close(*opened);
  }
  return open_named(names[0]);
}

/// The character's outline; nullopt when the font has no glyph for it.
std::optional<Glyph> glyph_of(HDC dc, char32_t character) {
  // One UTF-16 unit only.
  if (character > 0xFFFF || (character >= 0xD800 && character <= 0xDFFF)) return std::nullopt;
  const wchar_t unit = static_cast<wchar_t>(character);
  MAT2 identity{};
  identity.eM11.value = 1;
  identity.eM22.value = 1;
  const UINT format = GGO_NATIVE | GGO_UNHINTED;
  WORD index = MISSING_GLYPH;
  GLYPHMETRICS metrics{};
  GetGlyphIndicesW(dc, &unit, 1, &index, GGI_MARK_NONEXISTING_GLYPHS);
  if (index == MISSING_GLYPH) return std::nullopt;
  // With no buffer the call only measures.
  const DWORD size = GetGlyphOutlineW(dc, unit, format, &metrics, 0, nullptr, &identity);
  if (size == GDI_ERROR || size > LARGEST_OUTLINE_BYTES) return std::nullopt;
  std::vector<u8> bytes(size);
  const DWORD written = GetGlyphOutlineW(dc, unit, format, &metrics, size, bytes.data(), &identity);
  if (written != size) return std::nullopt;
  std::optional<std::vector<gfx::Contour<EmPoint>>> contours = detail::outline_contours(bytes);
  if (!contours) return std::nullopt;
  return Glyph{.contours = std::move(*contours),
               .advance_ems = static_cast<double>(metrics.gmCellIncX) / static_cast<double>(detail::EM_PIXELS)};
}

}  // namespace

Fonts::Fonts() {
  const std::optional<Opened> letters = open_face(LETTER_FACES);
  const std::optional<Opened> signs = open_face(SIGN_FACES);
  if (letters) fonts_[0] = Font{letters->dc, letters->font};
  if (signs) fonts_[1] = Font{signs->dc, signs->font};
}

Fonts::~Fonts() {
  for (Font& font : fonts_) {
    Opened opened{static_cast<HDC>(font.dc), static_cast<HFONT>(font.font)};
    close(opened);
    font = {};
  }
}

std::optional<Glyph> Fonts::glyph(char32_t character) const {
  for (const Font& font : fonts_) {
    if (font.dc == nullptr) continue;
    if (std::optional<Glyph> found = glyph_of(static_cast<HDC>(font.dc), character)) return found;
  }
  return std::nullopt;
}

}  // namespace larp::game::prompts
