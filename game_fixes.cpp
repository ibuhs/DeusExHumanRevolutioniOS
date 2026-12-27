// Deus Ex: Human Revolution, Director's Cut: game-specific host code.
//
// Every address belongs to default.xex 0.0.0.23 (title 535107FA). Disc 1 (media 7BBEB936) and Disc 2
// (media 7C4137BE) carry the same program under different headers: the loaded images are equal byte
// for byte, so one build runs either disc.

#include "game_fixes.h"

#include "deusexhr_pch.h"

#include <unordered_map>
#include <thread>
#include <cstdlib>
#include <rex/filesystem/file_system.h>
#include <rex/filesystem/mount.h>
#include <rex/kernel/title_paths.h>
#include <rex/kernel/title_runtime.h>
#include <rex/logging/log_category.h>

#include <sched.h>
#include <time.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <system_error>
#include <unordered_set>

namespace {
using Clock = std::chrono::steady_clock;

int64_t NowMs() { return Clock::now().time_since_epoch() / std::chrono::milliseconds(1); }

void SleepMicroseconds(long microseconds) {
  const timespec pause = {0, microseconds * 1000};
  nanosleep(&pause, nullptr);
}

// The runtime stops a thread at its next kernel wait, so a thread asked to stop must not linger here.
bool Stopping(const PPCContext& ctx) {
  return ctx.stop_requested && ctx.stop_requested->load(std::memory_order_acquire);
}
}  // namespace

// Direct3D waits for the GPU (ring buffer space, fences, the swap) in loops that call sub_821AE348
// with a wait record. It pauses with 32 db16cyc instructions, checks for a GPU hang and returns 1 to
// keep waiting. The pause translates to nothing, so a waiting thread would spin a whole core. A check
// that says "keep waiting" yields during the first millisecond of a wait, so short waits end as soon
// as the GPU catches up, and sleeps 0.1 ms at a time after that. Checks of one wait follow each other
// at once, so a pause of more than 2 ms since the last one starts a new wait.
REX_EXTERN(__imp__sub_821AE348);
REX_HOOK_RAW(sub_821AE348) {
  thread_local uint32_t wait_record = 0;
  thread_local Clock::time_point wait_started, last_check;
  const uint32_t record = ctx.r3.u32;
  __imp__sub_821AE348(ctx, base);
  if (ctx.r3.u32 == 0) {
    return;
  }
  // On the way out the GPU never answers again, and these loops make no kernel call in which the
  // runtime could end the thread.
  if (Stopping(ctx)) {
    throw rex::ThreadStop{};
  }
  const auto now = Clock::now();
  if (record != wait_record || now - last_check > std::chrono::milliseconds(2)) {
    wait_record = record;
    wait_started = now;
  }
  if (now - wait_started < std::chrono::milliseconds(1)) {
    sched_yield();
  } else {
    SleepMicroseconds(100);
  }
  last_check = Clock::now();
}

// XInputGetState(user, state). Every read asks the app's UI thread for news of the controllers and
// waits for it. A player without a controller is asked again only twice a second.
namespace {
std::array<std::atomic<int64_t>, 4> g_ask_again{};
}  // namespace

REX_EXTERN(__imp__sub_824C4D08);
REX_HOOK_RAW(sub_824C4D08) {
  constexpr uint32_t kNotConnected = 1167;
  const uint32_t user = ctx.r3.u32;
  const int64_t now = NowMs();
  if (user < 4 && now < g_ask_again[user].load(std::memory_order_relaxed)) {
    ctx.r3.u64 = kNotConnected;
    return;
  }
  __imp__sub_824C4D08(ctx, base);
  if (user < 4) {
    g_ask_again[user].store(ctx.r3.u32 == kNotConnected ? now + 500 : 0, std::memory_order_relaxed);
  }
}

// XContentCreate (user, drive name, content, flags, ...; the overlapped is the first argument on the
// stack). With an overlapped the runtime opens the package after this has returned and reads the
// drive name only then, but the name is in the caller's stack frame. So the call comes back when the
// package is open (seen in Batman: Arkham City and Saints Row IV; taken over before the first run).
REX_EXTERN(__imp__sub_824C56B0);
REX_HOOK_RAW(sub_824C56B0) {
  constexpr u32 kPending = 997;
  const u32 overlapped = REX_LOAD_U32(ctx.r1.u32 + 84);
  __imp__sub_824C56B0(ctx, base);
  if (ctx.r3.u32 != kPending || overlapped == 0) {
    return;
  }
  const auto start = Clock::now();
  while (REX_LOAD_U32(overlapped) == kPending && !Stopping(ctx)) {
    if (Clock::now() - start > std::chrono::seconds(60)) {
      REXLOG_WARN("XContentCreate did not finish in 60 s");
      break;
    }
    SleepMicroseconds(1000);
  }
}

// XUserReadProfileSettings (title, user, count, IDs, &bytes, buffer, overlapped). A setting holds at
// most 1,000 bytes and the size asked for here counts with that, but the runtime returns whatever was
// written, up to 1,024. Pirates of the Caribbean: At World's End lost its heap to the difference on
// every launch that found a save. The answer asks for that much more room.
REX_EXTERN(__imp__sub_824760E0);
REX_HOOK_RAW(sub_824760E0) {
  const uint32_t bytes = ctx.r7.u32;
  __imp__sub_824760E0(ctx, base);
  constexpr uint32_t kInsufficientBuffer = 122;
  if (ctx.r3.u32 == kInsufficientBuffer && bytes) {
    REX_STORE_U32(bytes, REX_LOAD_U32(bytes) + 256);
  }
}

// Thread names. A creator names its new thread right after CreateThread (sub_821E2240 and
// sub_8283C190 raise the SetThreadName exception through RaiseException, sub_824C4E20). In the
// runtime a new thread stores its own first name before it enters guest code; when both happen at the
// same moment, the same string is freed twice and the app aborts (seen in Iron Man 2, Assassin's
// Creed II and Splinter Cell: Blacklist). Names only serve debuggers, so one that arrives before the
// thread has reached its XAPI entry (sub_824D4330) is dropped. Thread numbers are never used twice.
namespace {
std::mutex g_thread_lock;
std::unordered_set<u32> g_started_threads;
}  // namespace

REX_EXTERN(__imp__sub_824D4330);
REX_HOOK_RAW(sub_824D4330) {
  const u32 thread = REX_LOAD_U32(ctx.r13.u32 + 256);
  {
    std::lock_guard guard(g_thread_lock);
    g_started_threads.insert(REX_LOAD_U32(thread + 332));
  }
  __imp__sub_824D4330(ctx, base);
}

REX_EXTERN(__imp__sub_824C4E20);
REX_HOOK_RAW(sub_824C4E20) {
  constexpr u32 kSetThreadName = 0x406D1388;
  if (ctx.r3.u32 == kSetThreadName && ctx.r5.u32 == 4 && ctx.r6.u32 != 0 &&
      REX_LOAD_U32(ctx.r6.u32) == 0x1000) {
    const u32 target = REX_LOAD_U32(ctx.r6.u32 + 8);
    if (target != ~u32{0}) {
      std::lock_guard guard(g_thread_lock);
      if (!g_started_threads.contains(target)) {
        return;
      }
    }
  }
  __imp__sub_824C4E20(ctx, base);
}

// FMOD keeps a streamed file's state in one word (file + 392): 0x10 busy, 0x40 stop reading, 0x80 half
// of the buffer wanted, 0x100 and 0x200 a half filled, and more. Threads that read a stream and the
// file thread change different bits of it, each with a load, a change and a store and no lock. When a
// reader loads the word just before the file thread's store and stores it just after, "busy" comes back
// with no read pending, and the next thread that moves the stream waits for ever (seen in Green
// Lantern). midasm_hook entries in the manifest replace those stores with atomic changes.
namespace {
std::atomic<uint8_t*> g_memory{nullptr};

void ChangeFileFlags(uint32_t file, uint32_t set, uint32_t clear) {
  uint8_t* base = g_memory.load(std::memory_order_relaxed);
  auto* word = reinterpret_cast<uint32_t*>(REX_RAW_ADDR(file + 392));
  std::atomic_ref<uint32_t> flags(*word);
  uint32_t old = flags.load(std::memory_order_relaxed);
  while (!flags.compare_exchange_weak(old, std::byteswap((std::byteswap(old) & ~clear) | set),
                                      std::memory_order_seq_cst)) {
  }
}
}  // namespace

// The constructor of FMOD's file object: it runs before any of the hooks below.
REX_EXTERN(__imp__sub_821ED9D8);
REX_HOOK_RAW(sub_821ED9D8) {
  g_memory.store(base, std::memory_order_relaxed);
  __imp__sub_821ED9D8(ctx, base);
}

void DeusexhrFileFlags(PPCRegister& loaded, PPCRegister& changed, PPCRegister& file) {
  ChangeFileFlags(file.u32, changed.u32 & ~loaded.u32, loaded.u32 & ~changed.u32);
}
void DeusexhrFileBusy(PPCRegister& file) { ChangeFileFlags(file.u32, 0x10, 0); }
// The first or the second half of the buffer now holds data.
void DeusexhrFileHalfFilled(PPCRegister& file, PPCRegister& offset) {
  ChangeFileFlags(file.u32, offset.u32 != 0 ? 0x200 : 0x100, 0);
}

// Events the XAudio2 library writes itself.
//
// The library builds its events in its own memory, and the Xbox kernel uses that memory as the event.
// ReXGlue creates a host event the first time a guest address is waited on or signalled and keeps it,
// so it misses two things: sub_824467D8 writes a new event in place, where one at the address of a
// freed event inherits the old host state, and the render client's shutdown (sub_82446A78) sets its
// "stop" event (client + 84), unregisters the client and then resets the event with a plain store. The
// next client, built at the same address, would find "stop" still signalled and never render. After
// each of those writes the host event gets the state the guest header holds.
REX_EXTERN(__imp__KeSetEvent);
REX_EXTERN(__imp__KeResetEvent);

namespace {
void SyncGuestEvent(PPCContext& ctx, uint8_t* base, u32 event) {
  if (event == 0 || event == ~0u) return;
  const PPCContext saved = ctx;
  ctx.r3.u64 = event;
  if (REX_LOAD_U32(event + 4) != 0) {
    ctx.r4.u64 = 0;  // priority increment
    ctx.r5.u64 = 0;  // no wait follows
    __imp__KeSetEvent(ctx, base);
  } else {
    __imp__KeResetEvent(ctx, base);
  }
  ctx = saved;
}
}  // namespace

REX_EXTERN(__imp__sub_824467D8);
REX_HOOK_RAW(sub_824467D8) {
  __imp__sub_824467D8(ctx, base);
  SyncGuestEvent(ctx, base, ctx.r3.u32);
}

REX_EXTERN(__imp__sub_82446A78);
REX_HOOK_RAW(sub_82446A78) {
  const u32 client = ctx.r3.u32;
  __imp__sub_82446A78(ctx, base);
  SyncGuestEvent(ctx, base, REX_LOAD_U32(client + 84));
}

// FMOD mixes into a short ring that XAudio plays in a loop, and its mixer thread polls the play position
// to see which blocks have been played. XAudio moves that position by one block per request for sound
// (sub_82446970, the render client's callback), which the console makes every 5.33 ms. A host device
// that takes 1024 samples at a time makes four requests at once: the position goes once around the ring
// between two looks, the mixer sees no movement, and every sound runs too slowly. Requests are therefore
// spaced 5 ms apart, at most one of them early, which is still faster than the host takes them.
// DEUSEXHR_AUDIO_PACING=0 in the environment turns it off, for comparison.
REX_EXTERN(__imp__sub_82446970);
REX_HOOK_RAW(sub_82446970) {
  using AudioClock = std::chrono::steady_clock;
  static const bool enabled = [] {
    const char* given = std::getenv("DEUSEXHR_AUDIO_PACING");
    return !given || *given != '0';
  }();
  if (enabled) {
    constexpr auto kSpacing = std::chrono::microseconds(5000);
    static std::mutex lock;
    static std::unordered_map<u32, AudioClock::time_point> due_by_client;
    AudioClock::time_point due;
    const auto now = AudioClock::now();
    {
      std::lock_guard guard(lock);
      AudioClock::time_point& next = due_by_client[ctx.r3.u32];
      next = std::max(next + kSpacing, now - kSpacing);
      due = next;
    }
    if (due > now) std::this_thread::sleep_until(due);
  }
  __imp__sub_82446970(ctx, base);
}

// Data packages arrive through a 1 MB buffer that all open streams share. Its filler copies as much of
// a block as still fits, and when one to three bytes are left it hands over just those. The package
// loader (sub_827A14B8) reads a four-byte version before it looks whether it got a whole header of 32
// bytes, so it took what lay behind the buffer for the version and stopped the game: about one
// Continue in four. A buffer without room for a header now counts as full, which the filler answers by
// taking nothing until the streams have been read. (manifest: 0x8286B6C0, r10 = room, r30 = block)
void DeusexhrStreamRoom(PPCRegister& room, PPCRegister& block) {
  constexpr u32 kPackageHeader = 32;
  if (room.u32 == 0 || room.u32 >= kPackageHeader || block.u32 <= room.u32) return;
  static std::atomic<u32> count{0};
  if (const u32 n = ++count; n <= 3 || n % 100 == 0) {
    REXLOG_INFO("Stream buffer: a block of {} bytes held back, {} left ({} times so far)", block.u32, room.u32, n);
  }
  room.u64 = 0;
}

// The game's own "cannot go on" (format, ...): it writes the message to a buffer and then loops for
// ever, or traps when no debugger is there. On a console nobody sees it, so it goes to the log.
REX_EXTERN(__imp__sub_829B5A90);
REX_HOOK_RAW(sub_829B5A90) {
  const auto text = [&](u32 address) {
    return address >= 0x82000000 && address < 0x84000000
               ? std::string(reinterpret_cast<const char*>(REX_RAW_ADDR(address)))
               : std::string("?");
  };
  REXLOG_ERROR("The game stopped itself: '{}' ({:08X}, {:08X}, {:08X}, {:08X}), called from {:08X}",
               text(ctx.r3.u32), ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32, ctx.lr);
  __imp__sub_829B5A90(ctx, base);
}

// Disc swap. The campaign spans two discs. sub_824AA828 (disc, event, strings) calls XamSwapDisc. A
// console's XAM shows its "insert disc" screen and signals the event once that disc is in the drive.
// ReXGlue's XamSwapDisc is a stub that returns success and never signals it, so the game would wait
// for good.
//
// The port keeps both disc images next to each other: "<name>.iso" (Disc 1) and
// "<name> Disc 2.iso". The app starts from the one given as title.game_root (Disc 1 on the phone).
// The first request for the other disc mounts its image as a second device; each request then points
// game: and d: at the requested disc and signals the event, as XAM would with that disc inserted. The
// first disc stays mounted, so files the game still holds open on it keep working. A request for a
// disc whose image is missing is left pending, as on a console with no disc in the drive, and logged.
namespace {

constexpr std::string_view kOtherDevice = "\\Device\\DeusExOtherDisc";
constexpr std::string_view kDisc2Suffix = " Disc 2";

std::mutex g_disc_mutex;
u32 g_root_disc = 0;     // the disc given as title.game_root; 0 until the first request
u32 g_current_disc = 0;  // the disc game: points at
std::string g_root_device;  // the standard game partition, read from the game: link
std::filesystem::path g_other_image;

// Reads which disc the starting image is from its file name and where the other one is.
bool FindDiscs(rex::kernel::TitleRuntime& runtime) {
  const auto link = runtime.GetFileSystem().FindLink("game:");
  if (!link) {
    REXLOG_ERROR("Disc swap: game: is not linked");
    return false;
  }
  g_root_device = *link;
  const std::filesystem::path root = runtime.GetTitlePaths().game_root.Get();
  const std::string stem = root.stem().string();
  const std::string extension = root.extension().string();
  if (stem.ends_with(kDisc2Suffix)) {
    g_root_disc = 2;
    g_other_image =
        root.parent_path() / (stem.substr(0, stem.size() - kDisc2Suffix.size()) + extension);
  } else {
    g_root_disc = 1;
    g_other_image = root.parent_path() / (stem + std::string(kDisc2Suffix) + extension);
  }
  g_current_disc = g_root_disc;
  REXLOG_INFO("Disc swap: started from Disc {}; Disc {} is '{}'", g_root_disc, 3 - g_root_disc,
              g_other_image.string());
  return true;
}

// Points game: and d: at the device holding the requested disc. Returns false when that disc's
// image is not available.
bool InsertDisc(u32 disc) {
  rex::kernel::TitleRuntime* runtime = REX_RUNTIME();
  if (!runtime || (disc != 1 && disc != 2)) {
    return false;
  }
  rex::filesystem::IFileSystem& files = runtime->GetFileSystem();
  std::lock_guard lock(g_disc_mutex);
  if (!g_root_disc && !FindDiscs(*runtime)) {
    return false;
  }
  if (disc == g_current_disc) {
    return true;
  }
  std::string device = g_root_device;
  if (disc != g_root_disc) {
    const bool mounted = std::ranges::any_of(
        files.GetMounts(), [](const auto& mount) { return mount.path == kOtherDevice; });
    if (!mounted) {
      std::error_code ec;
      if (!std::filesystem::is_regular_file(g_other_image, ec)) {
        REXLOG_ERROR("Disc swap: Disc {} is not available; copy it to '{}'", disc,
                     g_other_image.string());
        return false;
      }
      if (auto result = files.Mount({std::string(kOtherDevice),
                                     rex::filesystem::ProviderType::kDiscImage,
                                     g_other_image,
                                     rex::filesystem::MountFlags::kNone,
                                     {}});
          !result) {
        REXLOG_ERROR("Disc swap: cannot mount '{}': {}", g_other_image.string(),
                     result.error().message);
        return false;
      }
      REXLOG_INFO("Disc swap: mounted '{}'", g_other_image.string());
    }
    device = std::string(kOtherDevice);
  }
  for (const char* link : {"game:", "d:"}) {
    (void)files.Unlink(link);
    if (auto result = files.Link(link, device); !result) {
      REXLOG_ERROR("Disc swap: cannot link {} to {}: {}", link, device, result.error().message);
      return false;
    }
  }
  REXLOG_INFO("Disc swap: Disc {} is now in the drive ({})", disc, device);
  g_current_disc = disc;
  return true;
}

}  // namespace

REX_EXTERN(__imp__NtSetEvent);
REX_EXTERN(__imp__sub_824AA828);
REX_HOOK_RAW(sub_824AA828) {
  const u32 disc = ctx.r3.u32 & 0xFF;
  const u32 event = ctx.r4.u32;
  __imp__sub_824AA828(ctx, base);
  const u32 result = ctx.r3.u32;
  const bool inserted = result == 0 && InsertDisc(disc);
  REXLOG_INFO("XamSwapDisc({}) returned {}; {}", disc, result,
              inserted ? "signalled" : "left pending");
  if (inserted && event != 0) {
    const PPCContext saved = ctx;
    ctx.r3.u64 = event;
    ctx.r4.u64 = 0;  // no previous-state output
    __imp__NtSetEvent(ctx, base);
    ctx = saved;
  }
}

void deusexhr::ResetGameFixes() {
  {
    std::lock_guard guard(g_thread_lock);
    g_started_threads.clear();
  }
  for (auto& time : g_ask_again) {
    time.store(0, std::memory_order_relaxed);
  }
  std::lock_guard guard(g_disc_mutex);
  g_root_disc = 0;
  g_current_disc = 0;
}
