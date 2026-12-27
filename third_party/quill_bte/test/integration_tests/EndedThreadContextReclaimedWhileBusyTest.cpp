#include "doctest/doctest.h"

#include "quill/Backend.h"
#include "quill/Frontend.h"
#include "quill/LogMacros.h"
#include "quill/core/MathUtilities.h"
#include "quill/core/ThreadContextManager.h"
#include "quill/sinks/Sink.h"

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace quill;

/**
 * Counts the live thread's lines and the ended threads' lines apart
 */
class CountingSink : public Sink
{
public:
  void write_log(LogRecord const& record) override
  {
    if (record.log_message.rfind("live", 0) == 0)
    {
      live_lines.fetch_add(1);
    }
    else
    {
      ended_lines.fetch_add(1);
    }
  }

  void flush_sink(SinkFlushReason) override {}

  std::atomic<size_t> live_lines{0};
  std::atomic<size_t> ended_lines{0};
};

/***/
void log_and_end(Logger* logger, size_t count, size_t* capacity)
{
  for (size_t i = 0; i < count; ++i)
  {
    LOG_INFO(logger, "ended thread line {}", i);
  }
  detail::ThreadContext* thread_context =
    detail::FrontendThreadState::thread_context[static_cast<size_t>(FrontendOptions::queue_type)];
  *capacity = thread_context->get_spsc_queue_union().unbounded_spsc_queue.producer_capacity();
}

/**
 * Logs until released, so that every poll of the backend finds its lines
 */
void log_until_released(Logger* logger, std::atomic<size_t>* logged, std::atomic<bool> const* release)
{
  while (!release->load())
  {
    LOG_INFO(logger, "live thread line {}", logged->load());
    logged->fetch_add(1);
  }
}

/***/
TEST_CASE("ended_thread_contexts_are_reclaimed_while_another_thread_keeps_the_backend_busy")
{
  ManualBackendWorker* backend = Backend::acquire_manual_backend_worker();
  BackendOptions bo;
  bo.error_notifier = [](std::string const&) {};
  backend->init(bo);

  auto sink = Frontend::create_or_get_sink<CountingSink>("counting_sink");
  auto& counting_sink = static_cast<CountingSink&>(*sink);
  Logger* logger = Frontend::create_or_get_logger("logger", sink);

  // Nothing is read before the polls below, so every other thread grows its queue past the initial capacity
  size_t constexpr thread_count{4};
  size_t constexpr grown_lines{12000};
  size_t constexpr few_lines{10};
  size_t const initial_capacity = detail::next_power_of_two(FrontendOptions::initial_queue_capacity);
  for (size_t i = 0; i < thread_count; ++i)
  {
    size_t capacity{0};
    std::thread{log_and_end, logger, (i % 2 == 0) ? grown_lines : few_lines, &capacity}.join();
    if (i % 2 == 0)
    {
      REQUIRE_GT(capacity, initial_capacity);
    }
  }

  // The live thread logs all the time, so the backend has no idle poll until it is released
  std::atomic<size_t> live_logged{0};
  std::atomic<bool> release{false};
  std::thread live{log_until_released, logger, &live_logged, &release};
  while (live_logged.load() == 0)
  {
    std::this_thread::yield();
  }

  auto& thread_context_manager = detail::ThreadContextManager::instance();
  size_t constexpr max_polls{1000000};
  size_t polls{0};
  while (thread_context_manager.has_invalid_thread_context() && (polls < max_polls))
  {
    backend->poll_one();
    ++polls;
  }
  bool const reclaimed = !thread_context_manager.has_invalid_thread_context();
  size_t const live_written = counting_sink.live_lines.load();
  release.store(true);
  live.join();

  REQUIRE(reclaimed);
  REQUIRE_LT(live_written, live_logged.load());

  backend->shutdown();
  REQUIRE_EQ(counting_sink.ended_lines.load(), thread_count / 2 * (grown_lines + few_lines));
  REQUIRE_EQ(counting_sink.live_lines.load(), live_logged.load());
  Frontend::remove_logger(logger);
}
