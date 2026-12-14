#include "doctest/doctest.h"

#include "quill/Backend.h"
#include "quill/Frontend.h"
#include "quill/LogMacros.h"
#include "quill/UserClockSource.h"
#include "quill/sinks/Sink.h"

#include <atomic>
#include <chrono>
#include <string>
#include <string_view>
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
    if (std::string_view{record.log_statement}.substr(0, 4) == "busy")
    {
      busy_records.fetch_add(1);
    }
    else
    {
      earlier_records.fetch_add(1);
    }

    size_t const asked = records_asked.fetch_add(1) + 1;
    while ((records_logged.load() < asked) && !stop_logging.load())
    {
      std::this_thread::yield();
    }
  }

  void flush_sink(SinkFlushReason /* flush_reason */) override {}

  std::atomic<size_t> busy_records{0};
  std::atomic<size_t> earlier_records{0};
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

/** Its records sort before every record of the other clocks */
class StoppedClock final : public UserClockSource
{
public:
  uint64_t now() const noexcept override { return 1; }
};

/** At most this many records of a thread are read before one of them is written */
static constexpr size_t transit_limit = 8;

/**
 * A request ends, with every record from before it written, while a thread keeps logging through a
 * logger with this clock
 */
void check_flush_all_ends(std::string const& name, ClockSource clock_source, size_t number_of_records)
{
  stop_logging.store(false);
  records_asked.store(0);
  records_logged.store(0);

  // The first poll waits, so the request is taken before any record is decoded
  std::atomic<bool> hold{true};
  BackendOptions bo;
  bo.error_notifier = [](std::string const&) {};
  bo.backend_worker_on_poll_begin = [&hold]() { wait_while_held(&hold); };
  bo.transit_event_buffer_initial_capacity = transit_limit;
  bo.transit_events_soft_limit = transit_limit;
  bo.transit_events_hard_limit = transit_limit;
  Backend::start(bo);

  auto sink = Frontend::create_or_get_sink<OneMoreRecordSink>(name + "_sink");
  Logger* logger = Frontend::create_or_get_logger(name, sink, PatternFormatterOptions{"%(message)"});
  Logger* busy_logger = Frontend::create_or_get_logger(
    name + "_busy", sink, PatternFormatterOptions{"%(message)"}, clock_source);

  LOG_INFO(busy_logger, "busy before the request");
  for (size_t i = 0; i < number_of_records; ++i)
  {
    LOG_INFO(logger, "before the request {}", i);
  }
  std::thread producer{log_when_asked, busy_logger};

  uint64_t const request = Backend::request_flush_all();
  hold.store(false);

  bool served{false};
  for (int i = 0; (request != 0) && (i < 1000) && !served; ++i)
  {
    served = Backend::wait_flush_all(request, std::chrono::milliseconds{10});
  }
  size_t const written = sink->earlier_records.load();
  stop_logging.store(true);
  producer.join();

  // The backend's poll callback reads hold, so the backend stops before an assertion can leave the scope
  Frontend::remove_logger(busy_logger);
  Frontend::remove_logger(logger);
  Backend::stop();

  REQUIRE_NE(request, 0u);
  REQUIRE(served);
  REQUIRE_EQ(written, number_of_records);
}

/**
 * A request taken before the backend decoded a TSC record, and so before its clock exists, ends
 * while a thread keeps logging
 */
TEST_CASE("flush_all_ends_while_a_thread_keeps_logging")
{
  check_flush_all_ends("flush_all_tsc", ClockSource::tsc(), 1);
}

/**
 * The times of a custom clock do not tell which of its records were logged before the request, and
 * all of them can sort before the records of a thread that has more than can be read at once
 */
TEST_CASE("flush_all_ends_while_a_thread_keeps_logging_with_its_own_clock")
{
  StoppedClock clock;
  for (size_t const number_of_records : {size_t{1}, transit_limit, transit_limit + 1, 5 * transit_limit})
  {
    check_flush_all_ends("flush_all_user_" + std::to_string(number_of_records),
                         ClockSource::custom(clock), number_of_records);
  }
}

/** Holds the backend in the write of the first record, and notes what was written by the end of a flush_all */
class HeldSink final : public Sink
{
public:
  void write_log(LogRecord const& record) override
  {
    records.emplace_back(record.log_statement);
    entered.store(true);
    while (!released.load())
    {
      std::this_thread::yield();
    }
  }

  void flush_sink(SinkFlushReason flush_reason) override
  {
    if ((flush_reason == SinkFlushReason::Explicit) && (written_by_the_first_flush == 0))
    {
      written_by_the_first_flush = records.size();
    }
  }

  std::atomic<bool> entered{false};
  std::atomic<bool> released{false};
  std::vector<std::string> records;
  size_t written_by_the_first_flush{0};
};

/***/
void log_before_and_after_the_request(Logger* logger, size_t number_of_records,
                                      std::atomic<bool>* queued, std::atomic<bool> const* go_on)
{
  for (size_t i = 0; i < number_of_records; ++i)
  {
    LOG_INFO(logger, "B before {}", i);
  }
  queued->store(true);
  while (!go_on->load())
  {
    std::this_thread::yield();
  }
  LOG_INFO(logger, "B after");
}

/**
 * The records that two threads log while a request is served are not part of it, however many
 * records it has, and keep the order of their times
 */
TEST_CASE("flush_all_leaves_the_records_after_the_request_to_the_next_poll")
{
  // Around each multiple of what is read of a thread at once, then so many that the queue grows
  std::vector<size_t> numbers_of_records;
  for (size_t i = 1; i <= 6; ++i)
  {
    numbers_of_records.insert(numbers_of_records.end(),
                              {i * transit_limit - 1, i * transit_limit, i * transit_limit + 1});
  }
  numbers_of_records.push_back(10'000);

  for (size_t const number_of_records : numbers_of_records)
  {
    std::atomic<bool> hold{true};
    BackendOptions bo;
    bo.error_notifier = [](std::string const&) {};
    bo.backend_worker_on_poll_begin = [&hold]() { wait_while_held(&hold); };
    bo.transit_event_buffer_initial_capacity = transit_limit;
    bo.transit_events_soft_limit = transit_limit;
    bo.transit_events_hard_limit = transit_limit;
    Backend::start(bo);

    std::string const name = "flush_all_order_" + std::to_string(number_of_records);
    auto sink = Frontend::create_or_get_sink<HeldSink>(name + "_sink");
    Logger* logger = Frontend::create_or_get_logger(
      name, sink, PatternFormatterOptions{"%(message)"}, ClockSource::system());

    LOG_INFO(logger, "A before");
    std::atomic<bool> queued{false};
    std::atomic<bool> go_on{false};
    std::thread other{log_before_and_after_the_request, logger, number_of_records, &queued, &go_on};
    while (!queued.load())
    {
      std::this_thread::yield();
    }

    uint64_t const request = Backend::request_flush_all();
    hold.store(false);
    while (!sink->entered.load())
    {
      std::this_thread::yield();
    }

    LOG_INFO(logger, "A after");
    auto const logged_at = std::chrono::system_clock::now();
    while (std::chrono::system_clock::now() == logged_at)
    {
    }
    go_on.store(true);
    other.join();
    sink->released.store(true);

    bool const served = Backend::wait_flush_all(request, std::chrono::seconds{30});
    bool const served_again = Backend::flush_all(std::chrono::seconds{30});
    Frontend::remove_logger(logger);
    Backend::stop();

    REQUIRE(served);
    REQUIRE(served_again);
    REQUIRE_EQ(sink->written_by_the_first_flush, number_of_records + 1);
    REQUIRE_EQ(sink->records.size(), number_of_records + 3);
    REQUIRE_EQ(sink->records.front(), "A before\n");
    for (size_t i = 0; i < number_of_records; ++i)
    {
      REQUIRE_EQ(sink->records[i + 1], "B before " + std::to_string(i) + "\n");
    }
    REQUIRE_EQ(sink->records[number_of_records + 1], "A after\n");
    REQUIRE_EQ(sink->records[number_of_records + 2], "B after\n");
  }
}

/** The longest wait does not overflow into none */
TEST_CASE("the_longest_timeout_does_not_elapse")
{
  auto const start = std::chrono::steady_clock::now();
  auto const longest = (std::chrono::nanoseconds::max)();
  REQUIRE_FALSE(detail::BackendWorker::has_elapsed(start, start, longest));
  REQUIRE_FALSE(detail::BackendWorker::has_elapsed(start, start + std::chrono::hours{24}, longest));
  REQUIRE(detail::BackendWorker::has_elapsed(start, start, std::chrono::nanoseconds{0}));
  REQUIRE_FALSE(detail::BackendWorker::has_elapsed(start, start + std::chrono::milliseconds{9}, std::chrono::milliseconds{10}));
  REQUIRE(detail::BackendWorker::has_elapsed(start, start + std::chrono::milliseconds{10}, std::chrono::milliseconds{10}));
}
