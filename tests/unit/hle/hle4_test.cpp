// Unit tests for the fourth batch of the runtime: net, dsp, audio.
//
// What is tested is what the Rust modules hold:
// * net: reading and showing addresses and names, and the decisions made on
//   them (loopback or not, lookups, bind narrowing). net.rs maps no socket
//   options, so there is nothing of that kind to test. No test calls into
//   Winsock or WinHTTP.
// * dsp: the partitioned convolution against a direct transform written
//   from the Rust formulas (the module has no filter or resampler), the
//   stream description rules, and the command/status protocol.
// * audio: the device address ranges, context bit fields, the heap exports,
//   the coprocessor's message queue, XMA packet headers through
//   larp/formats/xma.h, and an XMA context whose input is empty (the
//   decoder thread reports the end of input). audio.rs has no mixing
//   helpers; its only sample conversion is the decoder's 16-bit output.
//   Nothing needs an audio device.
// Nothing is written to disk.
#include <chrono>
#include <cmath>
#include <complex>
#include <cstring>
#include <numbers>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "larp/formats/xma.h"
#include "larp/hle/modules/audio.h"
#include "larp/hle/modules/dsp.h"
#include "larp/hle/modules/net.h"
#include "larp/hle/modules/xasync.h"

using namespace larp;
namespace net = larp::hle::net;
namespace dsp = larp::hle::dsp;
namespace audio = larp::hle::audio;
using larp::hle::xasync::kInvalidArg;
using larp::hle::xgameruntime::kOk;

// net.

TEST(net_parse_ipv4) {
  using net::detail::parse_ip;
  const auto a = parse_ip("127.0.0.1");
  REQUIRE(a.has_value());
  CHECK(!a->v6);
  CHECK(*a == net::detail::ipv4(127, 0, 0, 1));
  CHECK(parse_ip("0.0.0.0").has_value());
  CHECK(parse_ip("255.255.255.255").has_value());
  // As Rust's parser: four parts, decimal, no leading zeros.
  CHECK(!parse_ip("127.1").has_value());
  CHECK(!parse_ip("01.2.3.4").has_value());
  CHECK(!parse_ip("256.1.1.1").has_value());
  CHECK(!parse_ip("1.2.3.4.5").has_value());
  CHECK(!parse_ip("1.2.3.4:").has_value());
  CHECK(!parse_ip("0x7f.0.0.1").has_value());
  CHECK(!parse_ip("1.2.3.").has_value());
  CHECK(!parse_ip(" 1.2.3.4").has_value());
  CHECK(!parse_ip("").has_value());
}

TEST(net_parse_ipv6) {
  using net::detail::parse_ip;
  const auto one = parse_ip("::1");
  REQUIRE(one.has_value());
  CHECK(one->v6);
  CHECK(one->bytes[15] == 1);
  CHECK(*parse_ip("0:0:0:0:0:0:0:1") == *one);
  CHECK(parse_ip("::").has_value());
  CHECK(parse_ip("1::").has_value());
  const auto mid = parse_ip("1::2:3");
  REQUIRE(mid.has_value());
  CHECK(mid->bytes[1] == 1);
  CHECK(mid->bytes[13] == 2);
  CHECK(mid->bytes[15] == 3);
  const auto tail = parse_ip("1:2:3:4:5:6:1.2.3.4");
  REQUIRE(tail.has_value());
  CHECK(tail->bytes[12] == 1);
  CHECK(tail->bytes[15] == 4);
  const auto mapped = parse_ip("::FFFF:127.0.0.1");
  REQUIRE(mapped.has_value());
  CHECK(mapped->bytes[10] == 0xff);
  CHECK(mapped->bytes[12] == 127);
  CHECK(!parse_ip(":::").has_value());
  CHECK(!parse_ip("1:2:3:4:5:6:7:8:9").has_value());
  CHECK(!parse_ip("1:2:3:4:5:6:7").has_value());
  CHECK(!parse_ip("12345::").has_value());
  CHECK(!parse_ip("::1%1").has_value());
  CHECK(!parse_ip("[::1]").has_value());
  CHECK(!parse_ip("1.2.3.4::").has_value());
  CHECK(!parse_ip("1::2::3").has_value());
  CHECK(!parse_ip("1:2:3:4:5:6:7::8").has_value());
}

TEST(net_show_addresses) {
  using net::detail::parse_ip;
  using net::detail::to_string;
  CHECK(to_string(*parse_ip("10.20.30.40")) == "10.20.30.40");
  CHECK(to_string(*parse_ip("::")) == "::");
  CHECK(to_string(*parse_ip("0:0:0:0:0:0:0:1")) == "::1");
  CHECK(to_string(*parse_ip("2001:0DB8:0:0:0:0:0:1")) == "2001:db8::1");
  // The first longest run of zeros is compressed; a single zero is not.
  CHECK(to_string(*parse_ip("1:0:0:2:0:0:0:3")) == "1:0:0:2::3");
  CHECK(to_string(*parse_ip("1:0:0:2:3:0:0:4")) == "1::2:3:0:0:4");
  CHECK(to_string(*parse_ip("1:0:2:3:4:5:6:7")) == "1:0:2:3:4:5:6:7");
  CHECK(to_string(*parse_ip("::ffff:1.2.3.4")) == "::ffff:1.2.3.4");
  CHECK(to_string(net::detail::SocketAddr{*parse_ip("127.0.0.1"), 8080}) == "127.0.0.1:8080");
  CHECK(to_string(net::detail::SocketAddr{*parse_ip("::1"), 80}) == "[::1]:80");
}

TEST(net_sockaddr) {
  using net::detail::socket_addr;
  u8 v4[16] = {};
  v4[0] = 2;  // AF_INET, little endian
  v4[2] = 0x1F;
  v4[3] = 0x90;  // port 8080, network order
  v4[4] = 127;
  v4[7] = 1;
  const auto a = socket_addr(v4, 16);
  REQUIRE(a.has_value());
  CHECK(a->port == 8080);
  CHECK(a->ip == net::detail::ipv4(127, 0, 0, 1));
  CHECK(!socket_addr(v4, 15).has_value());
  CHECK(!socket_addr(v4, -1).has_value());
  CHECK(!socket_addr(nullptr, 16).has_value());

  u8 v6[28] = {};
  v6[0] = 23;  // AF_INET6
  v6[3] = 80;
  v6[23] = 1;
  const auto b = socket_addr(v6, 28);
  REQUIRE(b.has_value());
  CHECK(b->ip.v6);
  CHECK(b->port == 80);
  CHECK(net::detail::loopback(b->ip));
  CHECK(!socket_addr(v6, 27).has_value());

  u8 other[32] = {};
  other[0] = 1;  // AF_UNIX
  CHECK(!socket_addr(other, 32).has_value());
}

TEST(net_raw_ip) {
  using net::detail::raw_ip;
  const char v4[4] = {127, 0, 0, 2};
  const auto a = raw_ip(v4, 4, 2);
  REQUIRE(a.has_value());
  CHECK(net::detail::loopback(*a));
  CHECK(!raw_ip(v4, 3, 2).has_value());
  CHECK(!raw_ip(v4, 4, 23).has_value());
  CHECK(!raw_ip(v4, 4, -1).has_value());
  CHECK(!raw_ip(v4, 4, 0x10002).has_value());
  CHECK(!raw_ip(nullptr, 4, 2).has_value());
  char v6[16] = {};
  v6[15] = 1;
  const auto b = raw_ip(v6, 16, 23);
  REQUIRE(b.has_value());
  CHECK(b->v6);
  CHECK(net::detail::loopback(*b));
}

TEST(net_loopback_and_names) {
  using namespace net::detail;
  CHECK(loopback(*parse_ip("127.0.0.1")));
  CHECK(loopback(*parse_ip("127.255.0.9")));
  CHECK(loopback(*parse_ip("::1")));
  CHECK(loopback(*parse_ip("::ffff:127.0.0.1")));
  CHECK(!loopback(*parse_ip("::ffff:10.0.0.1")));
  CHECK(!loopback(*parse_ip("128.0.0.1")));
  CHECK(!loopback(*parse_ip("::2")));
  CHECK(!loopback(*parse_ip("0.0.0.0")));
  CHECK(unspecified(*parse_ip("0.0.0.0")));
  CHECK(unspecified(*parse_ip("::")));
  CHECK(!unspecified(*parse_ip("::ffff:0.0.0.0")));

  CHECK(loopback_name("localhost"));
  CHECK(loopback_name("LocalHost"));
  CHECK(loopback_name("127.9.9.9"));
  CHECK(loopback_name("[::1]"));
  CHECK(loopback_name("[[::1]]"));
  CHECK(!loopback_name("localhost."));
  CHECK(!loopback_name("example.com"));
  CHECK(!loopback_name("8.8.8.8"));
  CHECK(!loopback_name("127.1"));
  CHECK(!loopback_name(""));

  CHECK(lookup_allowed(""));
  CHECK(lookup_allowed("LOCALHOST"));
  CHECK(lookup_allowed("8.8.8.8"));
  CHECK(lookup_allowed("2001:db8::1"));
  CHECK(!lookup_allowed("example.com"));
  CHECK(!lookup_allowed("[::1]"));

  CHECK(connect_name_error("localhost") == 0);
  CHECK(connect_name_error("127.0.0.1") == 0);
  CHECK(connect_name_error("8.8.8.8") == net::kNetUnreach);
  CHECK(connect_name_error("example.com") == net::kHostNotFound);
}

TEST(net_bind_narrowing) {
  using net::detail::Bind;
  using net::detail::bind_target;
  std::vector<u8> local;
  u8 any4[16] = {};
  any4[0] = 2;
  any4[3] = 80;
  CHECK(bind_target(any4, 16, local) == Bind::Narrow);
  REQUIRE(local.size() == 16);
  CHECK(local[0] == 2 && local[3] == 80);
  CHECK(local[4] == 127 && local[5] == 0 && local[6] == 0 && local[7] == 1);

  u8 any6[28] = {};
  any6[0] = 23;
  CHECK(bind_target(any6, 28, local) == Bind::Narrow);
  REQUIRE(local.size() == 28);
  CHECK(local[23] == 1);
  CHECK(local[22] == 0);

  u8 lo[16] = {};
  lo[0] = 2;
  lo[4] = 127;
  lo[7] = 1;
  CHECK(bind_target(lo, 16, local) == Bind::Pass);

  u8 lan[16] = {};
  lan[0] = 2;
  lan[4] = 10;
  lan[7] = 1;
  CHECK(bind_target(lan, 16, local) == Bind::Block);
  CHECK(bind_target(nullptr, 16, local) == Bind::Block);
  CHECK(bind_target(any4, 8, local) == Bind::Block);
}

TEST(net_utf8) {
  using net::detail::utf8_lossy;
  CHECK(utf8_lossy(L"localhost") == "localhost");
  CHECK(utf8_lossy(L"\x00E9") == "\xC3\xA9");
  CHECK(utf8_lossy(L"\x20AC") == "\xE2\x82\xAC");
  const wchar_t pair[] = {static_cast<wchar_t>(0xD83D), static_cast<wchar_t>(0xDE00), 0};
  CHECK(utf8_lossy(pair) == "\xF0\x9F\x98\x80");
  const wchar_t lone[] = {static_cast<wchar_t>(0xD83D), L'a', 0};
  CHECK(utf8_lossy(lone) == "\xEF\xBF\xBD" "a");
}

TEST(net_module_table) {
  const auto m = net::module();
  CHECK(m.name == "net");
  CHECK(m.serves("ws2_32.dll"));
  CHECK(m.serves("winhttp.dll"));
  CHECK(m.exports.size() == 38);
  uptr by_name = 0;
  uptr by_ordinal = 0;
  for (const auto& e : m.exports) {
    if (e.name == "connect") by_name = e.address;
    if (e.name == "#4") by_ordinal = e.address;
  }
  CHECK(by_name != 0);
  CHECK(by_name == by_ordinal);
}

// dsp.

namespace {

constexpr usize kBlock = dsp::conv::kBlock;
constexpr usize kN = 2 * kBlock;

struct Lcg {
  u32 state;
  float next() {
    state = state * 1664525u + 1013904223u;
    return static_cast<float>(static_cast<i32>(state >> 8) - (1 << 23)) / static_cast<float>(1 << 23);
  }
};

using Cd = std::complex<double>;

// e^(sign * 2 pi i k / N), k taken modulo N.
struct Roots {
  std::vector<Cd> w;
  Roots() : w(kN) {
    for (usize k = 0; k < kN; ++k) {
      const double a = 2.0 * std::numbers::pi * static_cast<double>(k) / static_cast<double>(kN);
      w[k] = Cd(std::cos(a), std::sin(a));
    }
  }
  Cd forward(usize k) const { return std::conj(w[k % kN]); }
  Cd inverse(usize k) const { return w[k % kN]; }
};

// Bins 0..1024 of the block zero-padded to 2048 samples.
std::vector<Cd> spectrum(const Roots& roots, const std::vector<float>& x) {
  std::vector<Cd> out(kBlock);
  for (usize b = 0; b < kBlock; ++b) {
    Cd sum = 0.0;
    for (usize n = 0; n < kBlock; ++n) sum += static_cast<double>(x[n]) * roots.forward(b * n);
    out[b] = sum;
  }
  return out;
}

// The Rust's output for an accumulated half spectrum: mirrored (bin 1024
// zero), inverse transformed, the second half scaled by 2/N and the gain
// ramp.
std::vector<double> reference_output(const Roots& roots, const std::vector<Cd>& acc, double g0, double g1) {
  std::vector<Cd> full(kN, Cd(0.0, 0.0));
  for (usize b = 0; b < kBlock; ++b) full[b] = acc[b];
  for (usize b = 1; b < kBlock; ++b) full[kN - b] = std::conj(acc[b]);
  std::vector<double> out(kBlock);
  for (usize i = 0; i < kBlock; ++i) {
    Cd sum = 0.0;
    for (usize b = 0; b < kN; ++b) sum += full[b] * roots.inverse(b * (kBlock + i));
    const double g = g0 + (g1 - g0) * static_cast<double>(i) / static_cast<double>(kBlock);
    out[i] = sum.real() * (2.0 / static_cast<double>(kN)) * g;
  }
  return out;
}

Cd bin(const std::vector<float>& partitioned, usize partition, usize b) {
  return Cd(partitioned[partition * kN + 2 * b], partitioned[partition * kN + 2 * b + 1]);
}

double max_error(const std::vector<float>& got, const std::vector<double>& want) {
  double worst = 0.0;
  for (usize i = 0; i < want.size(); ++i) worst = std::max(worst, std::abs(static_cast<double>(got[i]) - want[i]));
  return worst;
}

}  // namespace

TEST(dsp_convolver_partitions) {
  std::vector<float> ir(2 * kN, 0.25f);
  CHECK(!dsp::conv::Convolver::create(std::span<const float>(ir.data(), kN - 1)).has_value());
  CHECK(!dsp::conv::Convolver::create({}).has_value());
  const auto two = dsp::conv::Convolver::create(ir);
  REQUIRE(two.has_value());
  CHECK(two->partitions() == 2);
  // A trailing partition that starts with the marker word is not response.
  const u32 marker = 0xFFFFACE1u;
  std::memcpy(&ir[kN], &marker, sizeof marker);
  const auto one = dsp::conv::Convolver::create(ir);
  REQUIRE(one.has_value());
  CHECK(one->partitions() == 1);
  // Only the last whole partition is looked at, and a marker alone is nothing.
  CHECK(!dsp::conv::Convolver::create(std::span<const float>(ir.data() + kN, kN)).has_value());
  const auto ragged = dsp::conv::Convolver::create(std::span<const float>(ir.data(), kN + 100));
  REQUIRE(ragged.has_value());
  CHECK(ragged->partitions() == 1);
}

TEST(dsp_convolver_delay_response) {
  // A response of (-1)^b in every bin delays the padded block by 1024
  // samples, so the newest half is the input, times the 2/N scale's factor
  // of two. The input has no energy in the dropped bin 1024.
  std::vector<float> ir(kN, 0.0f);
  for (usize b = 0; b < kBlock; ++b) ir[2 * b] = (b % 2 == 0) ? 1.0f : -1.0f;
  auto c = dsp::conv::Convolver::create(ir);
  REQUIRE(c.has_value());
  std::vector<float> in(kBlock, 0.0f);
  in[5] = 1.0f;
  in[6] = 1.0f;
  in[700] = -0.5f;
  in[701] = -0.5f;
  std::vector<float> out(kBlock, 9.0f);
  c->process(std::span<const float, kBlock>(in.data(), kBlock), {1.0f, 1.0f}, out);
  double worst = 0.0;
  for (usize i = 0; i < kBlock; ++i) worst = std::max(worst, std::abs(static_cast<double>(out[i]) - 2.0 * in[i]));
  CHECK(worst < 1e-3);
  // One partition: the next block does not hear the previous one. The gain
  // ramps from 0 to 1 across the block.
  std::vector<float> in2(kBlock, 0.0f);
  in2[512] = 1.0f;
  in2[513] = 1.0f;
  c->process(std::span<const float, kBlock>(in2.data(), kBlock), {0.0f, 1.0f}, out);
  CHECK(std::abs(out[512] - 2.0f * 512.0f / 1024.0f) < 1e-3f);
  CHECK(std::abs(out[513] - 2.0f * 513.0f / 1024.0f) < 1e-3f);
  CHECK(std::abs(out[5]) < 1e-3f);
  CHECK(std::abs(out[700]) < 1e-3f);
}

TEST(dsp_convolver_matches_direct_transform) {
  const Roots roots;
  Lcg rng{12345};
  std::vector<float> ir(2 * kN);
  for (float& v : ir) v = rng.next();
  std::vector<float> x0(kBlock);
  std::vector<float> x1(kBlock);
  for (float& v : x0) v = rng.next();
  for (float& v : x1) v = rng.next();

  auto c = dsp::conv::Convolver::create(ir);
  REQUIRE(c.has_value());
  REQUIRE(c->partitions() == 2);
  std::vector<float> out0(kBlock);
  std::vector<float> out1(kBlock);
  c->process(std::span<const float, kBlock>(x0.data(), kBlock), {1.0f, 1.0f}, out0);
  c->process(std::span<const float, kBlock>(x1.data(), kBlock), {0.5f, 1.5f}, out1);

  const auto s0 = spectrum(roots, x0);
  const auto s1 = spectrum(roots, x1);
  // Block 0: only the newest spectrum is in the ring.
  std::vector<Cd> acc(kBlock);
  for (usize b = 0; b < kBlock; ++b) acc[b] = s0[b] * bin(ir, 0, b);
  CHECK(max_error(out0, reference_output(roots, acc, 1.0, 1.0)) < 5e-3);
  // Block 1: partition 0 meets the newest block, partition 1 the one before.
  for (usize b = 0; b < kBlock; ++b) acc[b] = s1[b] * bin(ir, 0, b) + s0[b] * bin(ir, 1, b);
  CHECK(max_error(out1, reference_output(roots, acc, 0.5, 1.5)) < 5e-3);
  // Not silence.
  double energy = 0.0;
  for (const float v : out1) energy += static_cast<double>(v) * v;
  CHECK(energy > 1.0);
}

TEST(dsp_stream_descriptions) {
  using dsp::detail::valid;
  dsp::StreamDesc d{};
  d.kind = dsp::kConvolution;
  d.frames = 0x400;
  d.channels = 1;
  CHECK(valid(d));
  d.frames = 0x200;
  CHECK(valid(d));
  d.frames = 0x800;
  CHECK(!valid(d));
  d.frames = 0x400;
  d.channels = 2;
  CHECK(valid(d));
  d.channels = 3;
  CHECK(!valid(d));
  d.channels = 1;
  d.options = dsp::kNotForConvolution;
  CHECK(!valid(d));
  d.options = 2;  // needs stereo
  CHECK(!valid(d));
  d.channels = 2;
  CHECK(valid(d));
  // Other transforms: mono, three block sizes.
  dsp::StreamDesc o{};
  o.kind = 2;
  o.frames = 0x800;
  o.channels = 1;
  CHECK(valid(o));
  o.options = dsp::kNotForConvolution;
  CHECK(valid(o));
  o.options = 8;
  CHECK(!valid(o));
  o.options = 0;
  o.channels = 2;
  CHECK(!valid(o));
  o.channels = 1;
  o.frames = 0x100;
  CHECK(!valid(o));
}

TEST(dsp_commands_and_status) {
  int memory = 0;
  dsp::Dsp* connection = nullptr;
  CHECK(dsp::XDspConnectWithMaximumStreamLimit(nullptr, 0x10000, 1, 2, 1, &connection) == kInvalidArg);
  CHECK(dsp::XDspConnectWithMaximumStreamLimit(&memory, 0xFFFF, 1, 2, 1, &connection) == kInvalidArg);
  CHECK(dsp::XDspConnectWithMaximumStreamLimit(&memory, 0x10000, 0x81, 2, 1, &connection) == kInvalidArg);
  CHECK(dsp::XDspConnectWithMaximumStreamLimit(&memory, 0x10000, 1, 0x101, 1, &connection) == kInvalidArg);
  CHECK(dsp::XDspConnectWithMaximumStreamLimit(&memory, 0x10000, 1, 2, 3, &connection) == kInvalidArg);
  CHECK(dsp::XDspConnectWithMaximumStreamLimit(&memory, 0x10000, 1, 2, 1, nullptr) == dsp::kPointer);
  REQUIRE(dsp::XDspConnectWithMaximumStreamLimit(&memory, 0x10000, 1, 2, 1, &connection) == kOk);
  REQUIRE(connection != nullptr);

  // A stream that is not computed: its output is silence.
  dsp::StreamDesc other{};
  other.kind = 2;
  other.frames = 0x800;
  other.channels = 1;
  const dsp::Status* status = nullptr;
  dsp::Stream* silent = nullptr;
  CHECK(dsp::XDspActivate(connection, &other, nullptr, &silent) == dsp::kPointer);
  CHECK(dsp::XDspActivate(nullptr, &other, &status, &silent) == kInvalidArg);
  REQUIRE(dsp::XDspActivate(connection, &other, &status, &silent) == kOk);
  REQUIRE(status != nullptr);
  CHECK(status->submitted == 0 && status->completed == 0 && status->result == kOk);
  std::vector<float> in(0x800, 1.0f);
  std::vector<float> out(0x800, 1.0f);
  dsp::Command command{};
  command.gains[0] = 1.0f;
  command.gains[1] = 1.0f;
  command.input = in.data();
  command.output = out.data();
  u32 ticket = 0;
  CHECK(dsp::XDspSubmitCommand(nullptr, &command, &ticket) == kInvalidArg);
  CHECK(dsp::XDspSubmitCommand(silent, nullptr, &ticket) == kInvalidArg);
  REQUIRE(dsp::XDspSubmitCommand(silent, &command, &ticket) == kOk);
  CHECK(ticket == 1);
  CHECK(status->submitted == 1 && status->completed == 1 && status->result == kOk);
  bool zeros = true;
  for (const float v : out) zeros = zeros && v == 0.0f;
  CHECK(zeros);
  CHECK(dsp::XDspSubmitCommand(silent, &command, nullptr) == kOk);
  CHECK(status->completed == 2);

  // A mono 1024-frame convolution is computed, exactly as the convolver does.
  Lcg rng{777};
  std::vector<float> ir(kN);
  for (float& v : ir) v = rng.next();
  std::vector<float> x(kBlock);
  for (float& v : x) v = rng.next();
  dsp::StreamDesc reverb{};
  reverb.kind = dsp::kConvolution;
  reverb.frames = 0x400;
  reverb.channels = 1;
  reverb.ir_floats = static_cast<u32>(ir.size());
  reverb.ir = ir.data();
  const dsp::Status* reverb_status = nullptr;
  dsp::Stream* wet = nullptr;
  REQUIRE(dsp::XDspActivate(connection, &reverb, &reverb_status, &wet) == kOk);
  std::vector<float> wet_out(kBlock, 0.0f);
  command.gains[0] = 0.25f;
  command.gains[1] = 0.75f;
  command.input = x.data();
  command.output = wet_out.data();
  REQUIRE(dsp::XDspSubmitCommand(wet, &command, &ticket) == kOk);
  CHECK(ticket == 1);
  CHECK(reverb_status->completed == 1);
  auto direct = dsp::conv::Convolver::create(ir);
  REQUIRE(direct.has_value());
  std::vector<float> want(kBlock, 0.0f);
  direct->process(std::span<const float, kBlock>(x.data(), kBlock), {0.25f, 0.75f}, want);
  CHECK(std::memcmp(wet_out.data(), want.data(), kBlock * sizeof(float)) == 0);

  // The connection's stream limit (2) is reached.
  const dsp::Status* third_status = nullptr;
  dsp::Stream* third = nullptr;
  CHECK(dsp::XDspActivate(connection, &other, &third_status, &third) == dsp::kOutOfMemory);
  CHECK(dsp::XDspDeactivate(nullptr) == kInvalidArg);
  CHECK(dsp::XDspDeactivate(silent) == kOk);
  REQUIRE(dsp::XDspActivate(connection, &other, &third_status, &third) == kOk);
  CHECK(dsp::XDspDeactivate(third) == kOk);
  CHECK(dsp::XDspDeactivate(wet) == kOk);
  CHECK(dsp::XDspDisconnect(nullptr) == kInvalidArg);
  CHECK(dsp::XDspDisconnect(connection) == kOk);
}

// audio.

TEST(audio_device_address_ranges) {
  audio::detail::ApuRanges r;
  const auto a = r.take(0x100, 0x100);
  REQUIRE(a.has_value());
  CHECK(*a == audio::kApuBase);
  CHECK(r.created);
  const auto b = r.take(0x10, 4);
  REQUIRE(b.has_value());
  CHECK(*b == 0x10100);
  // Alignment leaves a gap, which stays free.
  const auto c = r.take(1, 0x1000);
  REQUIRE(c.has_value());
  CHECK(*c == 0x11000);
  CHECK(r.free.size() == 2);
  CHECK(r.free.count(0x10110) == 1 && r.free[0x10110] == 0x11000);
  // First fit: a small block goes into the gap.
  const auto d = r.take(8, 8);
  REQUIRE(d.has_value());
  CHECK(*d == 0x10110);
  r.give_back(0x10110, 0x10118);
  CHECK(r.free.size() == 2);
  CHECK(r.free[0x10110] == 0x11000);
  // Freed ranges merge with both neighbours.
  r.give_back(0x10000, 0x10100);
  CHECK(r.free.size() == 3);
  r.give_back(0x10100, 0x10110);
  CHECK(r.free.size() == 2);
  CHECK(r.free.count(0x10000) == 1 && r.free[0x10000] == 0x11000);
  r.give_back(0x11000, 0x11001);
  CHECK(r.free.size() == 1);
  CHECK(r.free[0x10000] == 0xFFFFFFFFu);
  // No range can hold it; an emptied heap is not refilled.
  CHECK(!r.take(0xFFFFFFFFu, 4).has_value());
  CHECK(!r.take(4, 0).has_value());
  audio::detail::ApuRanges used;
  used.created = true;
  CHECK(!used.take(4, 4).has_value());
}

TEST(audio_context_fields) {
  u32 words[16] = {};
  const audio::detail::Context c(words);
  c.set_field(0, 22, 5, 17);
  c.set_field(0, 27, 5, 31);
  c.set_field(0, 12, 8, 255);
  CHECK(words[0] == ((17u << 22) | (31u << 27) | (255u << 12)));
  CHECK(c.field(0, 22, 5) == 17);
  CHECK(c.field(0, 27, 5) == 31);
  CHECK(c.field(0, 0, 12) == 0);
  // A value wider than the field is cut to it and leaves the neighbours.
  c.set_field(0, 22, 5, 0x3F);
  CHECK(c.field(0, 22, 5) == 31);
  CHECK(c.field(0, 27, 5) == 31);
  CHECK(c.field(0, 20, 2) == 0);
  c.set_field(0, 27, 5, 0);
  CHECK(c.field(0, 22, 5) == 31);
  CHECK(c.channels() == 1);
  c.set_field(1, 29, 1, 1);
  CHECK(c.channels() == 2);
  c.set(2, 0xFFFFFFFFu);
  c.set_field(2, 26, 6, 0);
  CHECK(c.get(2) == 0x03FFFFFFu);
  c.set_field(2, 0, 26, 12345);
  CHECK(c.field(2, 0, 26) == 12345);
}

TEST(audio_heap_exports) {
  void* p = nullptr;
  u32 apu = 0;
  CHECK(audio::ApuAlloc(nullptr, &apu, 16, 16, 0) == kInvalidArg);
  CHECK(audio::ApuAlloc(&p, &apu, 0, 16, 0) == kInvalidArg);
  CHECK(audio::ApuAlloc(&p, &apu, 16, 2, 0) == kInvalidArg);
  CHECK(audio::ApuAlloc(&p, &apu, 16, 24, 0) == kInvalidArg);
  REQUIRE(audio::ApuAlloc(&p, &apu, 100, 64, 0) == kOk);
  REQUIRE(p != nullptr);
  CHECK(apu >= audio::kApuBase);
  CHECK(apu % 64 == 0);
  u8* bytes = static_cast<u8*>(p);
  bool zeroed = true;
  for (usize i = 0; i < 100; ++i) zeroed = zeroed && bytes[i] == 0;
  CHECK(zeroed);
  CHECK(audio::ApuMapVirtualAddress(p) == apu);
  CHECK(audio::ApuMapVirtualAddress(bytes + 99) == apu + 99);
  CHECK(audio::ApuMapVirtualAddress(bytes + 100) == 0);
  CHECK(audio::ApuMapApuAddress(apu) == p);
  CHECK(audio::ApuMapApuAddress(apu + 5) == bytes + 5);
  CHECK(audio::ApuMapApuAddress(apu + 100) == nullptr);
  CHECK(audio::ApuMapApuAddress(1) == nullptr);
  CHECK(audio::ApuIsVirtualAddressValid(p, 64));
  CHECK(audio::ApuIsVirtualAddressValid(p, 0));
  CHECK(!audio::ApuIsVirtualAddressValid(bytes + 1, 64));
  CHECK(audio::ApuIsVirtualAddressValid(bytes + 1, 0));
  u8 elsewhere = 0;
  CHECK(!audio::ApuIsVirtualAddressValid(&elsewhere, 0));
  // The heap exists once something was allocated from it.
  CHECK(audio::ApuCreateHeap(0, 0) == kInvalidArg);
  CHECK(audio::ApuCreateHeap(1, 1) == audio::kAlreadyAllocated);
  // The optional device address may be left out.
  void* q = nullptr;
  REQUIRE(audio::ApuAlloc(&q, nullptr, 8, 4, 0) == kOk);
  CHECK(audio::ApuMapVirtualAddress(q) != 0);
  audio::ApuFree(q);
  audio::ApuFree(p);
  CHECK(audio::ApuMapVirtualAddress(p) == 0);
  audio::ApuFree(&elsewhere);  // not ours: ignored
}

TEST(audio_coprocessor_messages) {
  CHECK(audio::AcpHalCreate(nullptr) == kInvalidArg);
  audio::Acp* acp = nullptr;
  REQUIRE(audio::AcpHalCreate(&acp) == kOk);
  REQUIRE(acp != nullptr);
  // As title code calls it: the object's first word is the method table.
  const audio::detail::AcpMethods* m = *reinterpret_cast<const audio::detail::AcpMethods* const*>(acp);
  CHECK(m->disconnect(acp) == audio::kFail);
  CHECK(m->connect(acp, 0, 4) == kInvalidArg);
  REQUIRE(m->connect(acp, 8, 2) == kOk);
  CHECK(m->message_count(acp) == 0);
  audio::Message message{};
  CHECK(!m->pop_message(acp, &message));

  // Nothing is registered yet: an acknowledged command posts nothing.
  CHECK(m->submit(acp, 40, 1, 0, nullptr, 0) == kOk);
  CHECK(m->message_count(acp) == 0);

  const u32 kinds = audio::detail::kFlowgraphCompleted | audio::detail::kCommandCompleted |
                    audio::detail::kDisconnected;
  CHECK(m->submit(acp, audio::detail::kRegisterMessages, 0, 0, &kinds, 0) == kOk);
  CHECK(m->message_count(acp) == 0);

  // A command with an id is acknowledged: command, id, frame.
  CHECK(m->submit(acp, 40, 7, 0, nullptr, 0) == kOk);
  // A flowgraph completes unprocessed.
  const u32 flowgraph[2] = {0, 0x55};
  CHECK(m->submit(acp, audio::detail::kLoadFlowgraph, 0, 0, flowgraph, 0) == kOk);
  CHECK(m->message_count(acp) == 2);
  // The queue (2) is full: this acknowledgement is dropped and counted.
  CHECK(m->submit(acp, 41, 8, 0, nullptr, 0) == kOk);
  CHECK(m->message_count(acp) == 2);

  REQUIRE(m->pop_message(acp, &message));
  CHECK(message.kind == audio::detail::kCommandCompleted);
  CHECK(message.dropped == 0);
  u32 command = 0;
  u64 id = 0;
  std::memcpy(&command, message.data, 4);
  std::memcpy(&id, message.data + 4, 8);
  CHECK(command == 40);
  CHECK(id == 7);
  REQUIRE(m->pop_message(acp, &message));
  CHECK(message.kind == audio::detail::kFlowgraphCompleted);
  std::memcpy(&command, message.data, 4);
  CHECK(command == 0x55);
  CHECK(m->pop_message(acp, nullptr) == false);

  // The next message that fits says one was lost; the notification word of
  // a command is set in title memory.
  void* word = nullptr;
  u32 word_apu = 0;
  REQUIRE(audio::ApuAlloc(&word, &word_apu, 4, 4, 0) == kOk);
  CHECK(m->submit(acp, 42, 9, 0, nullptr, word_apu) == kOk);
  u32 notified = 0;
  std::memcpy(&notified, word, 4);
  CHECK(notified == 1);
  audio::ApuFree(word);
  REQUIRE(m->pop_message(acp, &message));
  CHECK(message.kind == audio::detail::kCommandCompleted);
  CHECK(message.dropped == 1);

  // Unregistered kinds are no longer posted.
  const u32 completed = audio::detail::kCommandCompleted;
  CHECK(m->submit(acp, audio::detail::kUnregisterMessages, 0, 0, &completed, 0) == kOk);
  CHECK(m->submit(acp, 43, 10, 0, nullptr, 0) == kOk);
  CHECK(m->message_count(acp) == 0);

  CHECK(m->disconnect(acp) == kOk);
  REQUIRE(m->pop_message(acp, &message));
  CHECK(message.kind == audio::detail::kDisconnected);
  CHECK(m->disconnect(acp) == audio::kFail);
  m->release(acp);
}

TEST(audio_xma_packet_header) {
  // 32 bits, MSB first: frames (6), first frame bit (15), metadata (3),
  // packets to skip (8).
  std::vector<u8> data(xma::kPacketBytes, 0);
  const u32 header = (3u << 26) | (0x1234u << 11) | (5u << 8) | 9u;
  data[0] = static_cast<u8>(header >> 24);
  data[1] = static_cast<u8>(header >> 16);
  data[2] = static_cast<u8>(header >> 8);
  data[3] = static_cast<u8>(header);
  const auto p = xma::packet(data, 0);
  REQUIRE(p.has_value());
  CHECK(p->frames == 3);
  CHECK(p->first_frame_bit == 0x1234);
  CHECK(p->skip == 9);
  // No second packet in the buffer, and none in an empty one.
  CHECK(!xma::packet(data, 1).has_value());
  CHECK(!xma::packet({}, 0).has_value());
}

TEST(audio_xma_context_without_input) {
  CHECK(audio::AcpHalAllocateShapeContexts(nullptr) == kInvalidArg);
  audio::ShapeContexts shape{};
  shape.counts[0] = 1;
  shape.counts[4] = 2;
  REQUIRE(audio::AcpHalAllocateShapeContexts(&shape) == kOk);
  CHECK(shape.arrays[0] != nullptr && shape.apu[0] != 0);
  CHECK(shape.arrays[1] == nullptr && shape.apu[1] == 0);
  REQUIRE(shape.arrays[4] != nullptr);
  CHECK(audio::ApuMapVirtualAddress(shape.arrays[4]) == shape.apu[4]);
  audio::ShapeContexts again{};
  CHECK(audio::AcpHalAllocateShapeContexts(&again) == audio::kFail);

  audio::Acp* acp = nullptr;
  REQUIRE(audio::AcpHalCreate(&acp) == kOk);
  const audio::detail::AcpMethods* m = *reinterpret_cast<const audio::detail::AcpMethods* const*>(acp);
  REQUIRE(m->connect(acp, 8, 8) == kOk);

  // Context 1: a four-block output ring, writable, and no valid input.
  void* ring = nullptr;
  u32 ring_apu = 0;
  REQUIRE(audio::ApuAlloc(&ring, &ring_apu, 4 * 256, 256, 0) == kOk);
  const audio::detail::Context context(static_cast<u32*>(shape.arrays[4]) + 16);
  context.set(0, 4u << 22);
  context.set(1, 1u << 31);
  context.set(7, ring_apu);
  context.set(2, 0x3Fu << 26);  // stale error bits, cleared by enabling

  const u32 index = 1;
  REQUIRE(m->submit(acp, audio::detail::kEnableXma, 0, 0, &index, 0) == kOk);
  // The decoder thread finds the input used up: error, status "input
  // invalid", and no block written.
  bool ended = false;
  for (int i = 0; i < 1000 && !ended; ++i) {
    ended = context.field(2, 31, 1) == 1;
    if (!ended) std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  CHECK(ended);
  CHECK(context.field(2, 26, 5) == audio::detail::kInputInvalid);
  CHECK(context.field(0, 27, 5) == 0);
  CHECK(context.field(1, 31, 1) == 1);

  // The read command moves the title's read block round the ring.
  const u32 advance[2] = {1, 6};
  CHECK(m->submit(acp, audio::detail::kAdvanceXmaRead, 0, 0, advance, 0) == kOk);
  CHECK(context.field(9, 0, 5) == 2);
  CHECK(context.field(1, 31, 1) == 1);
  // An index outside the array is ignored.
  const u32 outside = 99;
  CHECK(m->submit(acp, audio::detail::kEnableXma, 0, 0, &outside, 0) == kOk);
  // The mask forms reach the same contexts.
  const u32 mask = 0b11;
  CHECK(m->submit(acp, audio::detail::kDisableXmas, 0, 0, &mask, 0) == kOk);
  CHECK(m->submit(acp, audio::detail::kDisableXma, 0, 0, &index, 0) == kOk);

  m->release(acp);
  CHECK(audio::AcpHalReleaseShapeContexts() == kOk);
  CHECK(audio::AcpHalReleaseShapeContexts() == audio::kFail);
  CHECK(audio::ApuMapVirtualAddress(shape.arrays[4]) == 0);
  audio::ApuFree(ring);
}

TEST(audio_module_table) {
  const auto m = audio::module();
  CHECK(m.name == "audio");
  CHECK(m.serves("acphal.dll"));
  CHECK(m.exports.size() == 9);
  const auto d = dsp::module();
  CHECK(d.name == "dsp");
  CHECK(d.serves("chad.dll"));
  CHECK(d.exports.size() == 5);
}
