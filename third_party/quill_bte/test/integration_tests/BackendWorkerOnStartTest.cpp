#include "doctest/doctest.h"

#include "quill/Backend.h"
#include "quill/Frontend.h"
#include "quill/core/Rdtsc.h"
#include "quill/core/ThreadContextManager.h"
#include "quill/sinks/Sink.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <string>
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

static constexpr MacroMetadata compact_metadata{
  "", "", "{}", nullptr, LogLevel::Info, MacroMetadata::Event::Log};

// The record's tagged word, then one uint32_t
static void decode_compact(std::byte*& data, DynamicFormatArgStore& args_store, detail::ThreadContext&,
                           MacroMetadata const*&)
{
  uint32_t value;
  std::memcpy(&value, data + sizeof(uint64_t), sizeof(value));
  data += sizeof(uint64_t) + sizeof(value);
  args_store.push_back(value);
}

static void end_compact_queue(detail::ThreadContext&) {}

static std::atomic<uint32_t> start_thread_id{0};
static std::atomic<bool> start_on_backend_thread{false};
static std::atomic<uint64_t> start_flush_request{1};

// Runs on the backend thread before it reads the options, and gives it the logger for compact records
static void create_compact_logger(BackendOptions& options)
{
  start_thread_id.store(detail::get_thread_id());
  // A flush asked for here would wait for this thread, so it is refused, as on the backend thread later
  start_on_backend_thread.store(detail::LoggerBase::is_current_thread_backend_thread());
  start_flush_request.store(Backend::request_flush_all());
  auto sink = Frontend::create_or_get_sink<MessageSink>("message_sink");
  options.compact_logger = Frontend::create_or_get_logger("logger", sink, PatternFormatterOptions{"%(message)"});
}

/***/
TEST_CASE("backend_worker_on_start")
{
  BackendOptions bo;
  bo.error_notifier = [](std::string const&) {};
  bo.compact_decoder = decode_compact;
  bo.compact_queue_end = end_compact_queue;
  bo.compact_metadata = &compact_metadata;
  bo.backend_worker_on_start = create_compact_logger;
  Backend::start(bo);

  detail::QueueProducer<size_t>& producer = detail::get_local_thread_context<FrontendOptions>()
                                              ->get_spsc_queue<FrontendOptions::queue_type>()
                                              .producer();
  size_t constexpr size = detail::align_queue_record_size(2 * sizeof(uint64_t) + sizeof(uint32_t));
  REQUIRE_GE(producer.reader_pos_cache_plus_capacity - producer.writer_pos, size);
  std::byte* record = producer.storage + (producer.writer_pos & producer.mask);
  uint64_t const timestamp = detail::rdtsc();
  uint64_t const tag = 1;
  uint32_t const value = 7;
  std::memcpy(record, &timestamp, sizeof(timestamp));
  std::memcpy(record + sizeof(uint64_t), &tag, sizeof(tag));
  std::memcpy(record + 2 * sizeof(uint64_t), &value, sizeof(value));
  producer.writer_pos += size;
  producer.atomic_writer_pos.store(producer.writer_pos, std::memory_order_release);

  REQUIRE(Backend::flush_all(std::chrono::seconds{10}));

  // The hook ran on the backend thread, and the record was written with the logger it created
  REQUIRE_EQ(start_thread_id.load(), Backend::get_thread_id());
  REQUIRE(start_on_backend_thread.load());
  REQUIRE_EQ(start_flush_request.load(), 0u);
  auto const* message_sink = static_cast<MessageSink*>(Frontend::get_sink("message_sink").get());
  REQUIRE_EQ(message_sink->messages, std::vector<std::string>{"7"});

  Frontend::remove_logger(Frontend::get_logger("logger"));
  Backend::stop();
}
