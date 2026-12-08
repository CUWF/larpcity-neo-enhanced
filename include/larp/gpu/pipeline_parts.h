// The parts of the pipelines under larp-gpu's pipeline/: `created` (the list
// of the title's creations kept on disk), `blobs` (compiled host pipelines
// kept on disk, one cached blob each) and `make` (the workers that make host
// pipelines). The layer's other parts call gpu/pipeline.h; these are here for
// each other and for the tests.
#pragma once

#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "larp/gpu/pipeline.h"

namespace larp::gpu::pipeline {

namespace detail {
// Rust's u64::from_str_radix(text, 16).
[[nodiscard]] std::optional<u64> hex_u64(std::string_view text) noexcept;
// Lower-case hex of `bytes`.
[[nodiscard]] std::string hex(std::span<const u8> bytes);
// A file's bytes; none if it is not there or does not read (`missing`: which).
[[nodiscard]] std::optional<std::vector<u8>> read_file(const Path& path, bool* missing = nullptr);
// An environment variable, if set.
[[nodiscard]] std::optional<std::string> env(const char* name);
// Starts a thread of ours that runs for the rest of the process; whether it started.
bool spawn(std::string name, std::function<void()> body, bool below_normal = false);
// Containers kept (0) and their bytes (1).
[[nodiscard]] u64 kept_containers(usize which) noexcept;
// The hash of the first of `shaders` that LARP_SKIP_PIPELINES names, if any.
[[nodiscard]] std::optional<std::string> skipped(std::span<const std::shared_ptr<Shader>> shaders);
}  // namespace detail

// ---- created.rs ----
//
// Every pipeline the title creates, kept on disk as the title described it
// with the containers of its shaders, so that the next start can make the
// host pipeline of each before the title creates it (make's `listed`).
//
// A record is one creation: its shaders by stage and container hash, then
// the subobjects of its stream that the graphics state reads, as the title
// passed them, with an input layout's elements and names written out in
// place of its pointers. A record replayed goes through the same reading as
// the title's call.
//
// Three files beside the pipelines' blobs, in the Rust's layout (a C++ and a
// Rust build share them). kFile: kTag, then each record behind its length.
// kShadersFile: the containers the records name. kQuadsFile: the keys of the
// pipelines a draw asked a quad mask variant of, a line each. A run appends
// what the files lack; a file's reading ends at the first record that does
// not read (one a kill cut short), and the next append writes over it.
namespace created {

inline constexpr std::string_view kFile = "created-pipelines.bin";
inline constexpr std::string_view kTag = "VICPSOS1";
inline constexpr std::string_view kShadersFile = "created-shaders.bin";
inline constexpr std::string_view kShadersTag = "VICPSHD1";
inline constexpr std::string_view kQuadsFile = "quad-pipelines.txt";

// The stages a record names, by their number in it.
inline constexpr std::array<std::string_view, 8> kStages = {"vertex",   "pixel",   "domain",        "hull",
                                                            "geometry", "compute", "amplification", "mesh"};
// The input layout's subobject type: the one whose data is pointers.
inline constexpr u32 kInputLayout = 12;

// One creation, taken down while the title's description is read.
class Record {
 public:
  explicit Record(bool stream) {
    if (stream) state_.emplace();
  }
  void shader(const Shader& s);
  // Takes down a subobject the graphics state read: `at` points at a whole
  // subobject of type `kind`, `size` bytes long.
  void subobject(u32 kind, const u8* at, usize size);
  [[nodiscard]] std::vector<u8> body() const;

 private:
  // Per shader: its stage's number, then its container hash.
  std::vector<u8> shaders_;
  u8 count_ = 0;
  // The subobjects of a stream, each as its type, its length and its data;
  // none for a description that is no stream.
  std::optional<std::vector<u8>> state_;
};

// The title created the pipeline with `key`, described by `record`, of
// `shaders`: put aside for the next save, with the containers of its
// shaders, if this run has not seen the key. Nothing is kept without a cache
// folder.
void note(std::string_view key, const Record& record, std::span<const std::shared_ptr<Shader>> shaders);
// A draw asked for the quad mask variant of the pipeline with `key`.
void note_quad(std::string_view key);
// Whether anything waits for a save.
[[nodiscard]] bool waiting();

// Appends what was put aside and the files lack: the containers first, so
// that the list names no shader the store has not. How many creations it
// wrote and how many the list holds then; none with no cache folder or
// nothing put aside; the error's text for a failed write, which leaves what
// it did not write put aside again.
struct Saved {
  usize count = 0;
  usize listed = 0;
};
[[nodiscard]] std::optional<std::expected<Saved, std::string>> save();

// The container of every shader a listed creation names, by its hash as
// logged; empty with no cache folder or no file.
[[nodiscard]] std::unordered_map<std::string, std::vector<u8>> containers();
// The keys of the pipelines a draw of some run asked a quad mask variant of.
[[nodiscard]] std::unordered_set<std::string> quads();

// One creation read back from the file.
struct Listed {
  // Stage and container hash, as Shader has them.
  std::vector<std::pair<std::string_view, std::string>> shaders;
  // A stream's subobjects, type and data; none if it was no stream.
  std::optional<std::vector<std::pair<u32, std::vector<u8>>>> state;

  // The graphics state the title's call made of these subobjects.
  [[nodiscard]] std::unique_ptr<GraphicsState> graphics() const;
  // The key the title pipeline has across runs.
  [[nodiscard]] std::string key() const;
};
// Every creation the file holds; empty with no cache folder or no file.
[[nodiscard]] std::vector<Listed> list();

namespace detail {
// The records of a file's bytes, and the length up to the last whole one (0
// for a file of another tag, or none).
[[nodiscard]] std::pair<std::vector<Listed>, u64> parse(std::span<const u8> bytes);
[[nodiscard]] std::pair<std::unordered_map<std::string, std::vector<u8>>, u64> parse_shaders(
    std::span<const u8> bytes);
// Tests: forgets what was put aside and what the saves know of the files.
void reset();
}  // namespace detail

}  // namespace created

// ---- blobs.rs ----
//
// Each host pipeline's own cache, GetCachedBlob, is kept in a file of its
// own, named by a hash of all that its host description holds (`name`), and
// handed back at creation as D3D12_CACHED_PIPELINE_STATE. An entry is
// `blobs/<first two hex digits>/<the rest>`: a header of ours (kTag, the
// blob's length and the first 16 bytes of its BLAKE3), then the host's blob,
// as the Rust writes it. Entries are written once, by one writer thread
// below normal priority, to a temporary name and renamed when complete.
namespace blobs {

inline constexpr std::string_view kTag = "VICBLOB1";
inline constexpr usize kHeader = 8 + 8 + 16;
// What `pipeline` answers for a creation it passed over.
inline constexpr Hresult kAbort = static_cast<Hresult>(0x8000'4004u);

// Keeps compiled pipelines and the lists of the title's creations in `dir`
// from now on (the first one set stays).
void use_pipeline_cache(Path dir);
// The folder they are kept in, if any.
[[nodiscard]] std::optional<Path> dir();

// A pipeline's name on disk: the hash of what its host description holds
// (kind, root signature, the translated shaders' code, the graphics state).
[[nodiscard]] std::string name(std::string_view kind, std::span<const u8> root,
                               std::span<const std::span<const u8>> code, std::string_view state);
[[nodiscard]] std::array<u8, kHeader> header(std::span<const u8> blob);

// Names the pipeline this thread makes next: its shaders.
void label(std::string text);

// `make`'s result and whether it was passed over: with `warming`, a graphics
// or mesh pipeline `pipeline` is asked for on this thread meanwhile is not
// created if its entry is on disk or queued for the writer; `make` then sees
// the creation fail, and says nothing of it (`passed_over`).
template <class F>
auto unless_on_disk(bool warming, F&& make);
// Whether `pipeline` passed over the creation it was last asked for on this
// thread: not a failure, and not to be tried another way.
[[nodiscard]] bool passed_over();

// Creates with the cached blob (`cached` null: without one), into `out`.
using Create = std::function<Hresult(const std::vector<u8>* cached, ID3D12PipelineState** out)>;
// The pipeline named `name`, of `kind`: by `create` with its cached blob if
// there is one, else (or if the host refuses it) without, its blob then
// queued for the writer. Returned at once in every case.
Hresult pipeline(std::string_view name, std::string_view kind, const Create& create, ID3D12PipelineState** out);

// Host pipelines made, and created from their blobs, since the start; and
// those not created because their entry was there.
[[nodiscard]] u64 made() noexcept;
[[nodiscard]] u64 loaded() noexcept;
[[nodiscard]] u64 passed_over_count() noexcept;

// Appends the title's creations the list on disk lacks, and says so.
void save_created();
// Called once a second by the host's sweep: at most every 20 s, when the
// title created pipelines the list lacks or entries were written since the
// last time, the writer appends to the list and says the counts.
void save_soon();
// At the end: waits up to 2 s for the writer's queue to be written, then
// says the counts.
void end();
// For the report when the host device is removed: the pipeline creations
// running at that moment.
[[nodiscard]] std::string removal_note();
// Before the host device is made: under Wine (vkd3d-proton), with pipelines
// kept on disk, asks vkd3d-proton to keep no cache of its own
// (`pipeline_library_app_cache` in VKD3D_CONFIG).
void prepare_host();

namespace detail {
void set_warming(bool warming, bool passed);
[[nodiscard]] std::pair<bool, bool> warming();
// The entries' folder (`blobs`, `blobs-pix`, or `blobs-<host>` under vkd3d-proton).
[[nodiscard]] std::optional<Path> entries();
// VKD3D_CONFIG with the option added, or none if it is there already.
[[nodiscard]] std::optional<std::string> with_app_cache(std::string_view config);
// The counts the tests read: entries written, in the writer's queue now,
// pipelines whose entry was absent, damaged, and blobs the host refused.
struct Counts {
  u64 written = 0, queue = 0, absent = 0, damaged = 0, refused = 0;
};
[[nodiscard]] Counts counts();
// Tests: forgets the folder (not the counts).
void reset();
}  // namespace detail

template <class F>
auto unless_on_disk(bool warming, F&& make) {
  detail::set_warming(warming, false);
  auto made = make();
  const bool passed = detail::warming().second;
  detail::set_warming(false, false);
  return std::pair(std::move(made), passed);
}

}  // namespace blobs

// ---- make.rs ----
//
// Host pipelines are made by workers, from the start on: every pipeline the
// list of an earlier run names and every one the title creates is queued at
// once, and the title is kept at its menu until the queue is empty
// (`holding_input`), with the count across the top of the picture. A draw or
// dispatch whose pipeline is still not made asks for it ahead of the queue
// and waits (`ready`).
//
// A graphics pipeline made before any draw asked for it is released as soon
// as it is made: what its making leaves is its cached blob on disk, and the
// first draw with it makes it again from that blob, on the thread that asks.
// A compute pipeline is kept from its making on.
namespace make {

// Where a pipeline stands with the makers.
inline constexpr u8 kNotQueued = 0;
// Listed, or created by the title, and asked for by nothing yet.
inline constexpr u8 kQueued = 1;
// A draw or dispatch asks for it now: ahead of the queued.
inline constexpr u8 kRequested = 2;
inline constexpr u8 kMaking = 3;

inline constexpr u64 kNotAsked = ~u64{0};

// What a host pipeline is made from, and the host pipeline once made.
class Pending {
 public:
  Pending(Shaders shaders, std::unique_ptr<GraphicsState> graphics);
  // What the quad mask variant of `base`'s host pipeline is made from: the
  // same shaders and graphics state, and a key of its own.
  [[nodiscard]] static std::shared_ptr<Pending> quad_of(const std::shared_ptr<Pending>& base);
  ~Pending();
  Pending(const Pending&) = delete;
  Pending& operator=(const Pending&) = delete;

  // What identifies it across runs (shader containers and state).
  [[nodiscard]] const std::string& key() const noexcept { return key_; }
  // Whether it is a compute pipeline.
  [[nodiscard]] bool computes() const noexcept;
  // Whether what a draw or dispatch with it would have written can be lost
  // for good when it is dropped: a dispatch's results are read by later
  // passes and frames, and the title's decoration bake draws its characters'
  // skin once, while it loads.
  [[nodiscard]] bool lasting() const noexcept;
  // Makes the host pipeline, and keeps it if it is a compute pipeline, if a
  // draw has asked for it or if it cannot be made (which is kept as the
  // answer); a graphics pipeline nothing has asked for is released, its blob
  // on disk, and stands as not queued again.
  void make();

  Shaders shaders;
  std::unique_ptr<GraphicsState> graphics;
  std::atomic<u8> queue_state{kNotQueued};
  // Set once made: the host pipeline, or null for one that cannot be made.
  detail::OnceCell<std::unique_ptr<HostPipeline>> made;
  // The frame a draw or dispatch first asked for it in.
  std::atomic<u64> asked{kNotAsked};
  // It was made with nothing asking for it and released: the title's
  // creation of it queues it no more, the first draw or dispatch with it does.
  std::atomic<bool> warmed{false};
  // The quad mask variant of this one's pipeline, made with its graphics state.
  std::shared_ptr<Pending> base;

 private:
  Pending() = default;
  std::string key_;
};

// What identifies a title pipeline across runs: its shaders, by stage and
// container hash, and all its graphics state holds.
[[nodiscard]] std::string key_of(std::span<const std::pair<std::string_view, std::string_view>> shaders,
                                 const GraphicsState* graphics);
// The key of the quad mask variant of the pipeline with `key`.
[[nodiscard]] std::string quad_key(std::string_view key);

// The one pipeline with `p`'s key (title pipelines by key: the title's
// creation of one the list named gets the one queued or made already, and so
// does a second creation of the same).
[[nodiscard]] std::shared_ptr<Pending> shared(std::shared_ptr<Pending> p);
// At the title's creation of a pipeline: the one with its key, queued for
// the workers. The first creation starts the listed ones.
[[nodiscard]] std::shared_ptr<Pending> created(std::shared_ptr<Pending> p);
// The host pipeline if it is made (or is made within the frame's budget);
// queues it on first use.
[[nodiscard]] const HostPipeline* ready(const std::shared_ptr<Pending>& p);

// Pipelines queued and not made yet; and being made now, by workers and by
// title threads.
[[nodiscard]] u64 waiting() noexcept;
[[nodiscard]] u64 making_now() noexcept;

void feed_watchdog_at(usize at);
[[nodiscard]] bool holding_input() noexcept;
void wait_until_all_made();

// The pixel shaders of the title's decoration bake (draw.rs), by the first
// 16 hex digits of their hash.
inline constexpr std::array<std::string_view, 4> kBakePixelShaders = {"c0a7fe77b1862e10", "0d1575a396dfe513",
                                                                      "b7cfd8dda91ebb6b", "280967ad158cee0b"};

// Waiting allowed per title frame, over all threads.
inline constexpr u32 kWaitBudgetMs = 500;
// What all of a frame's waits past its budget may take, and what such waits
// may bank (a quarter of the time that passes, up to this).
inline constexpr u32 kLastingFrameMs = 4000;
inline constexpr u32 kLastingBankMs = 8000;
// The title gets its input once the queue has been empty this long.
inline constexpr u32 kHoldEmptyMs = 3000;

// The progress panel: the count, and a bar under it.
[[nodiscard]] ProgressPanel progress_panel(u64 made, u64 of);

namespace detail {
// The queue's two lines: the asked-for ones go first; an entry claimed or
// taken since it was pushed is passed over.
struct Queue {
  std::deque<std::shared_ptr<Pending>> queued, requested;
  // Queues a pipeline, or puts a queued one among those asked for. Whether
  // it is new to the queue, or none if nothing changed.
  [[nodiscard]] std::optional<bool> push(const std::shared_ptr<Pending>& p, u8 priority);
  void push_front_requested(const std::shared_ptr<Pending>& p);
  [[nodiscard]] std::shared_ptr<Pending> pop();
};
// How many workers make pipelines on a machine of `logical` processors:
// three quarters of them, 2 to 24.
[[nodiscard]] constexpr usize worker_count(usize logical) noexcept {
  const usize workers = logical * 3 / 4;
  return workers < 2 ? 2 : workers > 24 ? 24 : workers;
}
// The makers' counts since the start.
struct Counts {
  u64 finished = 0, made_here = 0, kept_for_draws = 0, kept_compute = 0, released = 0;
  u64 created_graphics = 0, created_compute = 0, workers = 0, feeds = 0;
};
[[nodiscard]] Counts counts() noexcept;
// Whether the listed pipelines are all queued.
[[nodiscard]] bool listed_queued() noexcept;
// Tests: the title gets its input once the queue has been empty this long
// (kHoldEmptyMs unless set).
void set_hold_empty_ms(u32 ms) noexcept;
// Tests: forgets the pipelines shared by key.
void forget_shared();
}  // namespace detail

}  // namespace make

}  // namespace larp::gpu::pipeline
