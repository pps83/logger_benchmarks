#include "doctest/doctest.h"

#include "quill/Backend.h"
#include "quill/Frontend.h"
#include "quill/LogMacros.h"
#include "quill/sinks/NullSink.h"

#include <thread>

using namespace quill;

/***/
TEST_CASE("frontend_options_capacity_mix")
{
  auto sink = Frontend::create_or_get_sink<NullSink>("frontend_options_capacity_mix_sink");
  Logger* logger = Frontend::create_or_get_logger("frontend_options_capacity_mix_logger", sink);

  Backend::start();

  // Another thread makes its queue smaller than the loggers' FrontendOptions say, and logs through it
  constexpr size_t small_capacity = 4096;
  size_t queue_capacity{0};
  std::thread{[&]()
              {
                detail::FrontendOptionsValues options = detail::FrontendOptionsValues::of<FrontendOptions>();
                options.initial_queue_capacity = small_capacity;
                detail::ThreadContext* context = detail::get_scoped_thread_context_impl(options);
                queue_capacity = context->get_spsc_queue_union().unbounded_spsc_queue.capacity();
                LOG_INFO(logger, "from a small queue");
              }}
    .join();

  REQUIRE_EQ(queue_capacity, small_capacity);
  LOG_INFO(logger, "from the default queue");
  logger->flush_log();

  Backend::stop();
}
