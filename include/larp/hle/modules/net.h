// A console without a network cable: the title reaches loopback only (port
// of larp-hle modules/net.rs).
//
// Every way out of Winsock and WinHTTP a title can import or look up by
// name is vetted here; the rest of both DLLs is the host's own.
//
// * Connects (also by name, by list, `ConnectEx` from `WSAIoctl`) and
//   datagram sends to anything but 127.0.0.0/8 and ::1 fail with
//   `WSAENETUNREACH`.
// * Forward lookups other than `localhost` and IP literals fail with
//   `WSAHOST_NOT_FOUND`; reverse lookups of other addresses come back
//   numeric, or fail if a name is required, as with no network.
// * `WinHttpConnect` to a host that is not loopback fails with
//   `ERROR_WINHTTP_CANNOT_CONNECT`, so no request (or WebSocket) handle can
//   exist for one. Proxies are off and proxy auto-detection (WPAD, PAC
//   downloads) fails with `ERROR_WINHTTP_AUTODETECTION_FAILED`.
// * A bind to all interfaces is narrowed to loopback, so nothing on the
//   network can connect in.
//
// Names: the Winsock error names are macros in the Windows headers, so the
// constants here are spelled kNetUnreach, kHostNotFound...
#pragma once

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "larp/core/base.h"
#include "larp/hle/registry.h"

namespace larp::hle::net {

using Socket = usize;
using Handle = void*;

inline constexpr i32 kSocketError = -1;
inline constexpr Socket kInvalidSocket = ~Socket{0};
inline constexpr i32 kInval = 10022;            // WSAEINVAL
inline constexpr i32 kAddrNotAvail = 10049;     // WSAEADDRNOTAVAIL
inline constexpr i32 kNetUnreach = 10051;       // WSAENETUNREACH
inline constexpr i32 kServiceNotFound = 10108;  // WSASERVICE_NOT_FOUND
inline constexpr i32 kHostNotFound = 11001;     // WSAHOST_NOT_FOUND
inline constexpr u32 kWinHttpCannotConnect = 12029;        // ERROR_WINHTTP_CANNOT_CONNECT
inline constexpr u32 kWinHttpAutodetectionFailed = 12180;  // ERROR_WINHTTP_AUTODETECTION_FAILED
inline constexpr u16 kAfInet = 2;
inline constexpr u16 kAfInet6 = 23;

// The pure parts: addresses and names, as Rust's std::net reads and shows
// them (the decisions hang on exactly that grammar).
namespace detail {

struct IpAddr {
  bool v6 = false;
  // IPv4 uses the first four bytes; the rest stay zero.
  std::array<u8, 16> bytes{};

  friend bool operator==(const IpAddr&, const IpAddr&) = default;
};

struct SocketAddr {
  IpAddr ip;
  u16 port = 0;

  friend bool operator==(const SocketAddr&, const SocketAddr&) = default;
};

[[nodiscard]] IpAddr ipv4(u8 a, u8 b, u8 c, u8 d) noexcept;
[[nodiscard]] IpAddr ipv6(const std::array<u8, 16>& bytes) noexcept;

// An IP literal: four decimal octets without leading zeros, or an IPv6
// address (one `::`, an embedded IPv4 tail; no zone, no brackets).
[[nodiscard]] std::optional<IpAddr> parse_ip(std::string_view text) noexcept;
// `1.2.3.4`; IPv6 compressed (`::1`, `2001:db8::1`, `::ffff:1.2.3.4`).
[[nodiscard]] std::string to_string(const IpAddr& ip);
// `1.2.3.4:80`, `[::1]:80`.
[[nodiscard]] std::string to_string(const SocketAddr& addr);

// An IPv4 or IPv6 `sockaddr` of `len` bytes.
[[nodiscard]] std::optional<SocketAddr> socket_addr(const u8* addr, i32 len) noexcept;
// A raw address of family `kind` (`gethostbyaddr` style).
[[nodiscard]] std::optional<IpAddr> raw_ip(const char* addr, i32 len, i32 kind) noexcept;

// 127.0.0.0/8, ::1, and the IPv4-mapped form of the former.
[[nodiscard]] bool loopback(const IpAddr& ip) noexcept;
// 0.0.0.0 or ::.
[[nodiscard]] bool unspecified(const IpAddr& ip) noexcept;
// `localhost` or a loopback literal (bracketed IPv6 too).
[[nodiscard]] bool loopback_name(std::string_view name) noexcept;
// Names answered without asking the network: none, `localhost`, IP literals.
[[nodiscard]] bool lookup_allowed(std::string_view name) noexcept;
// Connecting by name: 0 for loopback, else the Winsock error (a name would
// need a lookup, an address a route).
[[nodiscard]] i32 connect_name_error(std::string_view name) noexcept;

// What `bind` does with a local address.
enum class Bind : u8 { Pass, Narrow, Block };
// For Narrow, `local` is the `sockaddr` with loopback in place of "all
// interfaces".
[[nodiscard]] Bind bind_target(const u8* name, i32 len, std::vector<u8>& local);

// UTF-16 as UTF-8; unpaired surrogates become U+FFFD.
[[nodiscard]] std::string utf8_lossy(std::wstring_view text);

}  // namespace detail

// Connects.
i32 connect(Socket s, const u8* name, i32 len);
i32 WSAConnect(Socket s, const u8* name, i32 len, const void* caller_data, void* callee_data, const void* sqos,
               const void* gqos);
i32 WSAConnectByNameA(Socket s, const char* node, const char* service, u32* local_len, void* local, u32* remote_len,
                      void* remote, const void* timeout, void* reserved);
i32 WSAConnectByNameW(Socket s, const wchar_t* node, const wchar_t* service, u32* local_len, void* local,
                      u32* remote_len, void* remote, const void* timeout, void* reserved);
// Every candidate must be loopback.
i32 WSAConnectByList(Socket s, const u8* list, u32* local_len, void* local, u32* remote_len, void* remote,
                     const void* timeout, void* reserved);
Socket WSAJoinLeaf(Socket s, const u8* name, i32 len, const void* caller_data, void* callee_data, const void* sqos,
                   const void* gqos, u32 flags);
// The `ConnectEx` and `WSASendMsg` pointers it hands out are ours; the
// multi-pointer query (Registered I/O, whose `RIOSendEx` takes any address)
// is refused as by an old system. Other controls pass through.
i32 WSAIoctl(Socket s, u32 code, const void* input, u32 input_len, void* output, u32 output_len, u32* returned,
             void* overlapped, const void* completion);

// Datagram sends. Without an address they go to the connected peer, which
// `connect` vetted; so does a stream socket whatever `to` says.
i32 sendto(Socket s, const u8* buf, i32 len, i32 flags, const u8* to, i32 to_len);
i32 WSASendTo(Socket s, const void* buffers, u32 count, u32* sent, u32 flags, const u8* to, i32 to_len,
              void* overlapped, const void* completion);
i32 WSASendMsg(Socket s, const void* message, u32 flags, u32* sent, void* overlapped, const void* completion);

// All interfaces become loopback, the only one an unplugged console has;
// any other address is not ours (`WSAEADDRNOTAVAIL`).
i32 bind(Socket s, const u8* name, i32 len);

// Forward lookups.
i32 getaddrinfo(const char* node, const char* service, const void* hints, void** result);
i32 GetAddrInfoW(const wchar_t* node, const wchar_t* service, const void* hints, void** result);
i32 GetAddrInfoExA(const char* name, const char* service, u32 name_space, const void* provider, const void* hints,
                   void** result, const void* timeout, void* overlapped, const void* completion, Handle* handle);
i32 GetAddrInfoExW(const wchar_t* name, const wchar_t* service, u32 name_space, const void* provider,
                   const void* hints, void** result, const void* timeout, void* overlapped, const void* completion,
                   Handle* handle);
void* gethostbyname(const char* name);
Handle WSAAsyncGetHostByName(Handle window, u32 message, const char* name, char* buf, i32 buf_len);
// Name-space queries (DNS, also network lists and Bluetooth) are refused as
// a console without a network answers them.
i32 WSALookupServiceBeginA(const void* restrictions, u32 flags, Handle* lookup);
// See WSALookupServiceBeginA.
i32 WSALookupServiceBeginW(const void* restrictions, u32 flags, Handle* lookup);

// Reverse lookups.
void* gethostbyaddr(const char* addr, i32 len, i32 kind);
Handle WSAAsyncGetHostByAddr(Handle window, u32 message, const char* addr, i32 len, i32 kind, char* buf, i32 buf_len);
i32 getnameinfo(const u8* sa, i32 sa_len, char* host_out, u32 host_len, char* serv, u32 serv_len, i32 flags);
i32 GetNameInfoW(const u8* sa, i32 sa_len, wchar_t* host_out, u32 host_len, wchar_t* serv, u32 serv_len, i32 flags);

// WinHTTP.
// The one door to a server: requests, uploads and WebSockets all hang off
// the handle this returns.
Handle WinHttpConnect(Handle session, const wchar_t* server, u16 port, u32 reserved);
// Sessions never use a proxy: only loopback is reachable, and a proxy
// (named, or found by auto-detection) would carry it off the machine.
Handle WinHttpOpen(const wchar_t* agent, u32 access, const wchar_t* proxy, const wchar_t* bypass, u32 flags);
// See WinHttpOpen: a proxy set later is accepted and not used.
i32 WinHttpSetOption(Handle handle, u32 option, const void* buffer, u32 len);
i32 WinHttpDetectAutoProxyConfigUrl(u32 flags, wchar_t** url);
i32 WinHttpGetProxyForUrl(Handle session, const wchar_t* url, const void* options, void* info);
u32 WinHttpGetProxyForUrlEx(Handle resolver, const wchar_t* url, const void* options, usize context);
u32 WinHttpGetProxyForUrlEx2(Handle resolver, const wchar_t* url, const void* options, u32 selection_len,
                             const u8* selection, usize context);
u32 WinHttpGetProxySettingsEx(Handle resolver, i32 kind, const void* params, usize context);

[[nodiscard]] HleModule module();

}  // namespace larp::hle::net
