// The submit path's zones in the profiler (port of larp-gpu submitzones.rs;
// builds that are its client, LARP_TRACY; nothing otherwise): the title's
// queue calls and present, the frame event wait, the layer's places around a
// submission (enter), the stages of a submission one after another inside it
// (submission, to), and the waits and host calls inside those (within, host).
//
// A place entered is a zone until its guard goes; a stage is a zone from its
// `to` until the next one or the end of the place it is in. A place entered
// inside a stage is a zone inside the stage's, its own stages end with it,
// and the stage goes on after it: zones end in the order they began.
// A reader of the trace finds the frames by "the title's present".
#pragma once

#include <utility>

#include "larp/core/base.h"

namespace larp::gpu::submitzones {

// A place or stage that has a zone.
enum class Place : u8 {
  // Host::submit, stage by stage.
  Lock,        // Waiting for the submission lock.
  Plan,        // plan_card_order.
  Blocked,     // late_blocked and the settle or wait it asks for.
  Sweep,       // The sweep, with the settle made for it.
  Begin,       // make_waiting, shadow::preparing.
  AskOnce,     // The one write-watch asking, its rechecks and the settles they ask for.
  Steps,       // run_deferred of each list (with its planned fills' wait).
  Preludes,    // prelude of each list.
  Flush,       // Batch::flush.
  Snapshots,   // ask_once_end, take_snapshots, the settle for card results.
  PiecesSend,
  TextureSend,
  SmallSend,
  CardBefore,
  Execute,     // The host's ExecuteCommandLists of the lists, its Signal, the card clock's signal.
  After,       // After the send: the ranges the flight declares, until the return.
  Sync,        // A submission that is waited for: from its execute to the return.
  // Outside Host::submit.
  Queue,       // The title's ExecuteCommandLists, outside what is below.
  Join,        // execute_late around its submission: joining the line of flights.
  Most,        // execute_late after the join: the settle or wait it asks for.
  Land,        // land: landed flights' lists reset and kept.
  Release,     // queue::release_held, outside the submissions it makes.
  Present,     // The title's present, outside the above.
  Signal,      // The title's queue Signal.
  Wait,        // The title's queue Wait.
  FrameWait,   // The frame event wait (frame::wait, sleeping to the tick).
};

// A wait or host call inside a place (within).
enum class Kind : u8 {
  Landings,  // Waiting for flights to land, or for the card.
  Lock,      // Waiting for the submission lock outside a submission.
  Host,      // A host call of the layer's own: list resets and closes, ExecuteCommandLists, UpdateTileMappings, signals.
};

// The zone's name in the trace.
[[nodiscard]] const char* name(Place place) noexcept;
[[nodiscard]] const char* name(Kind kind) noexcept;

// Whether this build is the profiler's client (larp_tracy::ON).
#if defined(LARP_TRACY)
inline constexpr bool kOn = true;
#else
inline constexpr bool kOn = false;
#endif

// A zone of the profiler, ended when it goes (larp_tracy::Zone); nothing in
// a build that is not its client, and nothing where no profiler listens.
class Zone {
 public:
  Zone() noexcept = default;  // Zone::off()
  Zone(Zone&& other) noexcept : open_(std::exchange(other.open_, false)), id_(other.id_) {}
  Zone& operator=(Zone&& other) noexcept {
    if (this != &other) {
      end();
      open_ = std::exchange(other.open_, false);
      id_ = other.id_;
    }
    return *this;
  }
  ~Zone() { end(); }
  // A zone named `name` (a string that lives for the process), begun now.
  [[nodiscard]] static Zone at(const char* name) noexcept;
  [[nodiscard]] bool open() const noexcept { return open_; }

 private:
  void end() noexcept;
  bool open_ = false;
  u32 id_ = 0;
};

// A place's zone and the stage it interrupts, until the guard goes.
class [[nodiscard]] Opened {
 public:
  Opened() noexcept = default;
  Opened(Opened&& other) noexcept
      : live_(std::exchange(other.live_, false)), zone_(std::move(other.zone_)), outer_(std::move(other.outer_)) {}
  Opened& operator=(Opened&&) = delete;
  ~Opened();

 private:
  friend Opened enter(Place place);
  friend Opened submission();
  bool live_ = false;
  Zone zone_;
  Zone outer_;
};

// In `place` until the guard goes.
Opened enter(Place place);
// Host::submit until the guard goes: its first stage is the lock.
Opened submission();
// The next stage of a submission (or the next part of a place).
void to(Place place);
// A wait or host call, a zone until it goes.
[[nodiscard]] Zone within(Kind kind);
// `f`, a host call of the layer's own (Kind::Host).
template <class F>
decltype(auto) host(F&& f) {
  const Zone host_zone = within(Kind::Host);
  return std::forward<F>(f)();
}

}  // namespace larp::gpu::submitzones
