#include "doctest/doctest.h"

#include "quill/Backend.h"
#include "quill/Frontend.h"
#include "quill/LogMacros.h"
#include "quill/core/MathUtilities.h"
#include "quill/core/ThreadContextManager.h"
#include "quill/sinks/Sink.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace quill;

static std::atomic<bool> queue_grew{false};

/**
 * Waits in its first write until the thread that logs saw its queue grow, which nothing empties meanwhile
 */
class HeldSink : public Sink
{
public:
  void write_log(LogRecord const&) override
  {
    while (!queue_grew.load())
    {
      std::this_thread::yield();
    }
  }

  void flush_sink(SinkFlushReason) override {}
};

/***/
size_t queue_capacity()
{
  detail::ThreadContext* thread_context =
    detail::FrontendThreadState::thread_context[static_cast<size_t>(FrontendOptions::queue_type)];
  return thread_context->get_spsc_queue_union().unbounded_spsc_queue.producer_capacity();
}

/***/
void log_burst(Logger* logger, size_t* capacity)
{
  LOG_INFO(logger, "burst message");
  size_t const initial_capacity = queue_capacity();

  // Before the queue could reach its limit, where the thread would wait for the held sink
  size_t const max_messages = FrontendOptions::unbounded_queue_max_capacity / 64;
  for (size_t i = 0; (i < max_messages) && (queue_capacity() == initial_capacity); ++i)
  {
    LOG_INFO(logger, "burst message number {}", i);
  }
  *capacity = queue_capacity();
  queue_grew.store(true);
}

/***/
void log_once(Logger* logger, size_t* capacity)
{
  LOG_INFO(logger, "one message");
  *capacity = queue_capacity();
}

/***/
TEST_CASE("grown_queue_is_freed_instead_of_pooled")
{
  BackendOptions bo;
  bo.error_notifier = [](std::string const&) {};
  Backend::start(bo);

  auto sink = Frontend::create_or_get_sink<HeldSink>("sink");
  Logger* logger = Frontend::create_or_get_logger("logger", std::move(sink));
  size_t const initial_capacity = detail::next_power_of_two(FrontendOptions::initial_queue_capacity);

  size_t grown_capacity{0};
  std::thread{log_burst, logger, &grown_capacity}.join();
  REQUIRE_GT(grown_capacity, initial_capacity);

  // This thread takes no context of its own, so the spare stays in the pool for the next thread
  REQUIRE(Backend::flush_all(std::chrono::seconds{10}));
  while (detail::ThreadContextManager::instance().has_invalid_thread_context())
  {
    std::this_thread::yield();
  }

  size_t new_thread_capacity{0};
  std::thread{log_once, logger, &new_thread_capacity}.join();
  REQUIRE_EQ(new_thread_capacity, initial_capacity);

  Frontend::remove_logger(logger);
  Backend::stop();
}
