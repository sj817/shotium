// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "shot/shot_runtime.h"

#include <array>
#include <cstdlib>
#include <deque>
#include <functional>
#include <tuple>
#include <utility>

#include "base/base_paths.h"
#include "base/files/file_path.h"
#include "base/functional/bind.h"
#include "base/logging.h"
#include "base/time/time.h"
#include "base/i18n/icu_util.h"
#include "base/i18n/rtl.h"
#include "base/location.h"
#include "base/memory/discardable_memory_allocator.h"
#include "base/memory_coordinator/memory_consumer.h"
#include "base/memory/ref_counted.h"
#include "base/message_loop/message_pump.h"
#include "base/message_loop/message_pump_type.h"
#include "base/observer_list.h"
#include "base/path_service.h"
#include "base/synchronization/condition_variable.h"
#include "base/synchronization/lock.h"
#include "base/thread_annotations.h"
#include "base/task/thread_pool.h"
#include "base/task/thread_pool/thread_pool_instance.h"
#include "build/build_config.h"
#include "components/discardable_memory/service/discardable_shared_memory_manager.h"
#include "mojo/core/embedder/embedder.h"
#include "mojo/public/cpp/bindings/binder_map.h"
#include "partition_alloc/buildflags.h"
#include "partition_alloc/memory_reclaimer.h"
#include "partition_alloc/partition_alloc_config.h"
#include "partition_alloc/partition_alloc_constants.h"
#include "partition_alloc/shim/allocator_shim.h"
#include "partition_alloc/shim/allocator_shim_default_dispatch_to_partition_alloc.h"
#include "partition_alloc/tagging.h"
#include "partition_alloc/thread_cache.h"
#include "shot/shot_platform.h"
#include "shot/shot_profile.h"
#include "shot/shot_renderer.h"
#include "shot/shot_resources.h"
#include "third_party/blink/public/platform/web_runtime_features.h"
#include "skia/ext/font_utils.h"
#include "skia/ext/legacy_display_globals.h"
#include "third_party/blink/public/platform/platform.h"
#include "third_party/blink/public/platform/scheduler/web_thread_scheduler.h"
#include "third_party/blink/public/web/blink.h"
#include "third_party/blink/renderer/platform/fonts/font_custom_platform_data.h"
#include "third_party/blink/public/platform/web_font_render_style.h"
#include "third_party/blink/renderer/platform/heap/thread_state.h"
#include "third_party/skia/include/core/SkExecutor.h"
#include "third_party/skia/include/core/SkGraphics.h"
#include "ui/base/l10n/l10n_util.h"
#include "ui/base/resource/resource_bundle.h"
#include "ui/base/resource/resource_scale_factor.h"
#include "ui/base/ui_base_paths.h"

#if BUILDFLAG(IS_WIN)
#include <dwrite.h>
#include <windows.h>
#include <wrl/client.h>

#include <string_view>

#include "shot/shot_font_manager.h"
#include "third_party/skia/include/core/SkFontMgr.h"
#include "third_party/blink/public/web/win/web_font_rendering.h"
#include "third_party/skia/include/ports/SkTypeface_win.h"
#endif

#if BUILDFLAG(IS_ASMJS)
#include "base/memory/discardable_memory.h"
#include "base/memory/raw_ptr.h"
#include "base/task/single_thread_task_runner.h"
#include "shot/shot_wasm_fonts.h"
#include "third_party/skia/include/core/SkFontTypes.h"
#endif

namespace shot {

namespace {

// Sends Skia's independent scanlines to Shot's existing worker pool. The
// rendering thread borrows from the same queue while it waits, so the pool's
// three-worker cap gives a large blur four-way parallelism without creating a
// second set of threads in every CLI process or Node worker.
//
// Skia's own multi-threaded executor posts one pool task per work item and
// has the waiting thread spin on borrow() until its group is done. Two things
// are different here. A pool task drains the queue rather than taking one
// item, and no more of them are posted than there are items or workers -- so
// when the caller borrows an item, the task that was posted for it does not
// wake a worker to find nothing. And a borrow that finds the queue empty
// while items are still running waits for one of them to finish instead of
// returning at once, which is what turns SkTaskGroup::wait()'s spin -- a
// core burning lock/unlock until the last worker is done -- into a wait.
class ShotSkiaExecutor final : public SkExecutor {
 public:
  ShotSkiaExecutor() : state_(base::MakeRefCounted<State>()) {}
  ~ShotSkiaExecutor() override = default;

  void add(std::function<void()> work) override {
    if (state_->Add(std::move(work))) {
      base::ThreadPool::PostTask(
          FROM_HERE, {base::TaskPriority::USER_BLOCKING},
          base::BindOnce([](scoped_refptr<State> state) { state->Drain(); },
                         state_));
    }
  }

  void add(std::function<void()> work, int /*work_list*/) override {
    add(std::move(work));
  }

  void borrow() override { state_->Borrow(); }

 private:
  class State : public base::RefCountedThreadSafe<State> {
   public:
    // Queues `work`; returns whether a pool task should be posted for it.
    // At most one per item and never more than the pool has workers: the
    // rest would find the queue drained by the tasks ahead of them.
    bool Add(std::function<void()> work) {
      base::AutoLock lock(lock_);
      work_.push_back(std::move(work));
      if (drainers_ < kMaxDrainers && drainers_ < work_.size()) {
        ++drainers_;
        return true;
      }
      return false;
    }

    // A pool task: runs items until the queue is empty.
    void Drain() {
      base::AutoLock lock(lock_);
      while (!work_.empty()) {
        RunFrontLocked();
      }
      --drainers_;
    }

    // The waiting thread's turn: one item if there is one, otherwise a wait
    // for the items in flight, so that a group's wait() loop sleeps rather
    // than spins. Returns as soon as something has changed; the caller
    // re-checks its own condition.
    void Borrow() {
      base::AutoLock lock(lock_);
      if (!work_.empty()) {
        RunFrontLocked();
        return;
      }
      if (running_ > 0) {
        finished_.Wait();
      }
    }

   private:
    friend class base::RefCountedThreadSafe<State>;
    ~State() = default;

    // Pops and runs the front item with the lock released around the work.
    void RunFrontLocked() EXCLUSIVE_LOCKS_REQUIRED(lock_) {
      std::function<void()> work = std::move(work_.front());
      work_.pop_front();
      ++running_;
      {
        base::AutoUnlock unlock(lock_);
        work();
      }
      --running_;
      finished_.Broadcast();
    }

    // The pool's foreground cap; see kMaxUnblockedTasks below.
    static constexpr size_t kMaxDrainers = 3;

    base::Lock lock_;
    base::ConditionVariable finished_{&lock_};
    std::deque<std::function<void()>> work_ GUARDED_BY(lock_);
    size_t drainers_ GUARDED_BY(lock_) = 0;
    size_t running_ GUARDED_BY(lock_) = 0;
  };

  scoped_refptr<State> state_;
};

#if BUILDFLAG(IS_ASMJS)
// Discardable memory that is never discarded.
//
// The manager the other platforms use maps its segments from a file, and an
// Emscripten file mapping is a private copy. Linear memory cannot be handed
// back to anything in any case, so a purge would achieve nothing; Skia's
// caches are bounded by the byte limits set below.
class HeapDiscardableMemory final : public base::DiscardableMemory {
 public:
  HeapDiscardableMemory(size_t size, size_t* allocated)
      : data_(std::make_unique_for_overwrite<uint8_t[]>(size)),
        size_(size),
        allocated_(allocated) {
    *allocated_ += size_;
  }
  ~HeapDiscardableMemory() override { *allocated_ -= size_; }

  // base::DiscardableMemory:
  bool Lock() override { return true; }
  void Unlock() override {}
  void* data() const override { return data_.get(); }
  void DiscardForTesting() override {}
  base::trace_event::MemoryAllocatorDump* CreateMemoryAllocatorDump(
      const char* name,
      base::trace_event::ProcessMemoryDump* pmd) const override {
    return nullptr;
  }

 private:
  const std::unique_ptr<uint8_t[]> data_;
  const size_t size_;
  const raw_ptr<size_t> allocated_;
};

class HeapDiscardableMemoryAllocator final
    : public base::DiscardableMemoryAllocator {
 public:
  // base::DiscardableMemoryAllocator:
  std::unique_ptr<base::DiscardableMemory> AllocateLockedDiscardableMemory(
      size_t size) override {
    return std::make_unique<HeapDiscardableMemory>(size, &allocated_);
  }
  size_t GetBytesAllocated() const override { return allocated_; }
  void ReleaseFreeMemory() override {}

 private:
  size_t allocated_ = 0;
};
#endif  // BUILDFLAG(IS_ASMJS)

#if !BUILDFLAG(IS_MAC)
// Text is drawn the same way on every platform but macOS, where CoreText draws
// it and Blink has no WebFontRenderStyle to set. The typefaces are Fontations
// everywhere else -- shot_font_manager.h on Windows, the host's fonts in
// WebAssembly, fontconfig's files on Linux -- and these are the settings for
// all of them, rather than what a host's fontconfig or ClearType configuration
// says: grayscale antialiasing, glyphs at subpixel positions, advances and
// outlines unhinted.
//
// Unhinted because hinting is the part that differs: normal or full hinting
// changes advances, so a line wrapped differently than under DirectWrite, and
// slight hinting moved no measurement this setting does not already meet.
// The contrast and gamma below are what keep that from looking faded.
void SetTextRenderStyle() {
  blink::WebFontRenderStyle::SetAntiAlias(true);
  blink::WebFontRenderStyle::SetSubpixelRendering(false);
  blink::WebFontRenderStyle::SetSubpixelPositioning(true);
  blink::WebFontRenderStyle::SetHinting(SkFontHinting::kNone);
  blink::WebFontRenderStyle::SetAutoHint(false);
  blink::WebFontRenderStyle::SetUseBitmaps(true);
}
#endif  // !BUILDFLAG(IS_MAC)

// The mask gamma glyph coverage goes through, named here rather than taken
// from skia/BUILD.gn, which gives every platform a different pair and
// WebAssembly none. Contrast 1 and a 1.8 exponent put as much ink on the page
// as DirectWrite did before Windows text moved to Fontations: 99.9% of it over
// serif, sans-serif, monospace and CJK lines at 12 to 28px. Linux's own pair
// (0.2, 1.2) left text at 95% and Skia's default at 81%.
//
// Not on macOS: those numbers are for Fontations' coverage, and CoreText draws
// there. It keeps the pair skia/BUILD.gn chose for it.
#if BUILDFLAG(IS_MAC)
constexpr float kTextContrast = SK_GAMMA_CONTRAST;
constexpr float kTextGamma = SK_GAMMA_EXPONENT;
#else
constexpr float kTextContrast = 1.0f;
constexpr float kTextGamma = 1.8f;
#endif

}  // namespace

class ShotRuntime::MemoryConsumerRegistry : public base::MemoryConsumerRegistry {
 public:
  MemoryConsumerRegistry() = default;
  ~MemoryConsumerRegistry() override { NotifyDestruction(); }

  // Every consumer that has registered, told to drop what it is holding above
  // its limit. This is the other half of the contract: a coordinator would
  // decide when, and in a process with no coordinator ShotRuntime decides --
  // when the request queue has been empty long enough to say so.
  void ReleaseMemory() {
    for (base::MemoryConsumer& consumer : memory_consumers_) {
      NotifyReleaseMemory(&consumer);
    }
  }

 private:
  // base::MemoryConsumerRegistry:
  void OnMemoryConsumerAdded(uint32_t consumer_id,
                             std::string_view consumer_name,
                             base::MemoryConsumerTraits traits,
                             base::MemoryConsumer* consumer) override {
    memory_consumers_.AddObserver(consumer);
  }
  void OnMemoryConsumerRemoved(uint32_t consumer_id,
                               base::MemoryConsumer* consumer) override {
    memory_consumers_.RemoveObserver(consumer);
  }

  base::ObserverList<base::MemoryConsumer> memory_consumers_;
};

ShotRuntime::ShotRuntime() = default;

ShotRuntime::~ShotRuntime() {
  // SkExecutor does not take ownership of its default. Restore the process-wide
  // pointer before the member backing our replacement is destroyed.
  SkExecutor::SetDefault(previous_skia_executor_);

  // The allocator instance points at a member that is about to go away, and a
  // dangling one would be read by anything that outlives this object.
  base::DiscardableMemoryAllocator::SetInstance(nullptr);
}

// static
base::expected<std::unique_ptr<ShotRuntime>, std::string> ShotRuntime::Create(
    const NetworkConfig& network_config) {
  // Can't use make_unique: the constructor is private.
  std::unique_ptr<ShotRuntime> runtime(new ShotRuntime());
  // SHOT_PROFILE=1 prints how long each step below took, which is how a slow
  // start is attributed rather than guessed at.
  ProfileStages stages("runtime");

  // PartitionAlloc's per-thread cache. The allocator shim builds its
  // partition with the cache off and leaves turning it on to the embedder:
  // chrome does it in PartitionAllocSupport once its feature list is up, and
  // for a renderer raises the largest cached size to 32 KB. Nothing did it
  // here, so every allocation past the smallest buckets took the partition's
  // one lock. On one thread that is a slower malloc; on the raster threads it
  // is contention. On a page of blurred shadows and dashed borders -- each a
  // path rastered into a mask, each mask tens of KB allocated and freed --
  // three strips on three threads took 11.5 ms against 10.6 ms for the page
  // rastered whole on one, the heaviest strip 12 ms; with the cache on, the
  // three took 9.2 ms and that strip 9.5. Simple pages gain a third.
  //
  // The partition the shim starts with has no thread cache slot, so it is
  // replaced first, the way chrome's ReconfigureEarlyish and
  // ReconfigureAfterFeatureListInit do it between them: the reclaimer told
  // about the first partition, a fresh one configured with nothing chrome
  // would turn on by a feature -- no BackupRefPtr (this build has none), no
  // memory tagging, no quarantine -- and the cache enabled on that. What was
  // allocated before this stays where it is and is freed through the
  // partition it came from.
  //
  // Once per process, not per runtime: an engine is torn down and created
  // again by a restart, and the partition CHECKs a second enabling. The
  // caches are created lazily, on a thread's first allocation after this, so
  // it covers the raster threads whenever they are started.
  static const bool thread_cache_enabled = [] {
#if PA_BUILDFLAG(USE_PARTITION_ALLOC_AS_MALLOC) && \
    PA_CONFIG(THREAD_CACHE_SUPPORTED)
    allocator_shim::EnablePartitionAllocMemoryReclaimer();
    allocator_shim::ConfigurePartitions(
        allocator_shim::EnableBrp(false), /*brp_extra_extras_size=*/0,
        allocator_shim::EnableMemoryTagging(false),
        ::partition_alloc::TagViolationReportingMode::kUndefined,
        allocator_shim::BucketDistribution::kNeutral,
        ::partition_alloc::internal::SchedulerLoopQuarantineConfig(),
        ::partition_alloc::internal::SchedulerLoopQuarantineConfig(),
        ::partition_alloc::internal::SchedulerLoopQuarantineConfig(),
        allocator_shim::EventuallyZeroFreedMemory(false),
        allocator_shim::EnableTighterAlignedAllocBound(false));
    for (size_t partition_index = 0;
         partition_index < allocator_shim::kNumPartitions; ++partition_index) {
      allocator_shim::internal::PartitionAllocMalloc::Allocator(partition_index)
          ->EnableThreadCacheIfSupported();
    }
    ::partition_alloc::ThreadCache::SetLargestCachedSize(
        ::partition_alloc::kThreadCacheLargeSizeThreshold);
    return true;
#else
    return false;
#endif
  }();
  std::ignore = thread_cache_enabled;
  stages.Mark("allocator");

  // Select the CPU raster and blit routines before any Skia work or worker
  // threads. The x86 pipeline keeps the baseline floating-point rounding.
  SkGraphics::Init();

  // ICU first: WTF's string and text code assumes it during static
  // initialisation of blink.
  if (!base::i18n::InitializeICU()) {
    return base::unexpected("could not initialize ICU");
  }
  // The locale ShotPlatform::DefaultLocale() reports, not the host's. Blink
  // takes ICU's default as the system locale, and that decides which font a
  // Han character with no language falls back to: left to the host, the same
  // page drew its CJK text in different fonts on a Chinese and an English
  // Windows, and in WebAssembly by the browser's language.
  base::i18n::SetICUDefaultLocale("en-US");
  stages.Mark("icu");

  // The packed resources hold blink's user-agent stylesheet, which
  // ShotPlatform::GetDataResourceString hands back. They are compiled in; see
  // shot_resources.h for why they are not files.
  //
  // This is what InitSharedInstanceWithPakPath() did with a path, which has no
  // buffer equivalent: the strings pack as the locale pack and as a resource
  // pack at the first supported scale, the data pack after it, and ICU's
  // application locale settled since LoadLocaleResources() never runs.
  ui::RegisterPathProvider();
  // GetApplicationLocale() below asks whether a locale pack exists, which
  // looks the path up through ui::DIR_LOCALES, and ui's provider creates that
  // directory as it answers. That left an empty `locales` beside every
  // binary, and for the addon and the shared library on Linux beside the
  // host's executable, since DIR_MODULE resolves through /proc/self/exe. The
  // same path, overridden without creating it: no pack is shipped there, so
  // the lookup answers exactly as before and the filesystem is not touched.
  base::FilePath assets;
  if (base::PathService::Get(base::DIR_ASSETS, &assets) &&
      assets.IsAbsolute()) {
    base::PathService::OverrideAndCreateIfNeeded(
        ui::DIR_LOCALES, assets.Append(FILE_PATH_LITERAL("locales")),
        /*is_absolute=*/true, /*create=*/false);
  }
  ui::ResourceBundle::InitSharedInstanceWithBuffer(shot::ShotStringsPak(),
                                                   ui::kScaleFactorNone);
  ui::ResourceBundle& resources = ui::ResourceBundle::GetSharedInstance();
  resources.AddDataPackFromBuffer(shot::ShotStringsPak(),
                                  ui::GetSupportedResourceScaleFactors()[0]);
  resources.AddDataPackFromBuffer(shot::ShotDataPak(), ui::kScaleFactorNone);
  l10n_util::GetApplicationLocale(std::string());
  stages.Mark("resources");

  // The thread pool. base::ThreadPool::PostTask DCHECKs on an instance, and the
  // first caller is DiscardableSharedMemoryManager, which does its accounting
  // and purging on a sequenced task runner rather than on the thread that
  // allocates. Blink's own workers -- image decoding, font loading, raster --
  // come from here too.
  //
  // Not CreateAndStartWithDefaultParams, which is what every other chromium
  // process calls: it sizes the pool at `cores - 1`, on the stated assumption
  // that the process should use the whole machine. A shot worker is the one
  // case where that assumption is wrong in both directions. It renders one
  // document at a time on this thread, so it never has `cores - 1` unblocked
  // tasks to run; and it is one of N sibling processes, so a pool that helps
  // itself to the machine is N pools all doing it at once.
  //
  // kMaxUnblockedTasks is upstream's own floor -- max(3, cores - 1) -- which
  // is the number a two-core machine gets today, and is enough for the widest
  // thing a capture actually fans out: decoding the images on one page. Warm
  // per-shot time does not move.
  //
  // What it does not do is make the process smaller, which is what it was
  // first tried for. A worker holds 32 threads on a 32-core host either way:
  // capping this took ThreadPoolForegroundWorker from as many as 31 down to
  // three, and 25 of the remaining threads turn out to belong to Windows
  // rather than to anything chromium started. The reason to cap it is
  // oversubscription, not bytes.
#if BUILDFLAG(IS_ASMJS)
  // One thread, so no pool. base::ThreadPool posts to this thread's own
  // runner instead, which it is given below once the scheduler has made one.
  runtime->shutdown_thread_pool_ = base::ScopedClosureRunner(base::BindOnce(
      [] { base::ThreadPool::SetSingleThreadRunner(nullptr); }));
#else
  constexpr size_t kMaxUnblockedTasks = 3;
  base::ThreadPoolInstance::Create("Shot");
  base::ThreadPoolInstance::Get()->Start({kMaxUnblockedTasks});
  runtime->shutdown_thread_pool_ = base::ScopedClosureRunner(
      base::BindOnce([] { base::ThreadPoolInstance::Get()->Shutdown(); }));
#endif
  stages.Mark("thread_pool");

#if BUILDFLAG(IS_WIN)
  // Build the Windows font collection while Blink starts. The first font
  // lookup and the pool task go through the same std::call_once, so even
  // an early caller sees the isolated manager. A shared DirectWrite factory
  // consults the OS font cache. DirectWrite only finds the fonts here:
  // Fontations draws and measures them, as on Linux and in WebAssembly, so a
  // page renders the same on each wherever the font files are the same.
  skia::OverrideDefaultSkFontMgrFactory([] {
    Microsoft::WRL::ComPtr<IUnknown> unknown;
    Microsoft::WRL::ComPtr<IDWriteFactory> factory;
    CHECK(SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_ISOLATED,
                                        __uuidof(IDWriteFactory), &unknown)));
    CHECK(SUCCEEDED(unknown.As(&factory)));
    return MakeFontationsFontManager(SkFontMgr_New_DirectWrite(factory.Get()));
  });
  base::ThreadPool::PostTask(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_BLOCKING},
      base::BindOnce([] { std::ignore = skia::DefaultFontMgr(); }));
#endif

#if BUILDFLAG(IS_ASMJS)
  // The host's fonts are the only ones there are.
  skia::OverrideDefaultSkFontMgrFactory([] { return HostFontManager(); });
#endif
#if !BUILDFLAG(IS_MAC)
  SetTextRenderStyle();
#endif

  // CPU image-filter passes are independent by scanline, but Skia's default
  // executor deliberately runs every task inline.
#if !BUILDFLAG(IS_ASMJS)
  // Not for one thread: Skia's default runs each item where it is added,
  // which is the whole of what a pool with no workers could do.
  runtime->previous_skia_executor_ = &SkExecutor::GetDefault();
  runtime->skia_executor_ = std::make_unique<ShotSkiaExecutor>();
  SkExecutor::SetDefault(runtime->skia_executor_.get());
#endif

  // Mojo, before blink. Nothing here talks to another process, but blink's
  // object graph is wired with mojo types regardless: LocalFrame::Init() builds
  // an empty PolicyContainer, and that means an AssociatedRemote, and that
  // means a message pipe. The pipe stays inside this process with nothing on
  // the far end, which is exactly what an empty policy container is for.
  mojo::core::Init();
  stages.Mark("mojo");

  // blink's own scheduler, not a bare task executor.
  //
  // The simple path -- CreateMainThreadAndInitialize() -- installs
  // SimpleMainThreadScheduler, whose CreateAgentGroupScheduler() returns
  // nullptr outright. Page holds the result in a Member<AgentGroupScheduler>
  // and hands it to VisualViewport, which asks it for a compositor task runner
  // before the Page constructor has finished, so a screenshot could not get
  // past creating its page.
  //
  // This is the path a renderer takes: a real MainThreadSchedulerImpl with a
  // SequenceManager built on this thread's message pump, which produces a real
  // AgentGroupSchedulerImpl with real task queues.
  //
  // Order is fixed by platform.h: InitializeBlink() -- WTF, Partitions and the
  // cppgc heap -- must happen before the scheduler exists.
  //
  // The pump is an IO one rather than the DEFAULT a renderer uses, because this
  // thread also owns the network stack: //net watches sockets through
  // base::CurrentIOThread, which only exists when the thread's pump is a
  // MessagePumpForIO. Nothing in blink depends on the pump type -- the
  // scheduler builds its queues on whatever it is handed -- so an IO pump is a
  // strict superset of what a renderer's main thread runs on.
  blink::Platform::InitializeBlink();
  stages.Mark("blink_static");
#if BUILDFLAG(IS_ASMJS)
  // No sockets to watch, so the default pump. Its runner is the one the
  // pool's tasks have been waiting for.
  runtime->main_thread_scheduler_ =
      blink::scheduler::WebThreadScheduler::CreateMainThreadScheduler(
          base::MessagePump::Create(base::MessagePumpType::DEFAULT));
  base::ThreadPool::SetSingleThreadRunner(
      base::SingleThreadTaskRunner::GetCurrentDefault());
#else
  runtime->main_thread_scheduler_ =
      blink::scheduler::WebThreadScheduler::CreateMainThreadScheduler(
          base::MessagePump::Create(base::MessagePumpType::IO));
#endif
  stages.Mark("scheduler");

  // Discardable memory, which skia's raster step needs before it needs anything
  // else about the page: SkBlurMaskFilterImpl caches the nine-patch it builds
  // for a blurred rounded rectangle -- a CSS box-shadow -- in SkResourceCache,
  // and that cache allocates through base::DiscardableMemoryAllocator. With no
  // instance set, the first shadow in the corpus took the process down.
  //
  // DiscardableSharedMemoryManager is the real implementation, not a stand-in:
  // its own comment says it allocates and manages segments "for the process
  // which hosts this class", and the IPC half -- Bind(), which serves remote
  // processes -- is what this build does not use.
  runtime->memory_consumer_registry_ = std::make_unique<
      base::ScopedMemoryConsumerRegistry<MemoryConsumerRegistry>>();
#if BUILDFLAG(IS_ASMJS)
  runtime->discardable_allocator_ =
      std::make_unique<HeapDiscardableMemoryAllocator>();
  base::DiscardableMemoryAllocator::SetInstance(
      runtime->discardable_allocator_.get());
#else
  runtime->discardable_manager_ =
      std::make_unique<discardable_memory::DiscardableSharedMemoryManager>();
  base::DiscardableMemoryAllocator::SetInstance(
      runtime->discardable_manager_.get());
#endif
  stages.Mark("discardable");

  // ~MainThreadSchedulerImpl CHECKs that Shutdown() was called, so that it
  // cannot outlive the blink heap holding stale pointers into it.
  runtime->shutdown_scheduler_ = base::ScopedClosureRunner(
      base::BindOnce(&blink::scheduler::WebThreadScheduler::Shutdown,
                     base::Unretained(runtime->main_thread_scheduler_.get())));

  // Text rendering, from the host's own font settings.
  //
  // blink's FontCache starts with antialiased_text_enabled_ = false and
  // lcd_text_enabled_ = false, so FontPlatformData::CreateSkFont() picked
  // SkFont::Edging::kAlias and every glyph came out with hard, unantialiased
  // edges. A browser fills these from gfx::GetFontRenderParams(), the host's
  // ClearType configuration -- and the first cut of this code did the same.
  //
  // A screenshot must not do that, for two reasons this code has now paid for:
  //
  //  * Subpixel (LCD) antialiasing encodes the physical RGB stripe layout of
  //    the monitor the page was rendered for into the image. A screenshot is
  //    exactly the case where the pixels will be shown on some other display.
  //
  //  * The host's answer is not even stable on the host. Rendering the same
  //    page from ten fresh processes produced nine identical images and one
  //    outlier -- always the first -- differing only in glyph-edge pixels
  //    whose channels sit on Skia's LCD gamma table ({0, 39, 87, 143, ...})
  //    and move independently per channel: the first process rasterised with
  //    different ClearType parameters than every later one, which is what the
  //    four "two renders of the same page differ" demo failures were.
  //
  // So: grayscale antialiasing, fixed gamma, no pixel geometry, everywhere.
  skia::LegacyDisplayGlobals::SetCachedParams(kUnknown_SkPixelGeometry,
                                              kTextContrast, kTextGamma);

  // Colour bitmap glyphs, which are PNGs inside the font file.
  //
  // Every typeface blink instantiates outside Windows and macOS is built by
  // Fontations -- SkTypeface_Factory hands the fontconfig match to
  // SkFontMgr_New_Fontations_Empty, and WebFontTypefaceFactory routes CBDT/CBLC
  // and sbix web fonts there on every platform including Windows. Fontations
  // reads a colour strike out of the font and then asks Skia to decode it:
  //
  //   SkImages::DeferredFromEncodedData(png_data)   // SkTypeface_fontations
  //
  // which goes through SkCodecs' registry, and that registry starts empty.
  // Nothing else in this process fills it: blink decodes page images with its
  // own decoders, and the browser call that registers one for fonts --
  // gfx::InitializeFonts -- lives in code shot does not link.
  //
  // Unregistered, the decode returns null and Fontations' scaler gives up on
  // the glyph after its advance is already set, so the glyph occupies its
  // width and draws nothing. The only complaint is an SkASSERTF that is
  // compiled out of a release build. Noto Color Emoji as Debian and Ubuntu
  // ship it is CBDT/CBLC, so on those hosts every emoji in a page came out as
  // a blank of the right size -- reported against the Linux package, silent
  // on Windows because DirectWrite draws Segoe UI Emoji's COLR glyphs itself.
  //
  // The registration is upstream's own and must happen before any rasterising
  // thread exists; it is not thread safe.
  skia::InitializeFontRendering();
  // Bound Skia's internal bitmap/filter resource cache to 16MB.
  SkGraphics::SetResourceCacheTotalByteLimit(16 * 1024 * 1024);
  stages.Mark("skia");

#if BUILDFLAG(IS_WIN)
  blink::WebFontRendering::SetAntialiasedTextEnabled(true);
  blink::WebFontRendering::SetLCDTextEnabled(false);

  // DirectWrite keeps small strikes without using a GDI handle per font.
  // Keep the byte limit for the extra web font subsets.
  SkGraphics::SetFontCacheCountLimit(1024);
  // The system-ui and CSS system font metrics are read on demand by FontCache.
#endif

  // With RasterInducingScroll on, blink's paint conversion wraps each
  // scroller's contents in a DrawScrollingContentsOp whose playback CHECKs
  // for a table of live scroll offsets -- the compositor's, which this
  // process does not have. Off, a scroller's contents are emitted in place at
  // the offset it was painted with, which is what a screenshot wants anyway.
  blink::WebRuntimeFeatures::EnableFeatureFromString("RasterInducingScroll",
                                                     false);

  runtime->platform_ = std::make_unique<ShotPlatform>();
  mojo::BinderMap binders;
  blink::Initialize(runtime->platform_.get(), &binders,
                    runtime->main_thread_scheduler_.get());
  stages.Mark("blink");
#if BUILDFLAG(IS_WIN)
  CHECK(skia::DefaultFontMgr());
  stages.Mark("dwrite");
#endif

  // Last, because it is the only step that needs the thread to be finished:
  // URLRequestContextBuilder reads base::CurrentIOThread and posts to the
  // thread pool while it builds, and the disk cache backend starts opening its
  // index the moment it exists.
#if !BUILDFLAG(IS_ASMJS)
  // Not in WebAssembly, which has no sockets: the host supplies the bytes of
  // whatever a document references. See shot_wasm.cc.
  auto network = ShotNetwork::Create(network_config);
  if (!network.has_value()) {
    return base::unexpected(network.error());
  }
  runtime->network_ = std::move(network).value();
  stages.Mark("network");
#endif
  runtime->renderer_ = std::make_unique<ShotRenderer>();

  return runtime;
}

ShotRenderer& ShotRuntime::renderer() {
  return *renderer_;
}

void ShotRuntime::PurgeMemory(PurgeScope scope) {
  // SHOT_PROFILE=1 logs how long each stage below took, the same switch the
  // renderer's profile lines answer to.
  const bool profile = ProfileEnabled();
  base::TimeTicks stage_started = base::TimeTicks::Now();
  std::array<double, 5> stage_ms = {};
  auto stage_done = [&](size_t index) {
    const base::TimeTicks now = base::TimeTicks::Now();
    stage_ms.at(index) = (now - stage_started).InMillisecondsF();
    stage_started = now;
  };
  // The page a small capture left for the idle turn, and the bitmap kept for
  // the next one: an explicit release is the one time neither should be kept.
  // The page has to go before the collection below, or it is not garbage yet.
  renderer_->ReleaseRetained(scope == PurgeScope::kIdle);
  stage_done(0);
  // Blink's heap first, and everything else after, because the collection is
  // what makes the rest of it worth doing: the Page, the Document, every
  // LayoutObject and every Resource the capture built are unreachable the
  // moment Capture() returns, but cppgc frees nothing until someone asks. The
  // caches below hold entries keyed by objects that are still alive until it
  // does, so purging in the other order leaves the largest part behind.
  blink::ThreadState::Current()->CollectAllGarbageForMemoryPressure();
  stage_done(1);

  // The caches that survive a collection because they are deliberate: blink's
  // resource cache, the font cache, the shaping cache, the parkable strings,
  // and the discardable segments skia rasterises through. They register as
  // memory consumers precisely so that something can tell them to shrink.
  memory_consumer_registry_->Get().ReleaseMemory();
  stage_done(2);

  // Skia's own two, which are not memory consumers: the glyph raster cache and
  // SkResourceCache's non-discardable half. And the decoded web fonts kept
  // across documents, which hold their typefaces outside every heap above.
  //
  // An idle purge keeps the glyph cache and the decoded fonts. Both are
  // bounded (SkGraphics' font cache limit, DecodedFontCache's 24 MB), both
  // are what the next request of a service rendering the same templates
  // needs first, and rebuilding them is the whole of what made the first
  // capture after a quiet spell slow: a bilibili template with sixty WOFF2
  // subsets went from 179 ms back to back to 246 ms after a 3 s pause, and to
  // 170 ms with the decoded fonts kept; fonts.html from 3.4 to 7.7 ms, and to
  // 4.6 ms with both kept. The process measured no larger for it, because what
  // the two hold is small next to the page and the free lists the rest of
  // this function hands back. An explicit release still clears them: a caller
  // who asks for memory back is saying the next request is not coming soon.
  if (scope == PurgeScope::kAll) {
    SkGraphics::PurgeAllCaches();
    blink::FontCustomPlatformData::ClearDecodedFontCache();
  } else {
    SkGraphics::PurgeResourceCache();
  }
  stage_done(3);

  // And the free lists underneath all of it. Everything above returns memory
  // to PartitionAlloc, which keeps it: the pages stay committed and charged to
  // this process against the next allocation of that size. Reclaiming is what
  // turns a purge into a smaller process. ReclaimAll is the aggressive kind:
  // it empties the per-thread allocator caches first -- this thread's now, the
  // others' on their next allocation -- which chrome does on a timer and a
  // worker between requests, with no timer running, does here.
  //
  // Blink starts a periodic reclaimer of its own (Platform::Initialize, via an
  // idle task) and it has never run here, because a worker between requests is
  // not idle in the scheduler's sense -- it is blocked on the request stream,
  // with no idle period for the task to be scheduled in.
  ::partition_alloc::MemoryReclaimer::Instance()->ReclaimAll();
  stage_done(4);
  if (profile) {
    LOG(INFO) << "shot: profile purge release=" << stage_ms[0]
              << " gc=" << stage_ms[1] << " consumers=" << stage_ms[2]
              << " skia=" << stage_ms[3] << " reclaim=" << stage_ms[4];
  }
  LogMemoryStage("purged");
}

void ShotRuntime::ReleaseWorkingSet() {
  // This follows a purge with no intervening capture. An explicit purge
  // has already dropped the thumbnails, while the idle timer may have kept
  // some through the shorter pause.
  renderer_->ReleaseIdleBuffers();
#if BUILDFLAG(IS_WIN)
  // Both sizes (SIZE_T)-1 is the documented way to say "trim the working set
  // now": the pages go to the standby list, where they cost this process
  // nothing and are still in RAM, so the next request faults them back
  // without touching the disk. That is why this is cheap enough to be worth
  // doing at all, and why it is still not free -- 30 MB is 7,500 soft faults.
  ::SetProcessWorkingSetSizeEx(::GetCurrentProcess(),
                               static_cast<SIZE_T>(-1),
                               static_cast<SIZE_T>(-1), 0);
#endif
}

}  // namespace shot
