#include "doctest/doctest.h"

#include "quill/Backend.h"
#include "quill/Frontend.h"
#include "quill/LogMacros.h"
#include "quill/sinks/Sink.h"

#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

using namespace quill;

static std::atomic<bool> stop_logging{false};
static std::atomic<size_t> records_asked{0};
static std::atomic<size_t> records_logged{0};

/**
 * Asks the producer for one more record each time it writes one and waits until it is queued, so
 * the backend always finds a record it has not read. A backlog of later records stays one record
 */
class OneMoreRecordSink final : public Sink
{
public:
  void write_log(LogRecord const& record) override
  {
    records.emplace_back(record.log_statement);
    size_t const asked = records_asked.fetch_add(1) + 1;
    while ((records_logged.load() < asked) && !stop_logging.load())
    {
      std::this_thread::yield();
    }
  }

  void flush_sink(SinkFlushReason /* flush_reason */) override {}

  std::vector<std::string> records;
};

/***/
void log_when_asked(Logger* logger)
{
  while (!stop_logging.load())
  {
    size_t const logged = records_logged.load();
    if (logged < records_asked.load())
    {
      LOG_INFO(logger, "busy message {}", logged);
      records_logged.store(logged + 1);
    }
    else
    {
      std::this_thread::yield();
    }
  }
}

/***/
void wait_while_held(std::atomic<bool> const* hold)
{
  while (hold->load())
  {
    std::this_thread::yield();
  }
}

/**
 * A request taken before the backend decoded a TSC record, and so before its clock exists, ends
 * while a thread keeps logging
 */
TEST_CASE("flush_all_ends_while_a_thread_keeps_logging")
{
  // The first poll waits, so the request is taken before any record is decoded
  std::atomic<bool> hold{true};
  BackendOptions bo;
  bo.error_notifier = [](std::string const&) {};
  bo.backend_worker_on_poll_begin = [&hold]() { wait_while_held(&hold); };
  Backend::start(bo);

  auto sink = Frontend::create_or_get_sink<OneMoreRecordSink>("flush_all_while_logging_sink");
  Logger* logger = Frontend::create_or_get_logger("flush_all_while_logging", sink,
                                                  PatternFormatterOptions{"%(message)"});

  LOG_INFO(logger, "before the request");
  std::thread producer{log_when_asked, logger};

  uint64_t const request = Backend::request_flush_all();
  hold.store(false);

  bool served{false};
  for (int i = 0; (request != 0) && (i < 1000) && !served; ++i)
  {
    served = Backend::wait_flush_all(request, std::chrono::milliseconds{10});
  }
  stop_logging.store(true);
  producer.join();

  // The backend's poll callback reads hold, so the backend stops before an assertion can leave the scope
  Frontend::remove_logger(logger);
  Backend::stop();

  REQUIRE_NE(request, 0u);
  REQUIRE(served);
  REQUIRE_FALSE(sink->records.empty());
  REQUIRE_EQ(sink->records.front(), std::string{"before the request\n"});
}
