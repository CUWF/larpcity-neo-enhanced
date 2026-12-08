// System dialogs a title opens (port of larp-hle modules/xgameui.rs).
#include <initializer_list>
#include <windows.h>

#include "larp/hle/modules/xgameui.h"

#include <optional>
#include <vector>

#include "larp/core/log.h"
#include "larp/hle/modules/xasync.h"

namespace larp::hle::xgameui {

namespace detail {

std::string limit(std::string_view typed, u32 max) {
  if (max == 0) return std::string(typed);
  usize chars = 0;
  for (usize i = 0; i < typed.size(); ++i) {
    // A byte that starts a character.
    if ((static_cast<u8>(typed[i]) & 0xC0) != 0x80) {
      if (chars == max) return std::string(typed.substr(0, i));
      ++chars;
    }
  }
  return std::string(typed);
}

}  // namespace detail

namespace {

using xasync::AsyncBlock;
using xgameruntime::Hresult;
using xgameruntime::Interface;
using xgameruntime::kOk;
using xgameruntime::Methods;
using xgameruntime::Object;
using xgameruntime::put;

using This = const Object*;

// Identities of our calls. (Not const: each must keep an address of its own.)
char g_profile = 0;
char g_text_entry = 0;

usize count_chars(std::string_view s) noexcept {
  usize n = 0;
  for (const char c : s) {
    if ((static_cast<u8>(c) & 0xC0) != 0x80) ++n;
  }
  return n;
}

namespace dialog {

constexpr int kEdit = 100;

// The dialog's state, behind its user data while it runs.
struct Entry {
  u32 max;
  std::optional<std::string> typed;
};

std::wstring widen(std::string_view s) {
  if (s.empty()) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  if (n <= 0) return {};
  std::wstring out(static_cast<usize>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
  return out;
}

std::string narrow_utf8(std::wstring_view s) {
  if (s.empty()) return {};
  const int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
  if (n <= 0) return {};
  std::string out(static_cast<usize>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n, nullptr, nullptr);
  return out;
}

INT_PTR CALLBACK procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
  // Our dialog; its user data is the `Entry` from ask(), stored at
  // WM_INITDIALOG.
  const HWND edit = GetDlgItem(window, kEdit);
  switch (message) {
    case WM_INITDIALOG: {
      SetWindowLongPtrW(window, GWLP_USERDATA, lparam);
      const Entry* entry = reinterpret_cast<const Entry*>(lparam);
      SendMessageW(edit, EM_LIMITTEXT, static_cast<WPARAM>(entry->max), 0);
      SendMessageW(edit, EM_SETSEL, 0, static_cast<LPARAM>(-1));
      SetFocus(edit);
      return 0;  // focus set here
    }
    case WM_COMMAND: {
      Entry* entry = reinterpret_cast<Entry*>(GetWindowLongPtrW(window, GWLP_USERDATA));
      switch (static_cast<int>(wparam & 0xffff)) {
        case IDOK: {
          std::wstring buffer(static_cast<usize>(GetWindowTextLengthW(edit)) + 1, L'\0');
          const int n = GetWindowTextW(edit, buffer.data(), static_cast<int>(buffer.size()));
          if (entry != nullptr) {
            entry->typed = narrow_utf8(std::wstring_view(buffer.data(), static_cast<usize>(n > 0 ? n : 0)));
          }
          EndDialog(window, 1);
          return 1;
        }
        case IDCANCEL:
          EndDialog(window, 0);
          return 1;
        default:
          return 0;
      }
    }
    default:
      return 0;
  }
}

// The description, an edit box with the default text, OK and Cancel, from
// an in-memory template (dialog units, the system font); Enter accepts, Esc
// cancels; nothing if dismissed.
std::optional<std::string> ask(std::string_view title, std::string_view description, std::string_view initial,
                               u32 max) {
  std::vector<u16> t;
  const auto dword = [&t](u32 v) {
    t.push_back(static_cast<u16>(v & 0xffff));
    t.push_back(static_cast<u16>(v >> 16));
  };
  const auto string = [&t](std::string_view s) {
    for (const wchar_t c : widen(s)) {
      if (c != 0) t.push_back(static_cast<u16>(c));
    }
    t.push_back(0);
  };
  const u32 style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
  const u32 flags = static_cast<u32>(DS_MODALFRAME | DS_CENTER | DS_SETFOREGROUND);
  dword(style | flags);
  dword(WS_EX_TOPMOST);
  for (const u16 v : std::initializer_list<u16>{4, 0, 0, 240, 62, 0, 0}) t.push_back(v);  // items, x, y, cx, cy, no menu, default class
  string(title);
  const auto item = [&](u32 item_style, const u16 (&rect)[4], u16 id, u16 cls, std::string_view caption) {
    if (t.size() % 2 == 1) t.push_back(0);  // items start on a DWORD
    dword(static_cast<u32>(WS_CHILD | WS_VISIBLE) | item_style);
    dword(0);
    for (const u16 v : rect) t.push_back(v);
    t.push_back(id);
    t.push_back(0xffff);
    t.push_back(cls);
    string(caption);
    t.push_back(0);  // no creation data
  };
  const u16 button = 0x80, edit = 0x81, label = 0x82;
  const u32 tab = WS_TABSTOP;
  const u16 label_rect[4] = {7, 7, 226, 10};
  item(0, label_rect, 0xffff, label, description);
  const u16 edit_rect[4] = {7, 20, 226, 12};
  item(static_cast<u32>(WS_BORDER) | tab | static_cast<u32>(ES_AUTOHSCROLL), edit_rect, static_cast<u16>(kEdit), edit,
       initial);
  const u16 ok_rect[4] = {129, 40, 50, 14};
  item(static_cast<u32>(BS_DEFPUSHBUTTON) | tab, ok_rect, static_cast<u16>(IDOK), button, "OK");
  const u16 cancel_rect[4] = {183, 40, 50, 14};
  item(static_cast<u32>(BS_PUSHBUTTON) | tab, cancel_rect, static_cast<u16>(IDCANCEL), button, "Cancel");
  // The template must start on a DWORD.
  std::vector<u32> aligned;
  aligned.reserve(t.size() / 2 + 1);
  for (usize i = 0; i < t.size(); i += 2) {
    const u32 high = i + 1 < t.size() ? t[i + 1] : 0u;
    aligned.push_back(static_cast<u32>(t[i]) | (high << 16));
  }
  Entry entry{max, std::nullopt};
  // A complete template and our dialog procedure; `entry` outlives the
  // modal dialog.
  DialogBoxIndirectParamW(GetModuleHandleW(nullptr), reinterpret_cast<const DLGTEMPLATE*>(aligned.data()), nullptr,
                          &procedure, reinterpret_cast<LPARAM>(&entry));
  return entry.typed;
}

}  // namespace dialog

Hresult profile_card_async(This, AsyncBlock* block, const void*, u64 xuid) {
  LARP_LOG(Debug, "hle", "profile card: nothing to show", log_arg("xuid", xuid));
  return xasync::finished(block, &g_profile, kOk);
}
Hresult profile_card_result(This, AsyncBlock* block) {
  return xasync::XAsyncGetResult(block, &g_profile, 0, nullptr, nullptr);
}

// The title treats `E_ABORT` as cancelled and goes on; any other failure as
// an error.
Hresult text_entry_async(This, AsyncBlock* block, const char* title, const char* description, const char* initial,
                         u32, u32 max_length) {
  const std::string title_text = xgameruntime::text(title).value_or(std::string());
  const std::string description_text = xgameruntime::text(description).value_or(std::string());
  const std::string initial_text = xgameruntime::text(initial).value_or(std::string());
  LARP_LOG(Debug, "hle", "text entry: asked", log_arg("title", title_text),
           log_arg("description", description_text), log_arg("max_length", max_length));
  return xasync::pending_with(
      block, &g_text_entry, [title_text, description_text, initial_text, max_length]() -> xasync::AsyncData {
        const std::optional<std::string> typed = dialog::ask(title_text, description_text, initial_text, max_length);
        if (!typed) {
          LARP_LOG(Debug, "hle", "text entry: cancelled");
          return std::unexpected(xasync::kAbort);
        }
        const usize length = count_chars(*typed);
        LARP_LOG(Debug, "hle", "text entry: done", log_arg("length", length));
        const std::string limited = detail::limit(*typed, max_length);
        std::vector<u8> bytes(limited.begin(), limited.end());
        bytes.push_back(0);
        return bytes;
      });
}
// Bytes of the result, its NUL included.
Hresult text_entry_size(This, AsyncBlock* block, u32* out) {
  usize size = 0;
  const Hresult hr = xasync::XAsyncGetResultSize(block, &size);
  if (hr < 0) return hr;
  return put(out, static_cast<u32>(size));
}
Hresult text_entry_result(This, AsyncBlock* block, u32 size, char* buffer, u32* used) {
  usize written = 0;
  const Hresult hr = xasync::XAsyncGetResult(block, &g_text_entry, size, buffer, &written);
  if (hr < 0 || used == nullptr) return hr;
  return put(used, static_cast<u32>(written));
}

const Methods<20> kVtable = {{
    LARP_HLE_MISSING(0),
    LARP_HLE_SLOT(xgameruntime::add_ref),
    LARP_HLE_SLOT(xgameruntime::add_ref),
    LARP_HLE_MISSING(3),                 // 0x18 message dialog
    LARP_HLE_MISSING(4),                 // 0x20
    LARP_HLE_MISSING(5),                 // 0x28 send invite
    LARP_HLE_MISSING(6),                 // 0x30
    LARP_HLE_SLOT(profile_card_async),   // 0x38
    LARP_HLE_SLOT(profile_card_result),  // 0x40
    LARP_HLE_MISSING(9),                 // 0x48 achievements
    LARP_HLE_MISSING(10),                // 0x50
    LARP_HLE_MISSING(11),                // 0x58 player picker
    LARP_HLE_MISSING(12),                // 0x60
    LARP_HLE_MISSING(13),                // 0x68
    LARP_HLE_MISSING(14),                // 0x70 error dialog
    LARP_HLE_MISSING(15),                // 0x78
    LARP_HLE_MISSING(16),                // 0x80 notification position
    LARP_HLE_SLOT(text_entry_async),     // 0x88
    LARP_HLE_SLOT(text_entry_size),      // 0x90
    LARP_HLE_SLOT(text_entry_result),    // 0x98
}};

}  // namespace

const xgameruntime::Object object{kVtable.slots, "game ui"};

namespace {
const Interface kInterfaces[] = {{kProvider, kIid2026, &object}};
}  // namespace

std::span<const xgameruntime::Interface> interfaces() noexcept { return kInterfaces; }

}  // namespace larp::hle::xgameui
