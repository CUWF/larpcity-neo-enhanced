#include "larp/gpu/tdr.h"

#include <windows.h>

#include <format>

#include "larp/core/log.h"

namespace larp::gpu::tdr {

namespace detail {

std::optional<u32> dword(const wchar_t* name) {
  DWORD value = 0;
  DWORD size = sizeof value;
  const LSTATUS status = RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\GraphicsDrivers", name,
                                      RRF_RT_REG_DWORD, nullptr, &value, &size);
  if (status != ERROR_SUCCESS) return std::nullopt;
  return static_cast<u32>(value);
}

std::string shown(std::optional<u32> value) { return value ? std::to_string(*value) : std::string("default"); }

}  // namespace detail

Tdr Tdr::read() {
  Tdr out;
  out.level = detail::dword(L"TdrLevel");
  out.delay = detail::dword(L"TdrDelay");
  out.ddi_delay = detail::dword(L"TdrDdiDelay");
  return out;
}

const char* Tdr::warning() const noexcept {
  if (level == 0u)
    return "TdrLevel is 0: Windows never resets a hung GPU, so a GPU hang freezes "
           "the whole PC instead of ending the run with a device removal; delete "
           "TdrLevel (or set it to 3) and raise TdrDelay to give slow frames room";
  if (level == 1u)
    return "TdrLevel is 1: a GPU timeout stops Windows with a blue screen instead "
           "of ending the run with a device removal; delete TdrLevel (or set it "
           "to 3) and raise TdrDelay to give slow frames room";
  return nullptr;
}

void log() {
  const Tdr tdr = Tdr::read();
  log_text(Level::Info, "larp_gpu::tdr",
           std::format("GPU timeout detection (TdrLevel, TdrDelay, TdrDdiDelay) level={} delay={} ddi_delay={}",
                       detail::shown(tdr.level), detail::shown(tdr.delay), detail::shown(tdr.ddi_delay)));
  if (const char* warning = tdr.warning()) log_text(Level::Warn, "larp_gpu::tdr", warning);
}

}  // namespace larp::gpu::tdr
