#include "doctest/doctest.h"

#include "quill/Backend.h"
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
