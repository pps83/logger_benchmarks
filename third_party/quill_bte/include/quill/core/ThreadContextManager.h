/**
 * @page copyright
 * Copyright(c) 2020-present, Odysseas Georgoudis & quill contributors.
 * Distributed under the MIT License (http://opensource.org/licenses/MIT)
 */

#pragma once

#include "quill/core/Attributes.h"
#include "quill/core/BoundedSPSCQueue.h"
#include "quill/core/Common.h"
#include "quill/core/InlinedVector.h"
#include "quill/core/QuillError.h"
#include "quill/core/Spinlock.h"
#include "quill/core/UnboundedSPSCQueue.h"

#ifndef QUILL_MODULE
  #include <atomic>
  #include <cstddef>
  #include <cstdint>
  #include <memory>
  #include <new>
  #include <string>
  #include <string_view>
  #include <thread>
  #include <type_traits>
  #include <vector>
#endif

QUILL_BEGIN_NAMESPACE

namespace detail
{

#if defined(_WIN32) && defined(_MSC_VER) && !defined(__GNUC__)
  #pragma warning(push)
  #pragma warning(disable : 4324)
#endif

/** Forward Declarations **/
class TransitEventBuffer;
class BackendWorker;
class BackendMdcState;
class ThreadContext;
struct FrontendOptionsValues;

#if defined(__GNUC__) || defined(__clang__) || defined(__MINGW32__)
  #pragma GCC diagnostic push
  #pragma GCC diagnostic ignored "-Wredundant-decls"
#endif

/**
 * Frontend functions defined in quill/backend/ThreadUtilities.h and FrontendDefinitions.h, so that
 * they and the system headers they need are compiled with the backend instead of in every file
 * that logs
 */
QUILL_NODISCARD QUILL_EXPORT QUILL_ATTRIBUTE_USED extern std::string get_thread_name();
QUILL_NODISCARD QUILL_EXPORT QUILL_ATTRIBUTE_USED extern uint32_t get_thread_id() noexcept;

/**
 * Non-template implementation that owns the thread local context. This ensures that when building
 * with shared libraries, the thread-local context is shared across all shared libraries
 */
QUILL_NODISCARD QUILL_EXPORT QUILL_ATTRIBUTE_USED extern ThreadContext* get_scoped_thread_context_impl(
  FrontendOptionsValues const& frontend_options);

/**
 * The flags of LoggerBase, defined once with get_scoped_thread_context_impl(). With MinGW,
 * QUILL_EXPORT is only visibility("default"), which DLLs ignore, so an inline function's static
 * would be a copy per module; this gives one copy, as MSVC's dllexport/dllimport already did.
 */
QUILL_NODISCARD QUILL_EXPORT QUILL_ATTRIBUTE_USED extern bool& backend_thread_flag() noexcept;
QUILL_NODISCARD QUILL_EXPORT QUILL_ATTRIBUTE_USED extern std::atomic<bool>& backend_running_flag() noexcept;

#if defined(__GNUC__) || defined(__clang__) || defined(__MINGW32__)
  #pragma GCC diagnostic pop
#endif

class ThreadContext
{
private:
  union SpscQueueUnion
  {
    UnboundedSPSCQueue unbounded_spsc_queue;
    BoundedSPSCQueue bounded_spsc_queue;

    SpscQueueUnion() {}
    ~SpscQueueUnion() {}
  };

public:
  /***/
  ThreadContext(QueueType queue_type, size_t initial_queue_capacity,
                QUILL_MAYBE_UNUSED size_t unbounded_queue_max_capacity, HugePagesPolicy huge_pages_policy,
                bool prefault_queue = true, uint32_t numa_node = no_numa_node)
    : _initial_queue_capacity(next_power_of_two(initial_queue_capacity)),
      _queue_type(queue_type),
      _numa_node(numa_node)
  {
    if (has_unbounded_queue_type())
    {
      new (&_spsc_queue_union.unbounded_spsc_queue) UnboundedSPSCQueue{
        initial_queue_capacity, unbounded_queue_max_capacity, huge_pages_policy, prefault_queue, numa_node};
    }
    else if (has_bounded_queue_type())
    {
      new (&_spsc_queue_union.bounded_spsc_queue)
        BoundedSPSCQueue{initial_queue_capacity, huge_pages_policy, BoundedSPSCQueue::default_reader_store_percent,
                         prefault_queue, numa_node};
    }
  }

  /***/
  ThreadContext(ThreadContext const&) = delete;
  ThreadContext& operator=(ThreadContext const&) = delete;

  /***/
  ~ThreadContext()
  {
    if (has_unbounded_queue_type())
    {
      _spsc_queue_union.unbounded_spsc_queue.~UnboundedSPSCQueue();
    }
    else if (has_bounded_queue_type())
    {
      _spsc_queue_union.bounded_spsc_queue.~BoundedSPSCQueue();
    }
  }

  /***/
  template <QueueType queue_type>
  QUILL_NODISCARD QUILL_ATTRIBUTE_HOT std::conditional_t<(queue_type == QueueType::UnboundedBlocking) || (queue_type == QueueType::UnboundedDropping), UnboundedSPSCQueue, BoundedSPSCQueue>& get_spsc_queue() noexcept
  {
    QUILL_ASSERT(_queue_type == queue_type, "ThreadContext queue_type mismatch in get_spsc_queue()");

    if constexpr ((queue_type == QueueType::UnboundedBlocking) || (queue_type == QueueType::UnboundedDropping))
    {
      return _spsc_queue_union.unbounded_spsc_queue;
    }
    else
    {
      return _spsc_queue_union.bounded_spsc_queue;
    }
  }

  /***/
  template <QueueType queue_type>
  QUILL_NODISCARD QUILL_ATTRIBUTE_HOT std::conditional_t<(queue_type == QueueType::UnboundedBlocking) || (queue_type == QueueType::UnboundedDropping), UnboundedSPSCQueue, BoundedSPSCQueue> const& get_spsc_queue()
    const noexcept
  {
    QUILL_ASSERT(_queue_type == queue_type,
                 "ThreadContext queue_type mismatch in get_spsc_queue() const");

    if constexpr ((queue_type == QueueType::UnboundedBlocking) || (queue_type == QueueType::UnboundedDropping))
    {
      return _spsc_queue_union.unbounded_spsc_queue;
    }
    else
    {
      return _spsc_queue_union.bounded_spsc_queue;
    }
  }

  /***/
  QUILL_NODISCARD QUILL_ATTRIBUTE_HOT SizeCacheVector& get_conditional_arg_size_cache() noexcept
  {
    return _conditional_arg_size_cache;
  }

  /** The NUMA node whose memory holds the queue, or no_numa_node */
  QUILL_NODISCARD uint32_t numa_node() const noexcept { return _numa_node; }

  /** The capacity the queue was made with */
  QUILL_NODISCARD size_t initial_queue_capacity() const noexcept { return _initial_queue_capacity; }

  /***/
  QUILL_NODISCARD QUILL_ATTRIBUTE_HOT bool has_bounded_queue_type() const noexcept
  {
    return (_queue_type == QueueType::BoundedBlocking) || (_queue_type == QueueType::BoundedDropping);
  }

  /***/
  QUILL_NODISCARD QUILL_ATTRIBUTE_HOT bool has_unbounded_queue_type() const noexcept
  {
    return (_queue_type == QueueType::UnboundedBlocking) || (_queue_type == QueueType::UnboundedDropping);
  }

  /***/
  QUILL_NODISCARD QUILL_ATTRIBUTE_HOT bool has_dropping_queue() const noexcept
  {
    return (_queue_type == QueueType::UnboundedDropping) || (_queue_type == QueueType::BoundedDropping);
  }

  /***/
  QUILL_NODISCARD QUILL_ATTRIBUTE_HOT bool has_blocking_queue() const noexcept
  {
    return (_queue_type == QueueType::UnboundedBlocking) || (_queue_type == QueueType::BoundedBlocking);
  }

  /***/
  QUILL_NODISCARD QUILL_ATTRIBUTE_HOT SpscQueueUnion const& get_spsc_queue_union() const noexcept
  {
    return _spsc_queue_union;
  }

  /***/
  QUILL_NODISCARD QUILL_ATTRIBUTE_HOT SpscQueueUnion& get_spsc_queue_union() noexcept
  {
    return _spsc_queue_union;
  }

  /***/
  QUILL_NODISCARD std::string_view thread_id() const noexcept { return _thread_id; }

  /***/
  QUILL_NODISCARD std::string_view thread_name() const noexcept { return _thread_name; }

  /**
   * Backend thread only: what BackendOptions::compact_decoder keeps for this queue, nullptr at
   * first. BackendOptions::compact_queue_end ends it before the context is pooled or the backend stops
   */
  QUILL_NODISCARD void*& compact_queue_state() noexcept { return _compact_queue_state; }

  /***/
  void mark_invalid() noexcept
  {
    // Publish thread teardown after any final queue updates so the backend can safely
    // treat `!is_valid()` as the start of the final drain-and-remove sequence.
    _valid.store(false, std::memory_order_release);
  }

  /***/
  QUILL_NODISCARD bool is_valid() const noexcept { return _valid.load(std::memory_order_acquire); }

  /**
   * Hands a pooled context, drained by the backend, to the calling thread, whose own limit its
   * queue grows to
   */
  void reuse_for_current_thread(size_t unbounded_queue_max_capacity)
  {
    if (has_unbounded_queue_type())
    {
      _spsc_queue_union.unbounded_spsc_queue.set_max_capacity(unbounded_queue_max_capacity);
    }
    _thread_id = std::to_string(get_thread_id());
    _thread_name = get_thread_name();
    _conditional_arg_size_cache.clear();
    _last_event_larger_than_queue = false;
    _seen_by_backend = false;
    _valid.store(true, std::memory_order_relaxed);
  }

  /**
   * Backend thread only: true while events read from this context's queue are not written yet.
   * Defined in BackendWorker.h, where the transit event buffer is a complete type
   */
  QUILL_NODISCARD bool has_transit_events() const noexcept;

  /***/
  void increment_failure_counter() noexcept
  {
    _failure_counter.fetch_add(1, std::memory_order_relaxed);
  }

  /***/
  QUILL_NODISCARD QUILL_ATTRIBUTE_HOT size_t get_and_reset_failure_counter() noexcept
  {
    if (QUILL_LIKELY(_failure_counter.load(std::memory_order_relaxed) == 0))
    {
      return 0;
    }
    return _failure_counter.exchange(0, std::memory_order_relaxed);
  }

  /**
   * Called by the frontend when an unbounded queue could not reserve `event_size` bytes.
   * A queue that cannot grow, e.g. when out of memory, keeps using its current node, and an event
   * larger than that node can never be written to it, however long the caller waits or retries.
   * Such an event is dropped and counted here, separately from the failure counter.
   * @return true if the event cannot fit and was counted as dropped
   */
  QUILL_NODISCARD QUILL_ATTRIBUTE_COLD bool drop_event_if_larger_than_queue(size_t event_size, size_t queue_capacity) noexcept
  {
    _last_event_larger_than_queue = event_size > queue_capacity;

    if (_last_event_larger_than_queue)
    {
      _oversized_drop_counter.fetch_add(1, std::memory_order_relaxed);
    }

    return _last_event_larger_than_queue;
  }

  /**
   * Frontend only.
   * @return whether the last event that failed to reserve space in an unbounded queue was
   * dropped by drop_event_if_larger_than_queue()
   */
  QUILL_NODISCARD bool last_event_larger_than_queue() const noexcept
  {
    return _last_event_larger_than_queue;
  }

  /***/
  QUILL_NODISCARD QUILL_ATTRIBUTE_HOT size_t get_and_reset_oversized_drop_counter() noexcept
  {
    if (QUILL_LIKELY(_oversized_drop_counter.load(std::memory_order_relaxed) == 0))
    {
      return 0;
    }
    return _oversized_drop_counter.exchange(0, std::memory_order_relaxed);
  }

private:
  friend class detail::BackendWorker;

  // Separating the cached thread strings from the size cache would require padding.
  // Reordering these members gave no measurable gain. The queue stays first, so that a log
  // statement reaches the producer's fields at the start of the queue with one-byte offsets.
  SpscQueueUnion _spsc_queue_union;            /**< queue for this thread */
  SizeCacheVector _conditional_arg_size_cache; /**< cache for storing sizes needed for specific operations, such as when calling `strn` functions or when a loop is required e.g. caching the size of a type */
  std::string _thread_id = std::to_string(get_thread_id());  /**< cached thread id */
  std::string _thread_name = get_thread_name();              /**< cached thread name */
  std::shared_ptr<TransitEventBuffer> _transit_event_buffer; /**< backend thread buffer. this could be unique_ptr but it is shared_ptr because of the forward declaration */
  std::shared_ptr<BackendMdcState> _backend_mdc_state; /**< backend-owned MDC state. shared_ptr keeps the forward declaration lightweight */
  uint64_t _timestamp_ordering_grace_deadline{0}; /**< backend-owned deadline for the current queue head */
  void* _compact_queue_state{nullptr}; /**< backend-owned, see compact_queue_state() */
  size_t _logger_removal_target{0}; /**< backend-owned, see BackendWorker::_start_logger_removal() */
  size_t _flush_all_target{0}; /**< backend-owned, see BackendWorker::_start_flush_all() */
  bool _seen_by_backend{false}; /**< the backend listed it since its thread took it; written by both, ordered by the manager's lock */
  size_t const _initial_queue_capacity;
  QueueType _queue_type;
  uint32_t const _numa_node;
  bool _last_event_larger_than_queue{false}; /**< frontend only, see drop_event_if_larger_than_queue() */
  std::atomic<bool> _valid{true}; /**< is this context valid, set by the frontend, read by the backend thread */
  alignas(QUILL_CACHE_LINE_ALIGNED) std::atomic<size_t> _failure_counter{0};
  std::atomic<size_t> _oversized_drop_counter{0}; /**< events dropped as larger than a queue that could not grow */
};

/**
 * The FrontendOptions values of a thread queue or a logger. They must be the same throughout the
 * application, because each thread owns one queue, created with the options of its first use.
 * clock_type is not compared: it is a type, and each logger reads its own clock.
 */
struct FrontendOptionsValues
{
  template <typename TFrontendOptions>
  QUILL_NODISCARD static constexpr FrontendOptionsValues of() noexcept
  {
    return FrontendOptionsValues{TFrontendOptions::initial_queue_capacity,
                                 TFrontendOptions::unbounded_queue_max_capacity,
                                 TFrontendOptions::blocking_queue_retry_interval_ns,
                                 TFrontendOptions::queue_type,
                                 TFrontendOptions::huge_pages_policy,
                                 TFrontendOptions::enable_immediate_flush,
                                 TFrontendOptions::check_runtime_log_level};
  }

  QUILL_NODISCARD bool operator==(FrontendOptionsValues const& other) const noexcept
  {
    return (initial_queue_capacity == other.initial_queue_capacity) &&
      (unbounded_queue_max_capacity == other.unbounded_queue_max_capacity) &&
      (blocking_queue_retry_interval_ns == other.blocking_queue_retry_interval_ns) &&
      (queue_type == other.queue_type) && (huge_pages_policy == other.huge_pages_policy) &&
      (enable_immediate_flush == other.enable_immediate_flush) &&
      (check_runtime_log_level == other.check_runtime_log_level);
  }

  /**
   * Whether a logger with these options can write to a queue made with the other ones. The
   * capacities only size a thread's queue when it is made, so they may differ from thread to thread.
   */
  QUILL_NODISCARD bool can_share_queues_with(FrontendOptionsValues const& other) const noexcept
  {
    return (blocking_queue_retry_interval_ns == other.blocking_queue_retry_interval_ns) &&
      (queue_type == other.queue_type) && (huge_pages_policy == other.huge_pages_policy) &&
      (enable_immediate_flush == other.enable_immediate_flush);
  }

  size_t initial_queue_capacity;
  size_t unbounded_queue_max_capacity;
  uint32_t blocking_queue_retry_interval_ns;
  QueueType queue_type;
  HugePagesPolicy huge_pages_policy;
  bool enable_immediate_flush;
  bool check_runtime_log_level;
  /**
   * False leaves the pages of a queue that a thread makes for itself to fault in as they are
   * written, so that the thread's first log does not wait for all of them. Not compared: it only
   * concerns the thread that makes the queue. A context the backend makes ahead of time is always
   * pre-faulted.
   */
  bool prefault_queue{true};
  /**
   * The NUMA node whose memory holds the queue of the thread that makes it, or no_numa_node. Not
   * compared, as prefault_queue. A thread takes a pooled context of its own node and starting
   * capacity only, and the backend makes the spare like that of the thread that took a context last.
   */
  uint32_t numa_node{no_numa_node};
};

class ThreadContextManager
{
public:
  /***/
  QUILL_EXPORT static inline ThreadContextManager& instance() noexcept
  {
    return *instance_ptr().load(std::memory_order_acquire);
  }

  /**
   * Never destroyed at exit: a quill::GlobalState, if there is one, destroys it
   */
  QUILL_EXPORT static inline std::atomic<ThreadContextManager*>& instance_ptr() noexcept
  {
    static std::atomic<ThreadContextManager*> instance{new ThreadContextManager()};
    return instance;
  }

  /**
   * Threads inside ~ScopedThreadContext's use of the manager, which destroy_instance waits for.
   * Sequentially consistent with instance_ptr: either a thread sees no manager or destroy_instance
   * sees the thread
   */
  QUILL_EXPORT static inline std::atomic<int>& retiring_threads() noexcept
  {
    static std::atomic<int> count{0};
    return count;
  }

  /***/
  static void destroy_instance() noexcept
  {
    ThreadContextManager* const manager = instance_ptr().exchange(nullptr);
    while (retiring_threads().load() != 0)
    {
      std::this_thread::yield();
    }
    delete manager;
  }

  /***/
  ThreadContextManager(ThreadContextManager const&) = delete;
  ThreadContextManager& operator=(ThreadContextManager const&) = delete;

  /***/
  template <typename TCallback>
  void for_each_thread_context(TCallback cb)
  {
    LockGuard const lock{_spinlock};

    for (auto const& elem : _thread_contexts)
    {
      cb(elem.get());
    }
  }

  /**
   * Takes a pooled context for the calling thread's first log, or allocates one when none is pooled
   */
  QUILL_NODISCARD std::shared_ptr<ThreadContext> acquire_thread_context(FrontendOptionsValues const& frontend_options)
  {
    std::shared_ptr<ThreadContext> thread_context;
    {
      LockGuard const lock{_spinlock};
      _pool_frontend_options = frontend_options;

      for (size_t i = _pooled_thread_contexts.size(); i != 0; --i)
      {
        if (_has_queue_for(*_pooled_thread_contexts[i - 1], frontend_options))
        {
          thread_context = std::move(_pooled_thread_contexts[i - 1]);
          _pooled_thread_contexts.erase(_pooled_thread_contexts.begin() + static_cast<std::ptrdiff_t>(i - 1));
          break;
        }
      }
    }

    // The backend allocates the next thread's context ahead of time
    _spare_thread_context_wanted.store(true, std::memory_order_relaxed);

    if (thread_context)
    {
      thread_context->reuse_for_current_thread(frontend_options.unbounded_queue_max_capacity);
      return thread_context;
    }

    return std::make_shared<ThreadContext>(
      frontend_options.queue_type, frontend_options.initial_queue_capacity,
      frontend_options.unbounded_queue_max_capacity, frontend_options.huge_pages_policy,
      frontend_options.prefault_queue, frontend_options.numa_node);
  }

  /**
   * Keeps a context ready in the pool for the next new thread. Called by the backend thread.
   */
  void add_spare_thread_context(size_t max_pooled_thread_contexts)
  {
    if (!_spare_thread_context_wanted.load(std::memory_order_relaxed) ||
        !_spare_thread_context_wanted.exchange(false, std::memory_order_relaxed))
    {
      return;
    }

    FrontendOptionsValues frontend_options{};
    {
      LockGuard const lock{_spinlock};
      if ((_pooled_thread_contexts.size() >= max_pooled_thread_contexts) || _has_pooled_context(_pool_frontend_options))
      {
        return;
      }

      frontend_options = _pool_frontend_options;
    }

    // Built outside the lock: the queue is large and zero-filled on construction
    auto thread_context = std::make_shared<ThreadContext>(
      frontend_options.queue_type, frontend_options.initial_queue_capacity,
      frontend_options.unbounded_queue_max_capacity, frontend_options.huge_pages_policy, true,
      frontend_options.numa_node);

    // Recycled contexts may have filled the pool meanwhile; the spare is then freed after the lock
    LockGuard const lock{_spinlock};
    if (_pooled_thread_contexts.size() < max_pooled_thread_contexts)
    {
      // Room for the whole pool, so that recycling a context never allocates
      _pooled_thread_contexts.reserve(max_pooled_thread_contexts);
      _pooled_thread_contexts.push_back(std::move(thread_context));
    }
  }

  /**
   * Number of contexts kept ready for new threads
   */
  QUILL_NODISCARD size_t pooled_thread_context_count() noexcept
  {
    LockGuard const lock{_spinlock};
    return _pooled_thread_contexts.size();
  }

  /***/
  void register_thread_context(std::shared_ptr<ThreadContext> const& thread_context)
  {
    LockGuard const lock{_spinlock};
    _thread_contexts.push_back(thread_context);
    _new_thread_context_flag.store(true, std::memory_order_release);
  }

  /***/
  void add_invalid_thread_context() noexcept
  {
    _invalid_thread_context_count.fetch_add(1, std::memory_order_relaxed);
  }

  /***/
  QUILL_NODISCARD QUILL_ATTRIBUTE_HOT bool has_invalid_thread_context() const noexcept
  {
    // Relaxed is sufficient here: a non-zero count just tells the backend to check
    // individual ThreadContext validity flags (which use acquire ordering) and drain
    // their queues. If we miss an update we will recheck on the next iteration
    return _invalid_thread_context_count.load(std::memory_order_relaxed) != 0;
  }

  /** @return whether a thread context was added, without clearing the flag */
  QUILL_NODISCARD bool has_new_thread_context() const noexcept
  {
    return _new_thread_context_flag.load(std::memory_order_relaxed);
  }

  /***/
  QUILL_NODISCARD QUILL_ATTRIBUTE_HOT bool new_thread_context_flag() noexcept
  {
    // Again relaxed memory model as in case it is false we will acquire the lock
    if (_new_thread_context_flag.load(std::memory_order_relaxed))
    {
      // if the variable was updated to true, set it to false,
      // There should not be any race condition here as this is the only place the flag is set to
      // false, and we will return true anyway
      _new_thread_context_flag.store(false, std::memory_order_relaxed);
      return true;
    }
    return false;
  }

  /**
   * Moves a drained context of an exited thread into the pool, or frees it when the pool is full
   */
  void remove_shared_invalidated_thread_context(ThreadContext const* thread_context,
                                                size_t max_pooled_thread_contexts = 0)
  {
    // Usually the last owner: destroy it after releasing the lock, because unmapping its queue and
    // transit buffer would otherwise stall threads registering their first log call.
    std::shared_ptr<ThreadContext> removed_thread_context;

    LockGuard const lock{_spinlock};

    // We could use std::find_if, but since this header is included in Logger.h, which is essential
    // for logging purposes, we aim to minimize the number of includes in that path.
    // Therefore, we implement our own find_if loop here.
    auto thread_context_it = _thread_contexts.end();
    for (auto it = _thread_contexts.begin(); it != _thread_contexts.end(); ++it)
    {
      if (it->get() == thread_context)
      {
        thread_context_it = it;
        break;
      }
    }

    QUILL_ASSERT(thread_context_it != _thread_contexts.end(),
                 "Attempting to remove a non-existent thread context in "
                 "ThreadContextManager::remove_shared_invalidated_thread_context()");

    QUILL_ASSERT(!thread_context_it->get()->is_valid(),
                 "Attempting to remove a valid thread context in "
                 "ThreadContextManager::remove_shared_invalidated_thread_context()");

    QUILL_ASSERT(
      thread_context->has_unbounded_queue_type() || thread_context->has_bounded_queue_type(),
      "Invalid queue type in ThreadContextManager::remove_shared_invalidated_thread_context()");

    if (thread_context->has_unbounded_queue_type())
    {
      QUILL_ASSERT(thread_context->get_spsc_queue_union().unbounded_spsc_queue.empty(),
                   "Attempting to remove a thread context with a non-empty unbounded queue in "
                   "ThreadContextManager::remove_shared_invalidated_thread_context()");
    }
    else if (thread_context->has_bounded_queue_type())
    {
      QUILL_ASSERT(thread_context->get_spsc_queue_union().bounded_spsc_queue.empty(),
                   "Attempting to remove a thread context with a non-empty bounded queue in "
                   "ThreadContextManager::remove_shared_invalidated_thread_context()");
    }

    removed_thread_context = static_cast<std::shared_ptr<ThreadContext>&&>(*thread_context_it);
    _thread_contexts.erase(thread_context_it);

    // Decrement the counter since we removed an invalidated context
    QUILL_ASSERT(_invalid_thread_context_count.load(std::memory_order_relaxed) != 0,
                 "_invalid_thread_context_count underflow in "
                 "ThreadContextManager::remove_shared_invalidated_thread_context()");
    _invalid_thread_context_count.fetch_sub(1, std::memory_order_relaxed);

    if (_has_resized_queue(*removed_thread_context))
    {
      // Freed, so new threads start small; the backend makes a spare of the initial size if none is left
      if (!_has_pooled_context(_pool_frontend_options))
      {
        _spare_thread_context_wanted.store(true, std::memory_order_relaxed);
      }
    }
    else if (_pooled_thread_contexts.size() < max_pooled_thread_contexts)
    {
      // The context is already removed, so a pool that cannot grow only means it is freed instead
      QUILL_TRY
      {
        _pooled_thread_contexts.push_back(static_cast<std::shared_ptr<ThreadContext>&&>(removed_thread_context));
      }
#if !defined(QUILL_NO_EXCEPTIONS)
      QUILL_CATCH_ALL() {}
#endif
    }
  }

  /**
   * Selects the application's FrontendOptions on first use, or checks them against that choice.
   * Matching and claiming happen in one step so two threads cannot select different options.
   * The first claim stands even if the queue or logger it was made for then fails to be created:
   * mixing FrontendOptions is unsupported, so this only rejects a later, different choice.
   * @param for_queue the options a thread's queue is made with, whose capacities may differ
   * @return false if `frontend_options` differ from the FrontendOptions already in use
   */
  QUILL_NODISCARD bool claim_frontend_options(FrontendOptionsValues const& frontend_options,
                                              bool for_queue = false) noexcept
  {
    // The options never change once claimed, so every later check reads them without the lock
    if (QUILL_LIKELY(_frontend_options_set.load(std::memory_order_acquire)))
    {
      return _matches_frontend_options(frontend_options, for_queue);
    }

    LockGuard const lock{_spinlock};

    if (!_frontend_options_set.load(std::memory_order_relaxed))
    {
      _frontend_options = frontend_options;
      _frontend_options_set.store(true, std::memory_order_release);
      return true;
    }

    return _matches_frontend_options(frontend_options, for_queue);
  }

private:
  /***/
  QUILL_NODISCARD bool _matches_frontend_options(FrontendOptionsValues const& frontend_options, bool for_queue) const noexcept
  {
    return for_queue ? _frontend_options.can_share_queues_with(frontend_options)
                     : (_frontend_options == frontend_options);
  }

  /**
   * Whether the context's queue is the one a thread with these options would make: in the memory of
   * its node and with its starting capacity. The capacity it may grow to is the thread's own
   */
  QUILL_NODISCARD static bool _has_queue_for(ThreadContext const& thread_context,
                                             FrontendOptionsValues const& frontend_options) noexcept
  {
    return (thread_context.numa_node() == frontend_options.numa_node) &&
      (thread_context.initial_queue_capacity() == next_power_of_two(frontend_options.initial_queue_capacity));
  }

  /** Under the lock: whether a pooled context has the queue that a thread with these options needs */
  QUILL_NODISCARD bool _has_pooled_context(FrontendOptionsValues const& frontend_options) const noexcept
  {
    for (auto const& thread_context : _pooled_thread_contexts)
    {
      if (_has_queue_for(*thread_context, frontend_options))
      {
        return true;
      }
    }
    return false;
  }

  /**
   * True when an unbounded queue no longer has the capacity it was made with: it grew, or was shrunk
   */
  QUILL_NODISCARD static bool _has_resized_queue(ThreadContext const& thread_context) noexcept
  {
    return thread_context.has_unbounded_queue_type() &&
      (thread_context.get_spsc_queue_union().unbounded_spsc_queue.capacity() != thread_context.initial_queue_capacity());
  }

  ThreadContextManager()
  {
    // A list that grows allocates under the lock, which the threads registering then wait for
    constexpr size_t initial_thread_contexts_capacity{64};
    _thread_contexts.reserve(initial_thread_contexts_capacity);
  }

  ~ThreadContextManager() = default;

private:
  std::vector<std::shared_ptr<ThreadContext>> _thread_contexts; /**< The registered contexts */
  std::vector<std::shared_ptr<ThreadContext>> _pooled_thread_contexts; /**< For new threads */
  FrontendOptionsValues _pool_frontend_options{}; /**< Last acquired context's options */
  FrontendOptionsValues _frontend_options{}; /**< Claimed by the first queue or logger */
  Spinlock _spinlock; /**< Protect access when register contexts or removing contexts */
  std::atomic<bool> _frontend_options_set{false}; /**< _frontend_options is immutable once this is set */
  std::atomic<bool> _new_thread_context_flag{false};
  std::atomic<bool> _spare_thread_context_wanted{false};
  std::atomic<uint32_t> _invalid_thread_context_count{0};
};

/**
 * Every user of a thread's queue reads it as the queue type of its own FrontendOptions.
 * @param for_queue the options a thread's queue is made with, whose capacities may differ
 * @throws QuillError if `frontend_options` differ from the ones the application already uses
 */
inline void check_frontend_options(FrontendOptionsValues const& frontend_options, bool for_queue = false)
{
  if (QUILL_UNLIKELY(!ThreadContextManager::instance().claim_frontend_options(frontend_options, for_queue)))
  {
    QUILL_THROW(
      QuillError{"FrontendOptions differ from the ones used by the rest of the application. "
                 "Use one FrontendOptions specialization throughout the application."});
  }
}

/**
 * The calling thread's context as the frontend caches it, and whether the thread already released
 * it at its exit: a log from a later thread_local destructor is then refused
 */
struct FrontendThreadState
{
  static inline QUILL_THREAD_LOCAL ThreadContext* thread_context = nullptr;
  static inline QUILL_THREAD_LOCAL bool released = false;
};

/***/
template <typename TFrontendOptions>
QUILL_NODISCARD QUILL_ATTRIBUTE_HOT ThreadContext* get_local_thread_context()
{
  static_assert(TFrontendOptions::unbounded_queue_max_capacity >= TFrontendOptions::initial_queue_capacity,
                "FrontendOptions::unbounded_queue_max_capacity must be greater than or equal to "
                "FrontendOptions::initial_queue_capacity");

  constexpr FrontendOptionsValues frontend_options = FrontendOptionsValues::of<TFrontendOptions>();
  return get_scoped_thread_context_impl(frontend_options);
}

/**
 * Like get_local_thread_context(), for cold callers such as Frontend::preallocate() that may run
 * after this thread's queue was created with other FrontendOptions.
 * @throws QuillError if TFrontendOptions differ from the ones the application already uses
 */
template <typename TFrontendOptions>
QUILL_NODISCARD QUILL_ATTRIBUTE_COLD ThreadContext* get_checked_local_thread_context()
{
  // A successful claim lasts for the process lifetime, including backend restarts.
  static bool const checked = []
  {
    check_frontend_options(FrontendOptionsValues::of<TFrontendOptions>());
    return true;
  }();
  (void)checked;
  return get_local_thread_context<TFrontendOptions>();
}

#if defined(_WIN32) && defined(_MSC_VER) && !defined(__GNUC__)
  #pragma warning(pop)
#endif

} // namespace detail

QUILL_END_NAMESPACE
