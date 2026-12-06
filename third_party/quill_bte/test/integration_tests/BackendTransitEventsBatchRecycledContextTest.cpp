#include "doctest/doctest.h"

#include "quill/Backend.h"
#include "quill/Frontend.h"
#include "quill/LogMacros.h"
#include "quill/UserClockSource.h"
#include "quill/sinks/Sink.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

using namespace quill;

namespace
{
class RecycledContextClock : public UserClockSource
{
public:
  uint64_t now() const noexcept override { return _timestamp.load(std::memory_order_relaxed); }

  void set_timestamp(uint64_t timestamp) { _timestamp.store(timestamp, std::memory_order_relaxed); }

private:
  std::atomic<uint64_t> _timestamp{0};
};

/**
 * Keeps the records in the order the backend writes them. While it writes record 10 it waits for
 * another thread to log, so that a record arrives in the middle of a batch.
 */
class RecycledContextSink final : public Sink
{
public:
  void write_log(LogRecord const& record) override
  {
    records.emplace_back(record.log_statement);

    if (record.log_statement == "record 10\n")
    {
      record_10_written.store(true);

      while (!record_logged_during_batch.load())
      {
        std::this_thread::yield();
      }
    }
  }

  void flush_sink(SinkFlushReason /* flush_reason */) override {}

  std::vector<std::string> records;
  std::atomic<bool> record_10_written{false};
  std::atomic<bool> record_logged_during_batch{false};
};
} // namespace

/**
 * A thread that starts logging during a batch on a context recycled from an exited thread, which
 * keeps its transit buffer, is read before the batch writes its next record, as a thread on a new
 * context is
 */
TEST_CASE("backend_transit_events_batch_reads_a_recycled_context")
{
  BackendOptions backend_options;
  backend_options.transit_event_buffer_initial_capacity = 2;
  backend_options.transit_events_soft_limit = 1;
  backend_options.transit_events_hard_limit = 2;
  backend_options.sleep_duration = std::chrono::nanoseconds{0};
  backend_options.log_timestamp_ordering_grace_period = std::chrono::microseconds{0};

  ManualBackendWorker* manual_backend_worker = Backend::acquire_manual_backend_worker();
  manual_backend_worker->init(backend_options);

  auto sink = Frontend::create_or_get_sink<RecycledContextSink>(
    "backend_transit_events_batch_recycled_context_sink");

  RecycledContextClock clock;
  Logger* logger = Frontend::create_or_get_logger("backend_transit_events_batch_recycled_context_logger",
                                                  sink, PatternFormatterOptions{"%(message)"},
                                                  ClockSource::custom(clock));

  auto const log_record = [logger, &clock](uint64_t timestamp)
  {
    clock.set_timestamp(timestamp);
    LOG_INFO(logger, "record {}", timestamp);
  };

  // The backend writes these threads' records and pools their contexts with their transit buffers
  std::thread{[&log_record]() { log_record(1); }}.join();
  std::thread{[&log_record]() { log_record(2); }}.join();
  manual_backend_worker->poll();
  manual_backend_worker->poll();

  std::thread first_thread{[&log_record]()
                           {
                             for (uint64_t const timestamp : {10u, 20u, 30u, 40u})
                             {
                               log_record(timestamp);
                             }
                           }};
  first_thread.join();

  // Takes the other recycled context, and logs while the backend writes record 10
  std::thread second_thread{[&log_record, &sink]()
                            {
                              while (!sink->record_10_written.load())
                              {
                                std::this_thread::yield();
                              }

                              log_record(15);
                              sink->record_logged_during_batch.store(true);
                            }};

  manual_backend_worker->poll();
  second_thread.join();
  manual_backend_worker->poll();

  std::vector<std::string> expected_records;
  for (uint64_t const timestamp : {1u, 2u, 10u, 15u, 20u, 30u, 40u})
  {
    expected_records.push_back("record " + std::to_string(timestamp) + "\n");
  }

  REQUIRE_EQ(sink->records, expected_records);

  Frontend::remove_logger(logger);
  manual_backend_worker->poll();
  manual_backend_worker->shutdown();
}
