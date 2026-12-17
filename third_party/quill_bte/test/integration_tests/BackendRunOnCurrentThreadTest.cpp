#include "doctest/doctest.h"

#include "quill/Backend.h"
#include "quill/Frontend.h"
#include "quill/LogMacros.h"
#include "quill/backend/ThreadUtilities.h"
#include "quill/sinks/Sink.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

using namespace quill;

/**
 * Keeps each message
 */
class MessageSink : public Sink
{
public:
  void write_log(LogRecord const& record) override { messages.emplace_back(record.log_message); }

  void flush_sink(SinkFlushReason) override {}

  std::vector<std::string> messages;
};

static std::atomic<uint32_t> running_thread_id{0};

/***/
TEST_CASE("backend_run_on_current_thread")
{
  auto sink = Frontend::create_or_get_sink<MessageSink>("message_sink");
  Logger* logger = Frontend::create_or_get_logger("logger", sink, PatternFormatterOptions{"%(message)"});

  uint32_t backend_thread_id{0};
  std::thread backend_thread(
    [&backend_thread_id]()
    {
      BackendOptions bo;
      bo.error_notifier = [](std::string const&) {};
      bo.backend_worker_on_start = [](BackendOptions&) { running_thread_id.store(detail::get_thread_id()); };
      backend_thread_id = detail::get_thread_id();
      Backend::run(bo);
    });

  // Logged before the backend runs too
  LOG_INFO(logger, "line {}", 1);
  while (running_thread_id.load() == 0)
  {
    std::this_thread::yield();
  }
  LOG_INFO(logger, "line {}", 2);
  REQUIRE(Backend::flush_all(std::chrono::seconds{10}));

  // The backend ran on the thread that called run(), and stop() ends that call
  REQUIRE_EQ(Backend::get_thread_id(), running_thread_id.load());
  Backend::stop();
  backend_thread.join();
  REQUIRE_EQ(running_thread_id.load(), backend_thread_id);

  auto const* message_sink = static_cast<MessageSink*>(sink.get());
  REQUIRE_EQ(message_sink->messages, std::vector<std::string>{"line 1", "line 2"});
}
