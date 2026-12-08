// Tracy zones and marks (design 8.1). On demand: without LARP_TRACY every
// macro compiles to nothing, so they may sit on hot paths. LARP_ZONE_FINE is
// per-draw granularity and also needs LARP_TRACY_FINE at build time.
//
// Tracy itself is not vendored yet (see PROGRESS "Deviations"); with
// LARP_TRACY defined the macros map onto Tracy's client API, which must then
// be on the include path.
#pragma once

#if defined(LARP_TRACY)
#include <tracy/Tracy.hpp>

#define LARP_ZONE(name) ZoneScopedN(name)
#define LARP_ZONE_TEXT(name, text, len) \
  ZoneScopedN(name);                    \
  ZoneText(text, len)
#define LARP_FRAME_MARK FrameMark
#define LARP_PLOT(name, value) TracyPlot(name, value)
#define LARP_MEM_ALLOC(ptr, size, pool) TracyAllocN(ptr, size, pool)
#define LARP_MEM_FREE(ptr, pool) TracyFreeN(ptr, pool)
#if defined(LARP_TRACY_FINE)
#define LARP_ZONE_FINE(name) ZoneScopedN(name)
#else
#define LARP_ZONE_FINE(name) ((void)0)
#endif

#else

#define LARP_ZONE(name) ((void)0)
#define LARP_ZONE_TEXT(name, text, len) ((void)0)
#define LARP_FRAME_MARK ((void)0)
#define LARP_PLOT(name, value) ((void)0)
#define LARP_MEM_ALLOC(ptr, size, pool) ((void)0)
#define LARP_MEM_FREE(ptr, pool) ((void)0)
#define LARP_ZONE_FINE(name) ((void)0)

#endif
