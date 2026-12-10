#include "call_site_latency_bench.h"
#include "SyncLog.h"
#include "log.h"

#include <stdio.h>
#include <string>
#include <string_view>

#ifdef _WIN32
  #include <tlhelp32.h>
#endif

#ifdef DISABLE_LOG_REPEAT_CHECK
  #define BTE_LOGGER_NAME "bte LOG"
#else
  #define BTE_LOGGER_NAME "bte LOG, repeats counted"
#endif

// backtest-engine's LOG: its logger thread writes every line to a file
static FILE* gLogFile = nullptr;

#ifdef _WIN32
// A Windows thread gets the process's affinity, not its creator's, so the logger thread is found by its name
static void pinLoggerThread()
{
  HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
  THREADENTRY32 entry{sizeof(entry)};
  for (BOOL more = Thread32First(snapshot, &entry); more; more = Thread32Next(snapshot, &entry))
  {
    if (entry.th32OwnerProcessID != GetCurrentProcessId())
    {
      continue;
    }
    HANDLE thread = OpenThread(THREAD_SET_INFORMATION | THREAD_QUERY_INFORMATION, FALSE, entry.th32ThreadID);
    PWSTR name = nullptr;
    if (thread != nullptr && SUCCEEDED(GetThreadDescription(thread, &name)) && wcscmp(name, L"AsyncLog") == 0)
    {
      SetThreadAffinityMask(thread, DWORD_PTR{1} << bench_cpu(5));
    }
    LocalFree(name);
    CloseHandle(thread);
  }
  CloseHandle(snapshot);
}
#endif

static void writeLine(uint32_t, std::string_view, std::string_view message)
{
  fwrite(message.data(), 1, message.size(), gLogFile);
  fputc('\n', gLogFile);
}

void bte_benchmark(std::vector<int32_t> thread_count_array, size_t num_iterations_per_thread)
{
  gLogFile = fopen("bte_call_site_latency.log", "w");
  setLogLineHook(writeLine);

  // The logger thread gets the other backends' core; on Linux from the thread whose first LOG starts it
  set_thread_affinity(5);
  LOG("Logger thread start");
  LOG();
#ifdef _WIN32
  pinLoggerThread();
#endif

#ifdef BENCH_INT_INT_DOUBLE
  auto log_func = [](uint64_t i, uint64_t j, double d)
  { LOG("Logging int: {}, int: {}, double: {}", i, j, d); };
#elif defined(BENCH_INT_INT_LITERAL)
  auto log_func = [](uint64_t i, uint64_t j, double)
  { LOG("Logging int: {}, int: {}, literal: {}", i, j, "Lorem ipsum dolor sit amet, consectetur adipiscing elit"); };
#elif defined(BENCH_INT_INT_LARGESTR)
  auto log_func = [](uint64_t i, uint64_t j, std::string const& s)
  { LOG("Logging int: {}, int: {}, string: {}", i, j, s); };
#elif defined(BENCH_MULTI_STR)
  auto log_func = [](uint64_t i, uint64_t j, BenchMultiStr const& ev)
  {
    LOG("req={} latency={:.3f}ms endpoint={} trace={} region={} status={}", ev.req_id + i + j, ev.latency_ms,
        ev.endpoint, ev.trace_id, std::string_view{ev.region_owner}, ev.status);
  };
#else
  static_assert(false,
                "define BENCH_INT_INT_DOUBLE, BENCH_INT_INT_LITERAL, BENCH_INT_INT_LARGESTR or BENCH_MULTI_STR");
#endif

  auto on_start = []()
  {
    LOG("Warm up");
    LOG();
  };

  auto on_exit = []() {};

  for (auto thread_count : thread_count_array)
  {
    run_benchmark("Logger: " BTE_LOGGER_NAME " - Benchmark: Caller Thread Latency", thread_count,
                  num_iterations_per_thread, MESSAGES_PER_ITERATION, on_start, log_func, on_exit);
  }

  LOG();
  setLogLineHook(nullptr);
  fclose(gLogFile);
}

/***/
int main(int, char*[]) { bte_benchmark(THREAD_LIST_COUNT, ITERATIONS); }
