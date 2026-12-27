/**
 * @page copyright
 * Copyright(c) 2020-present, Odysseas Georgoudis & quill contributors.
 * Distributed under the MIT License (http://opensource.org/licenses/MIT)
 */

#pragma once

#include "quill/core/Attributes.h"
#include "quill/core/Common.h"
#include "quill/core/QuillError.h"
#include "quill/core/ThreadContextManager.h"

#ifndef QUILL_MODULE
  #include <atomic>
  #include <memory>
  #include <optional>
#endif

/**
 * Definitions of frontend functions that quill/core declares, and the classes only they use. They
 * run rarely on the logging threads, and are compiled here with the backend instead of in every
 * file that logs. Reached through ThreadUtilities.h, which defines get_thread_name() that
 * they need: include that header, not this one alone
 */

QUILL_BEGIN_NAMESPACE

namespace detail
{
class ScopedThreadContext
{
public:
  /***/
  explicit ScopedThreadContext(FrontendOptionsValues const& frontend_options)
    : _thread_context(ThreadContextManager::instance().acquire_thread_context(frontend_options)),
      _frontend_options(frontend_options)
  {
    ThreadContextManager::instance().register_thread_context(_thread_context);
  }

  /***/
  ScopedThreadContext(ScopedThreadContext const&) = delete;
  ScopedThreadContext& operator=(ScopedThreadContext const&) = delete;

  /***/
  ~ScopedThreadContext() noexcept
  {
    // Once invalid the context may be freed or pooled for another thread, so this one stops using it
    FrontendThreadState::thread_context[static_cast<size_t>(_frontend_options.queue_type)] = nullptr;
    FrontendThreadState::released = true;

    // Count retirement before publishing invalidity: the backend may remove it immediately.
    // A quill::GlobalState may have destroyed the manager already; destroy_instance waits for us.
    ThreadContextManager::retiring_threads().fetch_add(1);
    if (ThreadContextManager* manager = ThreadContextManager::instance_ptr().load())
    {
      manager->add_invalid_thread_context();
    }
    ThreadContextManager::retiring_threads().fetch_sub(1);
    _thread_context->mark_invalid();
  }

  /***/
  QUILL_NODISCARD QUILL_ATTRIBUTE_HOT ThreadContext* get_thread_context() const noexcept
  {
    QUILL_ASSERT(_thread_context,
                 "_thread_context cannot be null in ScopedThreadContext::get_thread_context()");
    return _thread_context.get();
  }

  /** @return the FrontendOptions values that the queue of this thread was created with */
  QUILL_NODISCARD FrontendOptionsValues const& frontend_options() const noexcept
  {
    return _frontend_options;
  }

private:
  /**<
   * This could be unique_ptr but the thread context of main thread that owns
   * ThreadContextManager can be destructed last even after the logger singleton destruction
   * so we use shared_ptr */
  std::shared_ptr<ThreadContext> _thread_context;
  FrontendOptionsValues _frontend_options; /**< The values the queue was created with */
};

// Inline definitions let an executable and a startup-linked shared library share the local
// statics. MSVC cannot link an exported inline function with a class-type thread_local.

// GlobalState can end before the calling thread exits. Both paths release the same owner.
QUILL_NODISCARD QUILL_MODULE_INLINE std::optional<ScopedThreadContext>& scoped_thread_context()
{
  thread_local std::optional<ScopedThreadContext> context;
  return context;
}

/** Declared in quill/core/ThreadContextManager.h */
QUILL_NODISCARD QUILL_EXPORT QUILL_ATTRIBUTE_USED QUILL_MODULE_INLINE ThreadContext* get_scoped_thread_context_impl(
  FrontendOptionsValues const& frontend_options)
{
  auto& context = scoped_thread_context();
  if (!context)
  {
    return context.emplace(frontend_options).get_thread_context();
  }

  // Every logger a thread uses writes to its one queue, created with the options of the first use,
  // or sized by the thread itself
  bool const same_frontend_options = context->frontend_options().can_share_queues_with(frontend_options);

  if (QUILL_UNLIKELY(!same_frontend_options))
  {
    QUILL_THROW(
      QuillError{"This thread already uses other FrontendOptions values. Each thread "
                 "must use one FrontendOptions specialization."});
  }

  return context->get_thread_context();
}

/** Declared in quill/core/ThreadContextManager.h */
QUILL_NODISCARD QUILL_EXPORT QUILL_ATTRIBUTE_USED QUILL_MODULE_INLINE bool& backend_thread_flag() noexcept
{
  static QUILL_THREAD_LOCAL bool is_backend_thread{false};
  return is_backend_thread;
}

/** Declared in quill/core/ThreadContextManager.h */
QUILL_NODISCARD QUILL_EXPORT QUILL_ATTRIBUTE_USED QUILL_MODULE_INLINE std::atomic<bool>& backend_running_flag() noexcept
{
  static std::atomic<bool> is_backend_running{false};
  return is_backend_running;
}
} // namespace detail

QUILL_END_NAMESPACE
