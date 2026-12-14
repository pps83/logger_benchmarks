#include "doctest/doctest.h"

#include "quill/Backend.h"
#include "quill/BackendTscClock.h"
#include "quill/Frontend.h"
#include "quill/LogMacros.h"
#include "quill/core/QuillError.h"
#include "quill/core/Rdtsc.h"
#include "quill/sinks/Sink.h"

#include <chrono>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

using namespace quill;

/**
 * Keeps the timestamp of each log statement
 */
class TimestampSink : public Sink
{
public:
  void write_log(LogRecord const& record) override { timestamps.push_back(record.log_timestamp); }

  void flush_sink(SinkFlushReason) override {}

  std::vector<uint64_t> timestamps;
};

/**
 * The raw value reaches the sink, and no clock is made, whose calibration would delay the first record by 10 ms
 */
TEST_CASE("raw_rdtsc_timestamps")
{
  BackendOptions bo;
  bo.error_notifier = [](std::string const&) {};
  bo.raw_rdtsc_timestamps = true;
  bo.log_timestamp_ordering_grace_period = std::chrono::microseconds{0};
  Backend::start(bo);

  auto sink = Frontend::create_or_get_sink<TimestampSink>("timestamp_sink");
  Logger* logger = Frontend::create_or_get_logger("logger", sink);

  uint64_t const before = detail::rdtsc();
  LOG_INFO(logger, "one line");
  uint64_t const after = detail::rdtsc();
  logger->flush_log();

  std::vector<uint64_t> const& timestamps = static_cast<TimestampSink*>(sink.get())->timestamps;
  REQUIRE_EQ(timestamps.size(), size_t{1});
  REQUIRE_GE(timestamps[0], before);
  REQUIRE_LE(timestamps[0], after);
  REQUIRE_EQ(Backend::convert_rdtsc_to_epoch_time(detail::rdtsc()), 0u);

  Frontend::remove_logger(logger);
  Backend::stop();
}

/**
 * The interval at which the backend would set its clock does not matter when it has none
 */
TEST_CASE("raw_rdtsc_timestamps_fall_back_to_the_system_clock_with_a_long_sleep")
{
  BackendOptions bo;
  bo.error_notifier = [](std::string const&) {};
  bo.raw_rdtsc_timestamps = true;
  bo.log_timestamp_ordering_grace_period = std::chrono::microseconds{0};
  bo.sleep_duration = std::chrono::seconds{1};
  bo.rdtsc_resync_interval = std::chrono::milliseconds{500};
  Backend::start(bo);

  auto const before = std::chrono::system_clock::now().time_since_epoch();
  auto const now = BackendTscClock::now().time_since_epoch();
  auto const after = std::chrono::system_clock::now().time_since_epoch();
  bool const in_order = (now >= before) && (now <= after);
  auto const converted = BackendTscClock::to_time_point(BackendTscClock::rdtsc()).time_since_epoch().count();

  Backend::stop();

  REQUIRE(in_order);
  REQUIRE_EQ(converted, 0);
}

/**
 * A grace period compares wall times, which raw timestamps are not
 */
TEST_CASE("raw_rdtsc_timestamps_refuse_a_grace_period")
{
  BackendOptions bo;
  bo.error_notifier = [](std::string const&) {};
  bo.raw_rdtsc_timestamps = true;
  bo.log_timestamp_ordering_grace_period = std::chrono::microseconds{5};
  REQUIRE_THROWS_AS(Backend::start(bo), QuillError);
}
