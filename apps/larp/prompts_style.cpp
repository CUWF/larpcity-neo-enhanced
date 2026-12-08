// The prompt style's choice, apart from what it reads from the host (the
// released Rust build's run.rs, 06c7b857: `prompts_asked` and
// `pick_prompt_style`; larp-hle's `playstation::in_path`); see prompts.h.
#include "prompts.h"

#include "larp/core/switch.h"

namespace larp::app::prompts {

Asked prompts_asked(std::optional<std::string_view> value) {
  static constexpr std::string_view words[] = {
      "auto", "playstation", "ps", "dualsense", "keys", "keycaps", "keyboard", "kb", "xbox",
  };
  const std::optional<std::string_view> word = switches::word_in("LARP_PROMPTS", value, words);
  if (!word) return Asked{};
  if (*word == "xbox") return Asked{.kind = Asked::Kind::Xbox};
  if (*word == "playstation" || *word == "ps" || *word == "dualsense")
    return Asked{.kind = Asked::Kind::Forced, .style = Style::PlayStation};
  if (*word == "keys" || *word == "keycaps" || *word == "keyboard" || *word == "kb")
    return Asked{.kind = Asked::Kind::Forced, .style = Style::KeyCaps};
  return Asked{};
}

std::optional<Style> pick_prompt_style(ControlsMode mode, const std::function<bool()>& playstation_pad,
                                       const std::function<bool()>& xinput_pad) {
  if (mode == ControlsMode::Mnk) return Style::KeyCaps;
  if (playstation_pad()) return Style::PlayStation;
  if (mode == ControlsMode::Pad || xinput_pad()) return std::nullopt;
  return Style::KeyCaps;
}

bool playstation_pad_in_path(std::string_view path) {
  std::string lower(path);
  for (char& c : lower) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
  }
  // Four hex digits after `key`, as Rust's `u16::from_str_radix` reads them.
  const auto hex = [&lower](std::string_view key) -> std::optional<u16> {
    const usize found = lower.find(key);
    if (found == std::string::npos) return std::nullopt;
    const usize at = found + key.size();
    if (lower.size() < at + 4) return std::nullopt;
    u32 value = 0;
    for (usize i = 0; i < 4; ++i) {
      const char c = lower[at + i];
      if (c >= '0' && c <= '9') {
        value = value * 16 + static_cast<u32>(c - '0');
      } else if (c >= 'a' && c <= 'f') {
        value = value * 16 + static_cast<u32>(c - 'a') + 10;
      } else if (i == 0 && c == '+') {
        continue;
      } else {
        return std::nullopt;
      }
    }
    return static_cast<u16>(value);
  };
  std::optional<u16> vendor = hex("vid_");
  if (!vendor) vendor = hex("vid&0002");
  if (!vendor) return false;
  std::optional<u16> product = hex("pid_");
  if (!product) product = hex("pid&");
  if (!product) return false;
  constexpr u16 SONY = 0x054C;
  if (*vendor != SONY) return false;
  // Both DualShock 4 revisions and the wireless adapter; the DualSense and
  // the DualSense Edge.
  return *product == 0x05C4 || *product == 0x09CC || *product == 0x0BA0 || *product == 0x0CE6 || *product == 0x0DF2;
}

}  // namespace larp::app::prompts
