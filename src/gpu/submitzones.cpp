#include "larp/gpu/submitzones.h"

#if defined(LARP_TRACY)
#include <tracy/TracyC.h>
#endif

namespace larp::gpu::submitzones {

const char* name(Place place) noexcept {
  switch (place) {
    case Place::Lock: return "submit: the submission lock";
    case Place::Plan: return "submit: plan_card_order";
    case Place::Blocked: return "submit: late_blocked";
    case Place::Sweep: return "submit: sweep";
    case Place::Begin: return "submit: make_waiting";
    case Place::AskOnce: return "submit: the write-watch asking";
    case Place::Steps: return "submit: steps (copies, refreshes, fills)";
    case Place::Preludes: return "submit: preludes";
    case Place::Flush: return "submit: flushes";
    case Place::Snapshots: return "submit: snapshots";
    case Place::PiecesSend: return "submit: pieces_send";
    case Place::TextureSend: return "submit: texture_send";
    case Place::SmallSend: return "submit: small_send";
    case Place::CardBefore: return "submit: card_before";
    case Place::Execute: return "submit: execute and signal";
    case Place::After: return "submit: after the send";
    case Place::Sync: return "submit: waited-for submission";
    case Place::Queue: return "the title's ExecuteCommandLists";
    case Place::Join: return "execute_late: join the line";
    case Place::Most: return "execute_late: the wait under 256 lists";
    case Place::Land: return "land: lists reset";
    case Place::Release: return "release_held";
    case Place::Present: return "the title's present";
    case Place::Signal: return "the title's queue Signal";
    case Place::Wait: return "the title's queue Wait";
    case Place::FrameWait: break;
  }
  return "frame event wait";
}

const char* name(Kind kind) noexcept {
  switch (kind) {
    case Kind::Landings: return "wait: landings or the card";
    case Kind::Lock: return "wait: the submission lock";
    case Kind::Host: break;
  }
  return "host call";
}

#if defined(LARP_TRACY)

namespace {

// The stage this thread is in.
thread_local Zone t_stage;

bool connected() noexcept { return TracyCIsConnected != 0; }

// A zone begun at a location allocated for it (the name is the zone's).
Zone of(Place place) noexcept { return connected() ? Zone::at(name(place)) : Zone(); }

}  // namespace

Zone Zone::at(const char* name) noexcept {
  Zone z;
  usize len = 0;
  while (name[len] != 0) ++len;
  const u64 location = ___tracy_alloc_srcloc_name(0, "", 0, "", 0, name, len, 0);
  const TracyCZoneCtx ctx = ___tracy_emit_zone_begin_alloc(location, 1);
  z.open_ = ctx.active != 0;
  z.id_ = ctx.id;
  return z;
}

void Zone::end() noexcept {
  if (!open_) return;
  open_ = false;
  TracyCZoneCtx ctx;
  ctx.id = id_;
  ctx.active = 1;
  ___tracy_emit_zone_end(ctx);
}

Opened enter(Place place) {
  Opened o;
  o.live_ = true;
  o.zone_ = of(place);
  o.outer_ = std::move(t_stage);
  return o;
}

Opened submission() {
  Opened o;
  o.live_ = true;
  o.zone_ = Zone::at("submission");
  o.outer_ = std::move(t_stage);
  t_stage = of(Place::Lock);
  return o;
}

Opened::~Opened() {
  if (!live_) return;
  // Its last stage, then itself, then the stage it interrupted goes on:
  // zones end in the order they began.
  t_stage = Zone();
  zone_ = Zone();
  t_stage = std::move(outer_);
}

void to(Place place) {
  t_stage = Zone();
  t_stage = of(place);
}

Zone within(Kind kind) { return connected() ? Zone::at(name(kind)) : Zone(); }

#else

Zone Zone::at(const char*) noexcept { return Zone(); }
void Zone::end() noexcept { open_ = false; }
Opened enter(Place) { return Opened(); }
Opened submission() { return Opened(); }
Opened::~Opened() = default;
void to(Place) {}
Zone within(Kind) { return Zone(); }

#endif

}  // namespace larp::gpu::submitzones
