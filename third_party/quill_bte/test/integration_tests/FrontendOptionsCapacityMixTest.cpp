#include "doctest/doctest.h"

#include "quill/Backend.h"
#include "quill/Frontend.h"
#include "quill/LogMacros.h"
#include "quill/core/ThreadContextManager.h"
#include "quill/sinks/NullSink.h"

#include <cstddef>
#include <thread>

using namespace quill;

static constexpr size_t KiB = 1024;

struct QueueSizes
{
  size_t initial;
  size_t max;
};

struct QueueProbe
{
  size_t capacity{0};
  bool reserved{false}; // room for 16 KiB
};

/** On a thread that exits before the return: makes or takes over a queue of these sizes */
void use_queue(QueueSizes sizes, QueueProbe* probe)
{
  detail::FrontendOptionsValues options = detail::FrontendOptionsValues::of<FrontendOptions>();
  options.initial_queue_capacity = sizes.initial;
  options.unbounded_queue_max_capacity = sizes.max;
  auto& queue = detail::get_scoped_thread_context_impl(options)->get_spsc_queue_union().unbounded_spsc_queue;

  if (probe)
  {
    probe->capacity = queue.producer_capacity();
#if !defined(QUILL_NO_EXCEPTIONS)
    try
    {
      probe->reserved = queue.prepare_write(16 * KiB) != nullptr;
    }
    catch (QuillError const&)
    {
      probe->reserved = false;
    }
#endif
  }
}

/** Until the backend has pooled or freed the contexts of the exited threads */
void wait_until_reclaimed()
{
  while (detail::ThreadContextManager::instance().has_invalid_thread_context())
  {
    std::this_thread::yield();
  }
}

/***/
TEST_CASE("frontend_options_capacity_mix")
{
  auto sink = Frontend::create_or_get_sink<NullSink>("frontend_options_capacity_mix_sink");
  Logger* logger = Frontend::create_or_get_logger("frontend_options_capacity_mix_logger", sink);

  Backend::start();

  // Another thread makes its queue smaller than the loggers' FrontendOptions say, and logs through it
  constexpr size_t small_capacity = 4096;
  size_t queue_capacity{0};
  std::thread{[&]()
              {
                detail::FrontendOptionsValues options = detail::FrontendOptionsValues::of<FrontendOptions>();
                options.initial_queue_capacity = small_capacity;
                detail::ThreadContext* context = detail::get_scoped_thread_context_impl(options);
                queue_capacity = context->get_spsc_queue_union().unbounded_spsc_queue.capacity();
                LOG_INFO(logger, "from a small queue");
              }}
    .join();

  REQUIRE_EQ(queue_capacity, small_capacity);
  LOG_INFO(logger, "from the default queue");
  logger->flush_log();

  Backend::stop();
}

/***/
TEST_CASE("a_queue_has_the_sizes_of_the_thread_that_uses_it")
{
  struct Case
  {
    QueueSizes before;
    QueueSizes asked;
    bool reserved;
  };

  Backend::start();

  // Whatever queue the thread before it left in the pool, or the backend made ready after it
  for (Case const& c : {Case{{4 * KiB, 8 * KiB}, {256 * KiB, 2048 * KiB}, true},
                        Case{{4 * KiB, 8 * KiB}, {4 * KiB, 2048 * KiB}, true},
                        Case{{4 * KiB, 2048 * KiB}, {4 * KiB, 8 * KiB}, false},
                        Case{{256 * KiB, 2048 * KiB}, {4 * KiB, 8 * KiB}, false},
                        Case{{256 * KiB, 2048 * KiB}, {256 * KiB, 2048 * KiB}, true}})
  {
    for (int round = 0; round < 3; ++round)
    {
      std::thread{use_queue, c.before, nullptr}.join();
      wait_until_reclaimed();

      QueueProbe probe;
      std::thread{use_queue, c.asked, &probe}.join();
      wait_until_reclaimed();

      REQUIRE_EQ(probe.capacity, c.asked.initial);
#if !defined(QUILL_NO_EXCEPTIONS)
      REQUIRE_EQ(probe.reserved, c.reserved);
#endif
    }
  }

  // A queue of the size asked for is taken over, not made again
  std::thread{use_queue, QueueSizes{256 * KiB, 2048 * KiB}, nullptr}.join();
  wait_until_reclaimed();
  REQUIRE_GT(detail::ThreadContextManager::instance().pooled_thread_context_count(), 0);

  Backend::stop();
}
