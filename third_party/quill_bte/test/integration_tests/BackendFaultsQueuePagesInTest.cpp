#include "doctest/doctest.h"

#include "quill/Backend.h"
#include "quill/Frontend.h"
#include "quill/LogMacros.h"
#include "quill/core/ThreadContextManager.h"
#include "quill/sinks/Sink.h"

#include <cstddef>

#if defined(__linux__)
  #include <sys/mman.h>
  #include <unistd.h>
#elif defined(_WIN32)
  #define PSAPI_VERSION 2
  #if !defined(NOMINMAX)
    #define NOMINMAX
  #endif
  #include <windows.h>
  #include <psapi.h>
#endif

using namespace quill;

class NullSink : public Sink
{
public:
  void write_log(LogRecord const&) override {}

  void flush_sink(SinkFlushReason) override {}
};

#if defined(__linux__) || defined(_WIN32)
static size_t page_size()
{
  #if defined(__linux__)
  return static_cast<size_t>(::sysconf(_SC_PAGESIZE));
  #else
  SYSTEM_INFO info{};
  ::GetSystemInfo(&info);
  return info.dwPageSize;
  #endif
}

/** @param page the start of a page */
static bool page_is_resident(std::byte* page)
{
  #if defined(__linux__)
  unsigned char resident{0};
  REQUIRE_EQ(::mincore(page, 1u, &resident), 0);
  return (resident & 1u) != 0;
  #else
  PSAPI_WORKING_SET_EX_INFORMATION info{};
  info.VirtualAddress = page;
  REQUIRE(::QueryWorkingSetEx(::GetCurrentProcess(), &info, sizeof(info)));
  return info.VirtualAttributes.Valid != 0;
  #endif
}
#endif

/***/
TEST_CASE("backend_faults_in_the_pages_of_a_queue_made_without_prefault")
{
  // The logger's options are claimed first: the queue's own capacity would otherwise be the application's
  detail::check_frontend_options(detail::FrontendOptionsValues::of<FrontendOptions>());

  constexpr size_t capacity{1024u * 1024u};
  detail::FrontendOptionsValues options = detail::FrontendOptionsValues::of<FrontendOptions>();
  options.initial_queue_capacity = capacity;
  options.prefault_queue = false;
  detail::ThreadContext* const thread_context = detail::get_scoped_thread_context_impl(options);
  std::byte* const storage = thread_context->get_spsc_queue<FrontendOptions::queue_type>().producer_storage();

#if defined(__linux__) || defined(_WIN32)
  REQUIRE_FALSE(page_is_resident(storage + capacity - page_size()));
#endif

  BackendOptions bo;
  bo.error_notifier = [](std::string const&) {};
  Backend::start(bo);

  auto sink = Frontend::create_or_get_sink<NullSink>("null_sink");
  Logger* logger = Frontend::create_or_get_logger("logger", sink);
  LOG_INFO(logger, "the first record of the queue");
  logger->flush_log();

#if defined(__linux__) || defined(_WIN32)
  // The last page of the logical queue region, and the first page of the scratch space
  REQUIRE(page_is_resident(storage + capacity - page_size()));
  REQUIRE(page_is_resident(storage + capacity));
#else
  (void)storage;
#endif

  Frontend::remove_logger(logger);
  Backend::stop();
}
