// The Lord of the Rings: The Battle for Middle-earth II, default.xex 0.0.0.6 (title 454107DF, media
// 15EBA2C6). Hooks into the translated code, added as the port needs them.
#include "bfme2_pch.h"

#include <sched.h>
#include <time.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>

#include <rex/kernel/object/kernel_thread.h>
#include <rex/logging/log_category.h>

// The XDK Direct3D library waits for the GPU (fences, ring buffer space, the swap) in four loops that
// start with sub_827ABE50 and then call sub_827ABFD0 after every check that failed. The poll looks for
// a GPU hang and returns 1 to keep waiting; nothing in the loops gives up the processor, so the
// waiting thread would spin a host core. A poll that says "keep waiting" yields during the first
// millisecond of a wait, so short waits end as soon as the GPU catches up, and sleeps 0.1 ms at a
// time after that.
namespace {
using Clock = std::chrono::steady_clock;
thread_local Clock::time_point g_gpu_wait_started;
}  // namespace

REX_EXTERN(__imp__sub_827ABE50);
REX_HOOK_RAW(sub_827ABE50) {
  g_gpu_wait_started = Clock::now();
  __imp__sub_827ABE50(ctx, base);
}

REX_EXTERN(__imp__sub_827ABFD0);
REX_HOOK_RAW(sub_827ABFD0) {
  __imp__sub_827ABFD0(ctx, base);
  if (ctx.r3.u32 == 0) {
    return;
  }
  if (Clock::now() - g_gpu_wait_started < std::chrono::milliseconds(1)) {
    sched_yield();
  } else {
    const timespec pause = {0, 100000};
    nanosleep(&pause, nullptr);
  }
}

// EA's semaphore class (sub_82ACAF10 waits, sub_82ACB040 posts; +0 kernel handle, +4 count, below zero
// by the number of waiting threads, +12 set when only this process uses it). EA's condition variable
// and its sound and streaming jobs are built on it.
//
// The console gives a released semaphore to the thread that has waited longest, as part of the
// release. A host semaphore only wakes that thread, so one that arrives before it has run can take the
// post instead. NCAA Football 14, with a later version of the same class, stayed on a black screen in 5
// of 18 starts on a Mac because of it. So the semaphores of one process are kept here: the threads wait
// in a queue in the order they arrive, a post goes to the first of them, and the count in guest memory
// keeps the game's meaning.
namespace {

struct Waiter {
  std::condition_variable wake;
  bool granted = false;
};

struct SemaphoreShard {
  std::mutex mutex;
  std::deque<std::pair<uint32_t, Waiter*>> waiters;  // guest address of the semaphore, in order
};

SemaphoreShard& ShardFor(uint32_t semaphore) {
  static std::array<SemaphoreShard, 256> shards;
  return shards[(semaphore >> 2 ^ semaphore >> 10) % shards.size()];
}

constexpr uint32_t kWaitForever = 0xFFFFFFFF;
constexpr int64_t kWaitTimedOut = -2;

}  // namespace

REX_EXTERN(sub_82970150);  // the time, in milliseconds, that EA's timeouts are given in
REX_EXTERN(__imp__sub_82ACAF10);
REX_HOOK_RAW(sub_82ACAF10) {
  using rex::kernel::KernelThread;
  const uint32_t semaphore = ctx.r3.u32;
  if (REX_LOAD_U8(semaphore + 12) == 0) {
    __imp__sub_82ACAF10(ctx, base);
    return;
  }
  // The timeout is 0 (do not wait), -1 (for ever) or a point in time.
  uint32_t wait_ms = REX_LOAD_U32(ctx.r4.u32);
  if (wait_ms != 0 && wait_ms != kWaitForever) {
    const uint32_t until = wait_ms;
    const uint64_t return_address = ctx.lr;
    sub_82970150(ctx, base);
    ctx.lr = return_address;
    wait_ms = until > ctx.r3.u32 ? until - ctx.r3.u32 : 0;
  }

  SemaphoreShard& shard = ShardFor(semaphore);
  std::unique_lock lock(shard.mutex);
  auto count = [&] { return static_cast<int32_t>(REX_LOAD_U32(semaphore + 4)); };
  auto add = [&](int32_t change) { REX_STORE_U32(semaphore + 4, count() + change); };
  if (count() > 0) {
    add(-1);
    ctx.r3.s64 = count();
    return;
  }
  if (wait_ms == 0) {
    ctx.r3.s64 = kWaitTimedOut;
    return;
  }
  Waiter self;
  auto enter = [&] { shard.waiters.emplace_back(semaphore, &self); add(-1); };
  auto leave = [&] {
    std::erase_if(shard.waiters, [&](const auto& entry) { return entry.second == &self; });
    add(1);
  };
  enter();
  const auto deadline = Clock::now() + std::chrono::milliseconds(wait_ms);
  while (!self.granted) {
    // In slices, so that closing the title can stop a thread that waits here.
    auto until = Clock::now() + std::chrono::milliseconds(100);
    if (wait_ms != kWaitForever) {
      until = std::min(until, deadline);
    }
    if (self.wake.wait_until(lock, until, [&] { return self.granted; })) {
      break;
    }
    if (wait_ms != kWaitForever && Clock::now() >= deadline) {
      leave();
      ctx.r3.s64 = kWaitTimedOut;
      return;
    }
    if (KernelThread::IsStopPending()) {
      leave();
      lock.unlock();
      KernelThread::CheckStop();  // ends the thread
      lock.lock();
      enter();
    }
  }
  ctx.r3.s64 = std::max(count(), 0);
}

REX_EXTERN(__imp__sub_82ACB040);
REX_HOOK_RAW(sub_82ACB040) {
  const uint32_t semaphore = ctx.r3.u32;
  const int32_t posts = ctx.r4.s32;
  if (posts <= 0 || REX_LOAD_U8(semaphore + 12) == 0) {
    __imp__sub_82ACB040(ctx, base);
    return;
  }
  SemaphoreShard& shard = ShardFor(semaphore);
  std::lock_guard lock(shard.mutex);
  const int32_t count = static_cast<int32_t>(REX_LOAD_U32(semaphore + 4)) + posts;
  REX_STORE_U32(semaphore + 4, count);
  int32_t left = posts;
  for (auto entry = shard.waiters.begin(); left > 0 && entry != shard.waiters.end();) {
    if (entry->first != semaphore) {
      ++entry;
      continue;
    }
    Waiter* next = entry->second;
    entry = shard.waiters.erase(entry);
    next->granted = true;
    next->wake.notify_one();
    --left;
  }
  ctx.r3.s64 = std::max(count, 0);
}

// The main loop holds the game to 30 frames a second by reading the clock and calling Sleep(0) until
// the 33 ms of a frame are over, which keeps a host core busy for the rest of every frame. That one
// call sleeps for half a millisecond instead.
REX_EXTERN(__imp__sub_82799B20);
REX_HOOK_RAW(sub_82799B20) {
  if (ctx.lr == 0x8219E68C && ctx.r3.u32 == 0) {
    const timespec pause = {0, 500000};
    nanosleep(&pause, nullptr);
    return;
  }
  __imp__sub_82799B20(ctx, base);
}

// The audio mixer reads XMA sounds in sub_829CC760, which asks the decoder again and again, without a
// pause, until it has every sample it wants. It expects 512 samples for each XMA frame, but the
// runtime's decoder holds back the end of a frame until the next one arrives, so the first sound on a
// decoder comes out one frame short. When no more data follows, the mixer asks for good: it holds a
// whole core, all sound stops, and the mixer's command queue overruns (see Bfme2MarkSubmitted).
//
// Bfme2XmaShort runs in that loop when a sound has fewer samples than wanted. It starts the decoder
// once more, which decodes on this thread, and if that gives nothing it adds the missing frame as
// silence. Later sounds on the same decoder carry the held samples along, so a decoder is short once.
REX_EXTERN(__imp__XMAEnableContext);
REX_EXTERN(__imp__XMADisableContext);

namespace {

// The mixer's registers are locals of the generated code, so the hook gets the thread's context and
// the memory base from the enclosing function.
thread_local PPCContext* g_mixer_ctx = nullptr;
thread_local uint8_t* g_mixer_base = nullptr;

constexpr uint32_t kBlockBytes = 256;

// First word of an XMA context.
uint32_t BlockCount(uint32_t word) {
  return word >> 22 & 31;
}
uint32_t WriteOffset(uint32_t word) {
  return word >> 27;
}

}  // namespace

REX_EXTERN(__imp__sub_829CC760);
REX_HOOK_RAW(sub_829CC760) {
  g_mixer_ctx = &ctx;
  g_mixer_base = base;
  __imp__sub_829CC760(ctx, base);
}

// stream: the mixer's record of one sound channel pair. have: its decoded bytes. want: samples.
void Bfme2XmaShort(PPCRegister& stream, PPCRegister& have, PPCRegister& want) {
  uint8_t* base = g_mixer_base;
  if (want.s32 <= 0 || !base) {
    return;
  }
  const uint32_t decoder = REX_LOAD_U32(stream.u32);
  const uint32_t xma = REX_LOAD_U32(decoder);
  const uint32_t channels = REX_LOAD_U8(stream.u32 + 12);
  const uint32_t before = REX_LOAD_U32(xma);

  PPCContext call = *g_mixer_ctx;
  call.r3.u64 = xma;
  __imp__XMAEnableContext(call, base);
  // Waits for a decode that another thread may have started.
  call.r3.u64 = xma;
  call.r4.u64 = 1;
  __imp__XMADisableContext(call, base);

  const uint32_t after = REX_LOAD_U32(xma);
  const uint32_t blocks = BlockCount(after);
  if (WriteOffset(after) != WriteOffset(before) || blocks == 0) {
    return;
  }
  // The other thread may have finished between the mixer's look and this one.
  const uint32_t ring_bytes = blocks * kBlockBytes;
  const uint32_t read = REX_LOAD_U32(stream.u32 + 8);
  const uint32_t ready = (WriteOffset(after) * kBlockBytes + ring_bytes - read % ring_bytes) % ring_bytes;
  if (ready != have.u32 % ring_bytes) {
    return;
  }
  const uint32_t frame_blocks = 4 * channels;
  if (ready + frame_blocks * kBlockBytes >= ring_bytes) {
    return;
  }
  const uint32_t ring = REX_LOAD_U32(decoder + 12);
  uint32_t write = WriteOffset(after);
  for (uint32_t i = 0; i < frame_blocks; ++i) {
    for (uint32_t byte = 0; byte < kBlockBytes; byte += 4) {
      REX_STORE_U32(ring + write * kBlockBytes + byte, 0);
    }
    write = (write + 1) % blocks;
  }
  REX_STORE_U32(xma, (after & 0x07FFFFFF) | write << 27);
}

// The mixer thread (sub_829D2690) has two buffers, each with a mark: 1 mixed, 2 handed to XAudio,
// 0 free again. The game hands a buffer over and then stores the 2. When XAudio has run dry, its
// callback (sub_829D2548) can free the buffer before that store, and the 2 replaces the callback's 0:
// the thread then waits for a buffer that was already returned. All sound stops, and nothing empties
// the mixer's command queue any more. The queue (512 KB, filled without a check) runs over into the
// sound objects behind it in well under a minute, and the game crashes in whatever reads them next.
// The mark is stored before the hand-over instead, and the game's store is skipped.
namespace {
uint8_t* g_output_base = nullptr;
}  // namespace

REX_EXTERN(__imp__sub_829D2690);
REX_HOOK_RAW(sub_829D2690) {
  g_output_base = base;
  __imp__sub_829D2690(ctx, base);
}

void Bfme2MarkSubmitted(PPCRegister& output) {
  uint8_t* base = g_output_base;
  const uint32_t buffer = REX_LOAD_U32(output.u32 + 12444);
  REX_STORE_U32(output.u32 + 12632 + buffer * 4, 2);
}

void Bfme2SkipLateMark() {}
