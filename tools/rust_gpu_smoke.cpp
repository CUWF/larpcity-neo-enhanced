// rust_gpu_smoke [log file]: checks the Rust GPU bridge (design/HYBRID.md)
// end to end, with no title: the adapter is installed, the console device is
// made through the runtime's `D3D12XboxCreateDevice` (so through
// hle::d3d12x::GpuEntry, into the Rust `larp_gpu::device::create`), a method
// of the Rust device's table is called as a title calls it, and the
// runtime's hooks are called through hle::GpuHooks. The Rust layer's lines
// must be in the same log file as the C++ ones.
//
// The host D3D12 device is not made here: the layer makes it at the title's
// first submission, after steps a test program should not take (the
// driver's per-program profile).
//
// Exit code 0 when every check held; each failure is printed.
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "larp/core/log.h"
#include "larp/ffi/gpu_rust.h"
#include "larp/ffi/rust_gpu.h"
#include "larp/gpu/console.h"
#include "larp/hle/gpu_hooks.h"
#include "larp/hle/modules/d3d12x.h"

namespace {

int g_failed = 0;
void check(bool ok, const char* what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) ++g_failed;
}

// The console device's table starts with QueryInterface, as COM (the
// device is the process's one, so its count is left as it is).
using QueryInterface = larp::i32 (*)(void* self, const void* iid, void** out);

int g_reports = 0;
void report() { ++g_reports; }
bool g_slept = false;
void sleep_ms(larp::u32) { g_slept = true; }

}  // namespace

int main(int argc, char** argv) {
  using namespace larp;
  const std::filesystem::path file = argc > 1 ? argv[1] : "rust_gpu_smoke.log";
  std::error_code ec;
  std::filesystem::remove(file, ec);
  LogOptions options;
  options.file = file;
  log_init(options);

  gpu::console::set(gpu::console::Console::SeriesS);
  // Registered before the layer comes: handed over at install.
  hle::on_report(&report);
  const char* name = ffi::rust_gpu::install();
  LARP_LOG(Info, "rust_gpu_smoke", "gpu layer installed", log_arg("layer", std::string_view(name)));
  check(larp_rs_console_series_s(), "the Rust layer has the console model the C++ side set");
  check(hle::d3d12x::gpu_entry().create_device != nullptr, "GpuEntry is filled");
  check(hle::gpu_hooks().kernel_wrote != nullptr, "GpuHooks is filled");

  // Device creation as the title does it: interface version 2.4, ID3D12Device.
  const u32 parameters[16] = {0x0002'0004};
  void* device = nullptr;
  const i32 made = hle::d3d12x::D3D12XboxCreateDevice(nullptr, parameters, hle::d3d12x::IID_ID3D12Device, &device);
  check(made == 0 && device != nullptr, "D3D12XboxCreateDevice gives the Rust device");
  if (device) {
    // The object header starts with its table (gpu/object.h); slot 0 answers
    // the device for its own id.
    void** table = *static_cast<void***>(device);
    void* again = nullptr;
    const i32 asked = reinterpret_cast<QueryInterface>(table[0])(device, hle::d3d12x::IID_ID3D12Device, &again);
    check(asked == 0 && again == device, "the Rust device's QueryInterface answers through its table");
    const u8 unknown[16] = {0xde, 0xad};
    void* none = nullptr;
    check(reinterpret_cast<QueryInterface>(table[0])(device, unknown, &none) != 0 && none == nullptr,
          "an unknown interface is refused");
  }
  // D3D12ConfigureVirtualMemoryX: flags, page table pages, preserved bytes in; the range out.
  struct {
    u32 flags, page_table_pages, preserved_bytes, pad;
    u64 lowest, highest;
  } memory{};
  check(hle::d3d12x::D3D12ConfigureVirtualMemoryX(&memory) == 0 && memory.highest > memory.lowest,
        "D3D12ConfigureVirtualMemoryX answers a range");

  // The runtime's calls, through the hook table into the Rust.
  static u8 block[4096];
  hle::kernel_write_begins(reinterpret_cast<uptr>(block), sizeof block);
  hle::kernel_wrote(reinterpret_cast<uptr>(block), sizeof block);
  { hle::TitleMemoryReading reading(reinterpret_cast<uptr>(block), sizeof block); }
  hle::title_sleep(0x1234, 1, &sleep_ms);
  check(g_slept, "title_sleep comes back through the Rust to the runtime's sleep");
  check(hle::frame_current() == 0, "frame_current is 0 before any frame");
  check(!hle::holding_input(), "holding_input is false with no pipeline being made");
  check(hle::mips_destination(reinterpret_cast<uptr>(block), 16).kind == hle::MipDestination::Kind::Title,
        "a read into plain memory lands in title memory");
  char status[256] = {};
  const usize n = larp_rs_status(3, reinterpret_cast<uint8_t*>(status), sizeof status - 1);
  check(n != 0, "a settings status line comes back as text");
  LARP_LOG(Info, "rust_gpu_smoke", "sharpening status from the Rust layer", log_arg("status", std::string_view(status)));

  log_flush();
  log_shutdown();
  // Both sides' lines are in the one file.
  std::ifstream in(file, std::ios::binary);
  std::stringstream text;
  text << in.rdbuf();
  const std::string log = text.str();
  check(log.find("rust gpu: larp-gpu linked behind the C ABI") != std::string::npos, "the log has the Rust hello line");
  check(log.find("device: D3D12.X device made") != std::string::npos, "the log has the Rust device line");
  check(log.find("gpu layer installed") != std::string::npos, "the log has the C++ line");
  std::printf("%s", log.c_str());
  std::printf("%d failed\n", g_failed);
  return g_failed ? 1 : 0;
}
