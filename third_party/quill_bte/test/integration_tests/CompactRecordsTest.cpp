#include "doctest/doctest.h"

#include "quill/Backend.h"
#include "quill/Frontend.h"
#include "quill/LogMacros.h"
#include "quill/core/BoundedSPSCQueue.h"
#include "quill/core/Rdtsc.h"
#include "quill/core/ThreadContextManager.h"
#include "quill/sinks/Sink.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

using namespace quill;

/**
 * Keeps each message
 */
class MessageSink : public Sink
{
public:
  void write_log(LogRecord const& record) override
  {
    messages.emplace_back(record.log_message);
    metadata.push_back(record.log_metadata);
  }

  void flush_sink(SinkFlushReason) override {}

  std::vector<std::string> messages;
  std::vector<MacroMetadata const*> metadata;
};

static constexpr MacroMetadata compact_metadata{
  "", "", "{}", nullptr, LogLevel::Info, MacroMetadata::Event::Log};

// What the decoder gives an odd value, so that the sink can tell it apart
static constexpr MacroMetadata odd_metadata{
  "", "", "{}", nullptr, LogLevel::Info, MacroMetadata::Event::Log};

static std::vector<std::string> decoded_thread_ids;
static std::vector<uint32_t> previous_values;
static std::vector<std::string> ended_thread_ids;

// The record's tagged word, then one uint32_t; the queue's state is the previous record, which the queue keeps
static void decode_compact(std::byte*& data, DynamicFormatArgStore& args_store, detail::ThreadContext& thread_context,
                           MacroMetadata const*& metadata)
{
  std::byte* const record = data - sizeof(uint64_t);
  if (auto const* previous = static_cast<std::byte const*>(thread_context.compact_queue_state()))
  {
    uint32_t previous_value;
    std::memcpy(&previous_value, previous + 2 * sizeof(uint64_t), sizeof(previous_value));
    previous_values.push_back(previous_value);
  }
  thread_context.compact_queue_state() = record;

  uint32_t value;
  std::memcpy(&value, data + sizeof(uint64_t), sizeof(value));
  data += sizeof(uint64_t) + sizeof(value);
  args_store.push_back(value);
  decoded_thread_ids.emplace_back(thread_context.thread_id());
  if (value % 2 != 0)
  {
    metadata = &odd_metadata;
  }
}

static void end_compact_queue(detail::ThreadContext& thread_context)
{
  ended_thread_ids.emplace_back(thread_context.thread_id());
}

/***/
TEST_CASE("compact_records")
{
  auto sink = Frontend::create_or_get_sink<MessageSink>("message_sink");
  Logger* logger = Frontend::create_or_get_logger("logger", sink, PatternFormatterOptions{"%(message)"});

  BackendOptions bo;
  bo.error_notifier = [](std::string const&) {};
  bo.compact_decoder = decode_compact;
  bo.compact_queue_end = end_compact_queue;
  bo.compact_metadata = &compact_metadata;
  bo.compact_logger = logger;
  Backend::start(bo);

  // The thread's first log sets up its queue
  LOG_INFO(logger, "regular {}", 1);

  detail::ThreadContext* const thread_context =
    detail::FrontendThreadState::thread_context[static_cast<size_t>(FrontendOptions::queue_type)];
  auto& queue = thread_context->get_spsc_queue<FrontendOptions::queue_type>();
  detail::BoundedSPSCQueue::Writer& writer = queue.producer_writer();

  for (uint32_t i = 0; i < 3; ++i)
  {
    size_t constexpr size = detail::align_queue_record_size(2 * sizeof(uint64_t) + sizeof(uint32_t));
    REQUIRE_GE(writer.reader_pos_cache_plus_capacity - writer.writer_pos, size);

    std::byte* record = queue.producer_storage() + (writer.writer_pos & queue.producer_mask());
    uint64_t const timestamp = detail::rdtsc();
    uint64_t const tag = 1;
    std::memcpy(record, &timestamp, sizeof(timestamp));
    std::memcpy(record + sizeof(uint64_t), &tag, sizeof(tag));
    std::memcpy(record + 2 * sizeof(uint64_t), &i, sizeof(i));
    writer.writer_pos += size;
    queue.producer_atomic_writer_pos().store(writer.writer_pos, std::memory_order_release);
  }

  LOG_INFO(logger, "regular {}", 2);
  logger->flush_log();

  std::vector<std::string> const expected{"regular 1", "0", "1", "2", "regular 2"};
  auto const* message_sink = static_cast<MessageSink*>(sink.get());
  REQUIRE_EQ(message_sink->messages, expected);

  // Each compact record is decoded with its thread's context, and the decoder's metadata reaches the sink
  std::string const thread_id{thread_context->thread_id()};
  REQUIRE_EQ(decoded_thread_ids, std::vector<std::string>(3, thread_id));
  REQUIRE_EQ(message_sink->metadata[1], &compact_metadata);
  REQUIRE_EQ(message_sink->metadata[2], &odd_metadata);
  REQUIRE_EQ(message_sink->metadata[3], &compact_metadata);

  // The decoder read each record's predecessor again, still whole in the queue
  REQUIRE_EQ(previous_values, std::vector<uint32_t>{0, 1});

  Frontend::remove_logger(logger);
  Backend::stop();

  // The stop ends the queue's state
  REQUIRE_EQ(ended_thread_ids, std::vector<std::string>{thread_id});
}
