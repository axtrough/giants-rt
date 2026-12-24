// A snapshot of the whole running game (save_state.h).
//
// Why it works: the recompiled code keeps every register in PPCContext and the rest on the game's own stack, in guest memory;
// on the host's stack are only return addresses. All of the game's other threads rest in the same waits at the start of the
// script system's update, in every run (found 2026-12-24: 19 threads, the same calls and stacks in two runs). So memory,
// registers, events, semaphores and open files of then can be laid over a game that is at the same place, and it goes on from there.

#include "hooks/save_state.h"

#define NOMINMAX
#include <windows.h>
#include <compressapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <fstream>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <thread>
#include <vector>

#include <rex/audio/audio_system.h>
#include <rex/audio/xma/decoder.h>
#include <rex/chrono/clock.h>
#include <rex/filesystem/entry.h>
#include <rex/filesystem/vfs.h>
#include <rex/graphics/command_processor.h>
#include <rex/graphics/graphics_system.h>
#include <rex/logging.h>
#include <rex/memory/utils.h>
#include <rex/ppc/context.h>
#include <rex/runtime.h>
#include <rex/system/kernel_state.h>
#include <rex/system/thread_state.h>
#include <rex/system/xevent.h>
#include <rex/system/xfile.h>
#include <rex/system/xmemory.h>
#include <rex/system/xsemaphore.h>
#include <rex/system/xthread.h>
#include <rex/thread.h>
#include <rex/thread/mutex.h>

namespace giantsrecomp {

struct State {
  struct Region {
    uint32_t start, size;         // pages next to each other that are alike
    uint32_t base, whole;         // what they were asked for with
    uint32_t base_protect, protect, state;
    bool operator==(const Region&) const = default;
    bool saved() const {
      constexpr uint32_t kBoth = rex::memory::kMemoryProtectRead | rex::memory::kMemoryProtectWrite;
      return (state & rex::memory::kMemoryAllocationCommit) && (protect & kBoth) == kBoth;
    }
  };
  struct Object {
    uint32_t handle, type;
    uint32_t guest;   // where the game has it, the same in every run; its handle is not
    uint32_t state;   // an event: set or not; a semaphore: its count; a file: what it was opened for; a thread: runs or is over
    uint32_t manual;  // an event: stays set; a file: it is a folder
    uint64_t position;
    std::string path;
  };
  std::vector<Region> regions;
  std::vector<uint8_t> memory;             // of the saved() ones, one after the other
  std::map<uint32_t, PPCContext> threads;  // by where the game has the thread
  std::vector<Object> objects;             // by handle, upwards
  std::vector<uint32_t> registers;
  std::vector<uint8_t> sound;  // XmaDecoder::Save
  uint32_t ring_at = 0;
  uint64_t ticks = 0;
};

namespace {

using Region = State::Region;
using rex::graphics::CommandProcessor;
using rex::system::XEvent;
using rex::system::XFile;
using rex::system::XObject;
using rex::system::XSemaphore;
using rex::system::XThread;
using Clock = std::chrono::steady_clock;

// What the SDK keeps to itself.
struct Processor : CommandProcessor {
  using CommandProcessor::read_ptr_index_;
  using CommandProcessor::write_ptr_index_;
  using CommandProcessor::WriteRegister;
  using CommandProcessor::has_pending_fns_;
  using CommandProcessor::pending_fns_;
  using CommandProcessor::pending_fns_mutex_;
  using CommandProcessor::write_ptr_index_event_;
};
struct Handle : XObject {
  using XObject::GetWaitHandle;
};

rex::graphics::GraphicsSystem* Graphics() {
  return static_cast<rex::graphics::GraphicsSystem*>(rex::system::kernel_state()->emulator()->graphics_system());
}

// CommandProcessor::CallInThread, which is not exported.
void OnGraphicsThread(CommandProcessor& processor, std::function<void()> what) {
  {
    std::lock_guard lock(processor.*(&Processor::pending_fns_mutex_));
    (processor.*(&Processor::pending_fns_)).push(std::move(what));
    (processor.*(&Processor::has_pending_fns_)).store(true, std::memory_order_release);
  }
  (processor.*(&Processor::write_ptr_index_event_))->Set();
}

// The sound, paused for as long as this lives: what asks the game for more of it, and the decoder. Before the kernel's lock:
// they may need that to finish.
struct SoundHeld {
  rex::audio::AudioSystem& system = *static_cast<rex::audio::AudioSystem*>(rex::system::kernel_state()->emulator()->audio_system());
  rex::audio::XmaDecoder& decoder = *system.xma_decoder();
  const bool was = system.is_paused();
  SoundHeld() {
    system.Pause();
    // A thread that was just woken still looks as if it waited. In a state taken then its waking would be lost, and who waits
    // for it would wait forever (the mixer, about every 20th time). With the sound paused only this thread wakes others.
    // shortcut: a computer so busy that a woken thread does not run within this time; a mark in the kernel's waits would tell.
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  ~SoundHeld() {
    if (!was) system.Resume();
  }
};

bool GraphicsDone(CommandProcessor& processor) {
  return processor.*(&Processor::read_ptr_index_) == (processor.*(&Processor::write_ptr_index_)).load();
}

// True once the graphics processor has done all it was given. The game's sync callback may give it more again.
bool GraphicsAtRest(CommandProcessor& processor) {
  const auto until = Clock::now() + std::chrono::milliseconds(200);
  while (!GraphicsDone(processor)) {
    if (Clock::now() > until) return false;
    std::this_thread::yield();
  }
  return true;
}

// The memory the game can write; the rest never changes.
std::vector<Region> Regions() {
  std::vector<Region> regions;
  for (const uint32_t start : {0x00000000u, 0x40000000u, 0x80000000u, 0x90000000u, 0xA0000000u, 0xC0000000u, 0xE0000000u}) {
    auto* heap = rex::system::kernel_memory()->LookupHeap(start);
    if (!heap) continue;
    for (uint64_t at = heap->heap_base(), end = at + heap->heap_size(); at < end;) {
      rex::memory::HeapAllocationInfo info{};
      if (!heap->QueryRegionInfo(uint32_t(at), &info) || !info.region_size) break;
      if (info.state) {
        regions.push_back({info.base_address, info.region_size, info.allocation_base, info.allocation_size, info.allocation_protect,
                           info.protect, info.state});
      }
      at = uint64_t(info.base_address) + info.region_size;
    }
  }
  return regions;
}

// Gives back what the game has asked for since and asks for what it had, at the same places.
bool LayOut(const std::vector<Region>& then) {
  const auto heap = [](const Region& region) { return rex::system::kernel_memory()->LookupHeap(region.start); };
  const auto now = Regions();
  const auto whole = [](const std::vector<Region>& of, const Region& as) {
    return std::ranges::any_of(of, [&](const Region& r) { return r.base == as.base && r.whole == as.whole; });
  };
  bool good = true;
  for (const Region& r : now) {
    if (r.start == r.base && !whole(then, r)) good &= heap(r)->Release(r.base);
  }
  for (const Region& r : then) {
    if (std::ranges::any_of(now, [&](const Region& other) { return other == r; })) continue;
    auto& in = *heap(r);
    if (r.start == r.base && !whole(now, r)) {
      good &= in.AllocFixed(r.base, r.whole, in.page_size(), rex::memory::kMemoryAllocationReserve, r.base_protect);
    }
    if (r.state & rex::memory::kMemoryAllocationCommit) {
      good &= in.AllocFixed(r.start, r.size, in.page_size(), rex::memory::kMemoryAllocationCommit, r.base_protect);
      if (r.protect != r.base_protect) good &= in.Protect(r.start, r.size, r.protect);
    } else {
      good &= in.Decommit(r.start, r.size);
    }
  }
  return good;
}

// Not base + start: from 0xE0000000 up the host has it a page further on.
uint8_t* Host(const Region& region) { return rex::system::kernel_memory()->TranslateVirtual(region.start); }

// By number, not by handle: the game closes the handle of one that runs on.
std::vector<rex::system::object_ref<XThread>> Threads() {
  std::vector<rex::system::object_ref<XThread>> threads;
  for (uint32_t id = 1; id < 1000; ++id) {
    if (auto thread = rex::system::kernel_state()->GetThreadByID(id)) threads.push_back(std::move(thread));
  }
  return threads;
}

constexpr uint32_t kMixerRests = 0x8244870C;  // after its KeWaitForMultipleObjects

// The game's other threads, held still for as long as this lives, and the system's that call into the game (sync, sound).
// Only with the kernel's lock, so that none of them has it.
class Held {
  // Where their calls to wait return to: waits for one, for several, the sound's three.
  static constexpr uint32_t kRests[] = {0x8240BA68, 0x8240B9F4, 0x823E1F74, kMixerRests, 0x8225A8BC};

 public:
  Held() {
    for (const auto& thread : Threads()) {
      if (!thread->is_running() || !thread->thread_state()) continue;
      (thread->is_guest_thread() ? contexts : system_)[thread->guest_object()] = thread->thread_state()->context();
      if (thread.get() != XThread::GetCurrentThread()) handles_.push_back(HANDLE(thread->thread()->native_handle()));
    }
    for (const HANDLE thread : handles_) SuspendThread(thread);
  }
  ~Held() {
    for (const HANDLE thread : handles_) ResumeThread(thread);
  }
  // Nothing if each is in a wait of Windows', so that nothing is half done and no lock is held; otherwise which is not.
  std::string Busy() const {
    for (const auto& [guest, context] : contexts) {
      if (context != XThread::GetCurrentThread()->thread_state()->context() &&
          std::ranges::find(kRests, uint32_t(context->lr)) == std::end(kRests)) {
        return fmt::format("busy: thread {:08X} is at {:08X}", guest, uint32_t(context->lr));
      }
    }
    for (const auto& [guest, context] : system_) {
      if (context->lr) return fmt::format("busy: the system's thread {:08X} is in the game at {:08X}", guest, uint32_t(context->lr));
    }
    static const auto waits = [] {
      std::vector<uint64_t> starts;
      for (const char* name : {"NtWaitForSingleObject", "NtWaitForMultipleObjects", "NtDelayExecution", "NtWaitForAlertByThreadId"}) {
        starts.push_back(uint64_t(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), name)));
      }
      return starts;
    }();
    for (const HANDLE thread : handles_) {
      alignas(16) CONTEXT at = {};
      at.ContextFlags = CONTEXT_CONTROL;
      if (!GetThreadContext(thread, &at)) return fmt::format("busy: no context, error {}", GetLastError());
      if (std::ranges::none_of(waits, [&](uint64_t start) { return start && at.Rip - start < 32; })) {  // the size of such a call
        return fmt::format("busy: a thread runs at {:X}", at.Rip);
      }
    }
    return {};
  }

  std::map<uint32_t, PPCContext*> contexts;  // the game's, by where it has the thread; this one's too

 private:
  std::map<uint32_t, PPCContext*> system_;
  std::vector<HANDLE> handles_;
};

uint32_t Count(XObject& semaphore) {
  uint32_t count = 0;
  auto* handle = (semaphore.*(&Handle::GetWaitHandle))();
  while (rex::thread::Wait(handle, false, std::chrono::milliseconds(0)) == rex::thread::WaitResult::kSuccess) ++count;
  return count;
}

using Live = std::vector<rex::system::object_ref<XObject>>;

// The game's objects, by handle.
Live Objects() {
  Live live;
  for (auto& object : rex::system::kernel_state()->object_table()->GetAllObjects()) {
    if (!object->is_host_object()) live.push_back(object);
  }
  std::ranges::sort(live, {}, [](const auto& object) { return object->handle(); });
  return live;
}

State::Object Described(XObject& object) {
  State::Object known = {object.handle(), uint32_t(object.type()), object.guest_object()};
  if (known.guest) {
    // The game has made another one in the same place since: nobody can ask for this one there any more.
    const auto* header = rex::system::kernel_memory()->TranslateVirtual<rex::system::X_DISPATCH_HEADER*>(known.guest);
    if (header->wait_list_flink == rex::system::kXObjSignature && header->wait_list_blink != known.handle) known.guest = 0;
  }
  if (object.type() == XObject::Type::Event) {
    uint32_t automatic;
    static_cast<XEvent&>(object).Query(&automatic, &known.state);
    known.manual = !automatic;
  } else if (object.type() == XObject::Type::Semaphore) {
    known.state = Count(object);
    if (known.state) static_cast<XSemaphore&>(object).ReleaseSemaphore(int32_t(known.state), nullptr);
  } else if (object.type() == XObject::Type::File) {
    auto& file = static_cast<XFile&>(object);
    known.state = file.file_access();
    known.manual = (file.entry()->attributes() & rex::filesystem::kFileAttributeDirectory) != 0;
    known.position = file.position();
    known.path = file.entry()->absolute_path();
  } else if (object.type() == XObject::Type::Thread) {
    known.state = static_cast<XThread&>(object).is_running();
  }
  return known;
}

// The object here for each one of then; empty and why if there is none. Nothing the game sees changes.
Live Matched(const State& state, const Live& live, const std::map<uint32_t, PPCContext*>& threads, std::string& why) {
  auto* kernel = rex::system::kernel_state();
  std::vector<State::Object> now;
  for (const auto& object : live) now.push_back(Described(*object));
  std::vector<bool> taken(live.size());
  Live matched(state.objects.size());
  const auto take = [&](size_t then, auto&& same) {
    for (size_t i = 0; i < live.size(); ++i) {
      if (taken[i] || now[i].type != state.objects[then].type || !same(now[i])) continue;
      taken[i] = true;
      matched[then] = live[i];
      return true;
    }
    return false;
  };
  // What a thread waits for it waits for on the host as well.
  constexpr uint32_t kWaitsForOne = 0x8240BA68;  // after NtWaitForSingleObjectEx(handle, ...)
  for (const auto& [guest, context] : threads) {
    const PPCContext& then = state.threads.at(guest);
    if (uint32_t(then.lr) != kWaitsForOne) continue;
    for (size_t i = 0; i < state.objects.size(); ++i) {
      if (state.objects[i].handle == then.r3.u32 && !matched[i]) {
        take(i, [&](const State::Object& o) { return o.handle == context->r3.u32; });
      }
    }
  }
  for (size_t i = 0; i < state.objects.size(); ++i) {
    const State::Object& then = state.objects[i];
    if (matched[i]) continue;
    if (then.guest) {
      take(i, [&](const State::Object& o) { return o.guest == then.guest; });
    }
    if (!matched[i] && XObject::Type(then.type) != XObject::Type::Thread) {
      take(i, [&](const State::Object& o) {
        return !o.guest && !then.guest && (o.path == then.path) && (XObject::Type(then.type) != XObject::Type::Event || o.manual == then.manual);
      });
    }
    if (matched[i]) continue;
    if (XObject::Type(then.type) == XObject::Type::Thread && !then.state) {
      // It was over and the game had only not closed its handle yet: to wait for it is all that is left to do.
      auto* over = new XEvent(kernel);
      over->Initialize(true, true);
      matched[i] = rex::system::retain_object<XObject>(over);
    } else if (XObject::Type(then.type) == XObject::Type::Event && then.guest >> 28 != 3) {
      // Not one of the system's own (at 0x3...): the game finds it by the handle in its memory.
      auto* event = new XEvent(kernel);
      event->Initialize(then.manual, then.state);
      matched[i] = rex::system::retain_object<XObject>(event);
    } else if (XObject::Type(then.type) == XObject::Type::File) {
      rex::filesystem::File* file = nullptr;
      rex::filesystem::FileAction action;
      if (kernel->file_system()->OpenFile(nullptr, then.path, rex::filesystem::FileDisposition::kOpen, then.state, then.manual,
                                          false, &file, &action) != 0) {
        why = "cannot open " + then.path;
        return {};
      }
      // shortcut: taken for one that is waited for; the game opens its archives so.
      matched[i] = rex::system::retain_object<XObject>(new XFile(kernel, file, true));
    } else {
      why = fmt::format("nothing here for {:08X}, kind {}, at {:08X}", then.handle, then.type, then.guest);
      return {};
    }
  }
  return matched;
}

}  // namespace

std::string TakeState(uint8_t* base, std::shared_ptr<const State>& taken) {
  auto& graphics = *Graphics();
  auto& processor = *graphics.command_processor();
  if (!GraphicsAtRest(processor)) return "busy: the graphics";
  const auto begin = Clock::now();
  auto state = std::make_shared<State>();
  state->regions = Regions();
  size_t size = 0;
  for (const Region& region : state->regions) size += region.saved() ? region.size : 0;
  static std::vector<uint8_t> memory;  // kept from one try to the next
  memory.resize(size);
  {
    const SoundHeld sound;
    // Nothing slow between these two: a thread that wakes meanwhile stops at the lock, not in its wait.
    auto lock = rex::thread::global_critical_region::AcquireDirect();
    const Held held;
    if (std::string busy = held.Busy(); !busy.empty()) return busy;
    if (!GraphicsDone(processor)) return "busy: the graphics again";
    size_t at = 0;
    for (const Region& region : state->regions) {
      if (!region.saved()) continue;
      std::memcpy(memory.data() + at, Host(region), region.size);
      at += region.size;
    }
    for (const auto& [guest, context] : held.contexts) state->threads.emplace(guest, *context);
    for (const auto& object : Objects()) state->objects.push_back(Described(*object));
    const auto& registers = graphics.register_file()->values;
    state->registers.assign(std::begin(registers), std::end(registers));
    state->ring_at = processor.*(&Processor::read_ptr_index_);
    state->sound = sound.decoder.Save();
    state->ticks = rex::chrono::Clock::QueryGuestTickCount();
  }
  state->memory = std::move(memory);
  memory = {};
  REXLOG_INFO("Save state: took {} MB in {} regions, {} threads, {} objects in {} ms", size >> 20, state->regions.size(),
              state->threads.size(), state->objects.size(),
              std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - begin).count());
  taken = std::move(state);
  return {};
}

std::string RestoreState(uint8_t* base, const State& state) {
  auto* kernel = rex::system::kernel_state();
  auto& graphics = *Graphics();
  auto& processor = *graphics.command_processor();
  if (!GraphicsAtRest(processor)) return "busy: the graphics";
  const auto begin = Clock::now();
  // Everything is looked at before anything is changed.
  size_t changed = 0;
  {
    const SoundHeld sound;
    auto lock = rex::thread::global_critical_region::AcquireDirect();
    const Held held;
    if (std::string busy = held.Busy(); !busy.empty()) return busy;
    if (!GraphicsDone(processor)) return "busy: the graphics again";
    for (const auto& [guest, context] : held.contexts) {
      const auto then = state.threads.find(guest);
      if (then == state.threads.end()) return fmt::format("busy: thread {:08X} was not there", guest);
      if (then->second.r1.u32 != context->r1.u32 || then->second.lr != context->lr) {
        return fmt::format("busy: thread {:08X} is at {:08X} {:08X}, was at {:08X} {:08X}", guest, uint32_t(context->lr),
                           context->r1.u32, uint32_t(then->second.lr), then->second.r1.u32);
      }
    }
    if (held.contexts.size() != state.threads.size()) return "busy: a thread is missing";
    Live live = Objects();
    std::string why;
    const Live matched = Matched(state, live, held.contexts, why);
    if (!why.empty()) return why;
    if (!sound.decoder.Restore(state.sound)) return "the sound does not fit";

    // From here on there is no way back. What was made anew above has written to memory; so memory comes after it. So does the
    // end of what is not needed any more: it gives its own memory back.
    auto& table = *kernel->object_table();
    for (const auto& object : Objects()) {
      for (const uint32_t handle : std::vector<uint32_t>(object->handles())) table.RemoveHandle(handle);
    }
    live.clear();
    if (!LayOut(state.regions)) REXLOG_ERROR("Save state: the memory is not laid out as it was");
    for (size_t i = 0; i < matched.size(); ++i) {
      const State::Object& then = state.objects[i];
      XObject& object = *matched[i];
      table.RestoreHandle(then.handle, &object);
      table.RetainHandle(then.handle);
      object.handles().push_back(then.handle);
      if (object.type() == XObject::Type::Semaphore) {
        Count(object);
        if (then.state) static_cast<XSemaphore&>(object).ReleaseSemaphore(int32_t(then.state), nullptr);
      } else if (object.type() == XObject::Type::Event) {
        if (then.state) static_cast<XEvent&>(object).Set(0, false);
        else static_cast<XEvent&>(object).Reset();
      } else if (object.type() == XObject::Type::File) {
        static_cast<XFile&>(object).set_position(then.position);
      }
    }
    constexpr uint32_t kPage = 4096;
    size_t at = 0;
    for (const Region& region : state.regions) {
      if (!region.saved()) continue;
      for (uint32_t offset = 0; offset < region.size; offset += kPage, at += kPage) {
        uint8_t* to = Host(region) + offset;
        if (!std::memcmp(to, state.memory.data() + at, kPage)) continue;
        std::memcpy(to, state.memory.data() + at, kPage);  // as the game writes: who watches the page hears of it
        ++changed;
      }
    }
    for (const auto& [guest, context] : held.contexts) {
      *context = state.threads.at(guest);
      // The mixer waits as long as it was told to before, perhaps for ever, and not as long as it would have then. Its third
      // event only makes it count again what is wanted.
      if (uint32_t(context->lr) != kMixerRests) continue;
      const uint32_t wanted = rex::memory::load_and_swap<uint32_t>(rex::system::kernel_memory()->TranslateVirtual(context->r1.u32 + 96 + 8));
      const auto event = std::ranges::find_if(matched, [&](const auto& o) { return o->type() == XObject::Type::Event && o->guest_object() == wanted; });
      if (event != matched.end()) static_cast<XEvent&>(**event).Set(0, false);
      else REXLOG_WARN("Save state: the mixer's event {:08X} is not there", wanted);
    }
    processor.*(&Processor::read_ptr_index_) = state.ring_at;
    processor.*(&Processor::write_ptr_index_) = state.ring_at;
    if (const uint64_t now = rex::chrono::Clock::QueryGuestTickCount(); now < state.ticks) {
      rex::chrono::Clock::AdvanceGuestTickCount(state.ticks - now);
    }
  }
  // What the game last told the graphics processor: it only tells it again what it takes for changed.
  std::promise<void> done;
  OnGraphicsThread(processor, [&] {
    for (const auto& [first, last] : {std::pair{0x2000u, 0x3000u}, std::pair{0x4000u, 0x5000u}}) {
      for (uint32_t i = first; i < last; ++i) {
        if (graphics.register_file()->values[i] != state.registers[i]) {
          (processor.*(&Processor::WriteRegister))(i, state.registers[i]);
        }
      }
    }
    done.set_value();
  });
  done.get_future().wait();
  REXLOG_INFO("Save state: back, {} MB changed, in {} ms", changed * 4096 >> 20,
              std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - begin).count());
  return {};
}

namespace {

// The file: kMagic, then numbers and blocks as they come; memory in pieces, each packed for itself.
constexpr uint64_t kMagic = 0x3530455441545347;  // "GSTATE05"; another number whenever what follows changes
constexpr size_t kPiece = 1 << 20;

template <typename T>
void Put(std::ofstream& to, const T& value) {
  to.write(reinterpret_cast<const char*>(&value), sizeof(value));
}
template <typename T>
bool Get(std::ifstream& from, T& value) {
  return bool(from.read(reinterpret_cast<char*>(&value), sizeof(value)));
}
template <typename T>
void PutAll(std::ofstream& to, const std::vector<T>& values) {
  Put(to, uint32_t(values.size()));
  to.write(reinterpret_cast<const char*>(values.data()), std::streamsize(values.size() * sizeof(T)));
}
template <typename T>
bool GetAll(std::ifstream& from, std::vector<T>& values, uint32_t most) {
  uint32_t count = 0;
  if (!Get(from, count) || count > most) return false;
  values.resize(count);
  return bool(from.read(reinterpret_cast<char*>(values.data()), std::streamsize(count * sizeof(T))));
}

// Runs what(i) for each piece on a few threads that give way to the game.
void ForPieces(size_t count, const std::function<void(size_t)>& what) {
  std::atomic<size_t> next = 0;
  std::vector<std::jthread> workers;
  for (int i = 0; i < 4; ++i) {
    workers.emplace_back([&] {
      SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
      for (size_t piece; (piece = next++) < count;) what(piece);
    });
  }
}

}  // namespace

bool WriteState(const State& state, const std::filesystem::path& path) {
  const size_t count = (state.memory.size() + kPiece - 1) / kPiece;
  std::vector<std::vector<uint8_t>> packed(count);
  std::atomic<bool> good = true;
  ForPieces(count, [&](size_t i) {
    const size_t at = i * kPiece, size = std::min(kPiece, state.memory.size() - at);
    COMPRESSOR_HANDLE with = nullptr;
    packed[i].resize(size + 4096);
    SIZE_T made = 0;
    if (!CreateCompressor(COMPRESS_ALGORITHM_XPRESS, nullptr, &with) ||
        !Compress(with, state.memory.data() + at, size, packed[i].data(), packed[i].size(), &made)) {
      good = false;
    }
    if (with) CloseCompressor(with);
    packed[i].resize(made);
  });
  if (!good) return false;
  // Beside it first: a full disk or a crash leaves the save that was there.
  std::filesystem::path beside = path;
  beside += ".new";
  {
    std::ofstream to(beside, std::ios::binary);
    Put(to, kMagic);
    Put(to, uint32_t(sizeof(PPCContext)));
    PutAll(to, state.regions);
    PutAll(to, state.registers);
    PutAll(to, state.sound);
    Put(to, state.ring_at);
    Put(to, state.ticks);
    Put(to, uint32_t(state.threads.size()));
    for (const auto& [guest, context] : state.threads) {
      Put(to, guest);
      Put(to, context);
    }
    Put(to, uint32_t(state.objects.size()));
    for (const State::Object& o : state.objects) {
      for (const uint32_t value : {o.handle, o.type, o.guest, o.state, o.manual}) Put(to, value);
      Put(to, o.position);
      PutAll(to, std::vector<char>(o.path.begin(), o.path.end()));
    }
    Put(to, uint64_t(state.memory.size()));
    for (const auto& piece : packed) PutAll(to, piece);
    Put(to, kMagic);  // the end is there
    if (!to.flush()) good = false;
  }
  std::error_code ec;
  if (good) std::filesystem::rename(beside, path, ec);
  if (!good || ec) {
    std::filesystem::remove(beside, ec);
    return false;
  }
  return true;
}

std::shared_ptr<const State> ReadState(const std::filesystem::path& path) {
  std::ifstream from(path, std::ios::binary);
  auto state = std::make_shared<State>();
  uint64_t magic = 0, size = 0;
  uint32_t context_size = 0, count = 0;
  if (!Get(from, magic) || magic != kMagic || !Get(from, context_size) || context_size != sizeof(PPCContext) ||
      !GetAll(from, state->regions, 1 << 20) || !GetAll(from, state->registers, 1 << 20) ||
      !GetAll(from, state->sound, 1 << 26) || !Get(from, state->ring_at) ||
      !Get(from, state->ticks) || !Get(from, count) || count > 1000) {
    return nullptr;
  }
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t guest = 0;
    PPCContext context;
    if (!Get(from, guest) || !Get(from, context)) return nullptr;
    state->threads.emplace(guest, context);
  }
  if (!Get(from, count) || count > 100000) return nullptr;
  for (uint32_t i = 0; i < count; ++i) {
    State::Object o = {};
    std::vector<char> name;
    if (!Get(from, o.handle) || !Get(from, o.type) || !Get(from, o.guest) || !Get(from, o.state) || !Get(from, o.manual) ||
        !Get(from, o.position) || !GetAll(from, name, 4096)) {
      return nullptr;
    }
    o.path.assign(name.begin(), name.end());
    state->objects.push_back(std::move(o));
  }
  uint64_t all = 0;
  for (const Region& region : state->regions) all += region.saved() ? region.size : 0;
  if (!Get(from, size) || size != all || size > (uint64_t(1) << 32)) return nullptr;
  std::vector<std::vector<uint8_t>> packed((size + kPiece - 1) / kPiece);
  for (auto& piece : packed) {
    if (!GetAll(from, piece, uint32_t(kPiece + 4096))) return nullptr;
  }
  if (!Get(from, magic) || magic != kMagic) return nullptr;
  state->memory.resize(size);
  std::atomic<bool> good = true;
  ForPieces(packed.size(), [&](size_t i) {
    const size_t at = i * kPiece, length = std::min<size_t>(kPiece, size - at);
    DECOMPRESSOR_HANDLE with = nullptr;
    SIZE_T made = 0;
    if (!CreateDecompressor(COMPRESS_ALGORITHM_XPRESS, nullptr, &with) ||
        !Decompress(with, packed[i].data(), packed[i].size(), state->memory.data() + at, length, &made) || made != length) {
      good = false;
    }
    if (with) CloseDecompressor(with);
  });
  if (!good) return nullptr;
  return state;
}

}  // namespace giantsrecomp
