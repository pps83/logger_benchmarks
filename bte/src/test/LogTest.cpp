#include <gtest/gtest.h>
#include "format.h"
#include "FmtArgs.h"
#include "sysutil.h"
#include "TestFile.h"
#include "date.h"
#include "AsyncLog.h"
#include "SyncLog.h"
#include "DestructionManager.h"
#include "debug.h"
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <atomic>
#include <charconv>
#include <chrono>
#include <exception>
#include <filesystem>
#include <format>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <share.h>
#include <windows.h>
#include <psapi.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <unistd.h>
#endif
#ifdef _MSC_VER
#include <crtdbg.h>
#endif

#ifdef _WIN32
static const char kNullDevice[] = "NUL";
#else
static const char kNullDevice[] = "/dev/null";
#endif

using logdetail::literalArgs;
using logdetail::quotedArgs;
static_assert(quotedArgs<literalArgs("\"x\", 5"), 2>() == std::array<bool, 2> {true, false});
static_assert(quotedArgs<literalArgs("\"a, \\\"b\", c"), 2>() == std::array<bool, 2> {true, false});
static_assert(quotedArgs<literalArgs("f(\"a\", \"b\")"), 1>() == std::array<bool, 1> {false});
static_assert(quotedArgs<literalArgs("\"a\", std::pair<int, int> {}"), 2>() == std::array<bool, 2> {false, false});
static_assert(quotedArgs<literalArgs("\"BUY\" == side ? label : \"N/A\""), 1>() == std::array<bool, 1> {false});
static_assert(quotedArgs<literalArgs("\"a\" \"b\", \"c\"s"), 2>() == std::array<bool, 2> {true, false});
static_assert(logdetail::isLiteralSpelling("\"a\" \"b\"") && !logdetail::isLiteralSpelling("\"a\"[0]"));
static_assert(quotedArgs<literalArgs("R\"(\", \"fake\", )\", label"), 2>() == std::array<bool, 2> {false, false});
static_assert(quotedArgs<literalArgs("\"a\", u8R\"x(b)x\""), 2>() == std::array<bool, 2> {false, false});
// Lists without a literal are one template argument, so LOGs that differ only in their arguments' text share their code
static_assert(literalArgs("a, b") == literalArgs("first(), second<int, int>()"));

static_assert(logdetail::checkPrintf<int>("cpu %d%") == logdetail::PrintfCheck::LonePercent);
static_assert(logdetail::checkPrintf<int>("cpu %d%%") == logdetail::PrintfCheck::Ok);

// The count of a line "repeated N times: <line>"
static size_t repeatsIn(std::string_view message, std::string_view line)
{
    const std::string_view label = "repeated ";
    if (!message.starts_with(label))
        return 0;
    size_t repeats = 0;
    const char* end = std::from_chars(message.data() + label.size(), message.data() + message.size(), repeats).ptr;
    std::string_view rest = message.substr(static_cast<size_t>(end - message.data()));
    const std::string_view unit = " times: ";
    return rest.starts_with(unit) && rest.substr(unit.size()) == line ? repeats : 0;
}

// Each test logs in a child process with its own log file (LOG_FILE) and reads the file after the child exits
class LogTest : public testing::Test
{
protected:
    // The logger thread reads LOG_FILE when it opens its file: opened here, before a test changes the variable
    static void SetUpTestSuite()
    {
        if (!GTEST_FLAG_GET(internal_run_death_test).empty())
            return; // the child
        LOG("LogTest suite starting");
        LOG();
    }

    void SetUp() override
    {
        if (!GTEST_FLAG_GET(internal_run_death_test).empty())
            return; // the child
        if (const char* given = getenv("LOG_FILE"))
            givenLogFile = given;
        const std::string name = fmtStr("log-test-%u-%llu.txt", currentProcessId(), (unsigned long long)timeMicro());
        logFile = (std::filesystem::temp_directory_path() / name).string();
        setenv("LOG_FILE", logFile.c_str(), 1);
    }

    void TearDown() override
    {
        if (logFile.empty())
            return;
        remove(logFile.c_str());
        if (givenLogFile.empty())
            unsetenv("LOG_FILE");
        else
            setenv("LOG_FILE", givenLogFile.c_str(), 1);
    }

    std::string logged() const
    {
        std::string content;
        readTestFile(logFile, content);
        return content;
    }

    static size_t count(std::string_view text, std::string_view part)
    {
        size_t found = 0;
        for (size_t at = text.find(part); at != std::string_view::npos; at = text.find(part, at + part.size()))
            ++found;
        return found;
    }

    // The repeats of `line` over all its count lines: a pause of the logging thread splits one run into several
    static size_t repeatsOf(std::string_view text, std::string_view line)
    {
        size_t total = 0;
        for (size_t at = text.find("repeated "); at != std::string_view::npos; at = text.find("repeated ", at + 1))
            total += repeatsIn(text.substr(at, text.find('\n', at) - at), line);
        return total;
    }

    // Written as lines of their own or counted
    static size_t occurrencesOf(std::string_view text, const std::string& line)
    {
        return count(text, line + "\n") - count(text, ": " + line + "\n") + repeatsOf(text, line);
    }

    std::string logFile;
    std::string givenLogFile; // the LOG_FILE the test program was given, back after each test
};

struct LogsInDestructor
{
    const char* text;

    ~LogsInDestructor()
    {
        LOG(text);
    }
};

// A line written synchronously is in the file after the flush; one queued to a logger that ended never gets there
struct LogsAndChecksFile
{
    const char* text;

    ~LogsAndChecksFile()
    {
        LOG(text);
        LOG();
        std::string content;
        readTestFile(getenv("LOG_FILE"), content);
        fputs(content.find(text) != std::string::npos ? "[written]" : "[queued]", stderr);
    }
};

// The process's first LOG, in exit destructors holding Windows' loader lock, which the logger thread it starts needs
static void logOnlyAtExit()
{
    thread_local LogsAndChecksFile atExit {"first line, at a thread's exit"};
    static_cast<void>(atExit);
}

static void logThenExit()
{
    // Constructed before the thread's first LOG, so it is destroyed after Quill releases the thread's queue
    thread_local LogsInDestructor logsAtExit {"logged at thread exit"};
    static_cast<void>(logsAtExit);
    for (int i = 0; i < 1000; ++i)
        LOG("queued line %d", i);
}

static void logBeforeAndAfter(std::atomic<int>* step)
{
    for (int i = 0; i < 3; ++i)
        LOG("thread line before the logger ends");
    step->store(1);
    while (step->load() != 2)
        std::this_thread::yield();
    LOG("thread line after the logger ended");
}

// Its thread logs before the constructor returns, and again when the destructor tells it to
struct LoggingThread
{
    std::atomic<int> step {0};
    std::thread thread {logBeforeAndAfter, &step};

    LoggingThread()
    {
        while (step.load() != 1)
            std::this_thread::yield();
    }

    ~LoggingThread()
    {
        step.store(2);
        thread.join();
    }
};

static std::atomic<int> gStep {0};

static void logThenWait()
{
    for (int i = 0; i < 1000; ++i)
        LOG("waiting thread line %d", i);
    for (int i = 0; i < 3; ++i)
        LOG("waiting thread repeat");
    gStep.store(1);
    while (gStep.load() != 2)
        std::this_thread::yield();
}

static void abortOnceLogged()
{
    while (gStep.load() != 1)
        std::this_thread::yield();
    abort();
}

static void logUntilExit()
{
    LOG("detached thread line %d", 0);
    gStep.store(1);
    for (int i = 1;; ++i)
        LOG("detached thread line %d", i);
}

#ifdef _WIN32
static DWORD WINAPI logThenSleep(void*)
{
    for (int i = 0; i < 1000; ++i)
        LOG("terminated thread line %d", i);
    for (int i = 0; i < 3; ++i)
        LOG("terminated thread repeat");
    gStep.store(1);
    Sleep(INFINITE);
    return 0;
}
#endif

static void repeatThenBlock()
{
    for (int i = 0; i < 3; ++i)
        LOG("blocked thread repeat");
    gStep.store(1);
    for (;;)
        std::this_thread::sleep_for(std::chrono::hours(1));
}

static constexpr int kHardThreads = 4;
static std::atomic<bool> gStopHardLogging {false};
static std::atomic<int> gHardLogged[kHardThreads];
static std::atomic<int> gHardStarted {0};

static void logHard(int thread)
{
    int i = 0;
    for (; !gStopHardLogging.load(); ++i)
    {
        LOG("hard thread %d line %d", thread, i);
        // Odd threads also flush, so the logger's end meets them inside Quill
        if (thread % 2 != 0)
            LOG();
        if (i == 0)
            gHardStarted.fetch_add(1);
        std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
    gHardLogged[thread].store(i);
}

// Its threads log until it ends below the logger's level; then it logs how many lines each of them wrote
struct HardLoggers
{
    std::vector<std::thread> threads;

    HardLoggers()
    {
        for (int t = 0; t < kHardThreads; ++t)
            threads.emplace_back(logHard, t);
    }

    ~HardLoggers()
    {
        gStopHardLogging.store(true);
        for (std::thread& thread : threads)
            thread.join();
        for (int t = 0; t < kHardThreads; ++t)
            LOG("hard thread %d logged %d lines", t, gHardLogged[t].load());
    }
};

// How many lines numbered from 0 the file holds after the prefix, or -1 if one is missing or repeated before the last
static int numberedLinesInOrder(const std::string& text, const std::string& prefix)
{
    int expected = 0;
    for (size_t at = text.find(prefix); at != std::string::npos; at = text.find(prefix, at + prefix.size()))
    {
        if (strtol(text.c_str() + at + prefix.size(), nullptr, 10) != expected)
            return -1;
        ++expected;
    }
    return expected;
}

static int hardLinesInOrder(const std::string& text, int thread)
{
    return numberedLinesInOrder(text, fmtStr("hard thread %d line ", thread));
}

struct Counter
{
    int value;
};

// Formats without iostreams, so it works in static destruction too; std::chrono's formatter does not
template <>
struct std::formatter<Counter> : std::formatter<int>
{
    auto format(const Counter& counter, std::format_context& context) const
    {
        return std::formatter<int>::format(counter.value, context);
    }
};

static void logStatementsWithLog()
{
    LOG("literal line");
    LOG("");
    LOG("printf %d %s %.2f", 7, "text", 1.5);
    LOG("fmt {} {} {}", 7, std::string("text"), 1.5);
    LOG("custom {}", Counter {3});
    LOG(std::string("a string"));
    LOG(std::string());
}

static void logStatementsWithLlog()
{
    LLOG("literal line");
    LLOG("");
    LLOG("printf %d %s %.2f", 7, "text", 1.5);
    LLOG("fmt {} {} {}", 7, std::string("text"), 1.5);
    LLOG("custom {}", Counter {3});
    LLOG(std::string("a string"));
    LLOG(std::string());
}

// An empty line in the file is its prefix alone, whose last character is a space
static std::vector<std::string> statementLines()
{
    return {"literal line", "", "printf 7 text 1.50", "fmt 7 text 1.5", "custom 3", "a string", ""};
}

// The file holds these lines in this order, each a whole line
static bool linesInOrder(const std::string& text, const std::vector<std::string>& lines)
{
    size_t at = 0;
    for (const std::string& line : lines)
    {
        at = text.find(" " + line + "\n", at);
        if (at == std::string::npos)
            return false;
        at += line.size();
    }
    return true;
}

// The exiting thread logs the statements with LLOG, then with LOG, once the async logger has ended
struct LogsStatementsAtExit
{
    ~LogsStatementsAtExit()
    {
        logStatementsWithLlog();
        logStatementsWithLog();
    }
};

// Starts a thread that logs once the logger has ended, then logs from the exiting thread itself
struct LogsFromNewThreadAtExit
{
    ~LogsFromNewThreadAtExit()
    {
        std::thread([] {
            LOG("new thread after the logger ended");
        }).join();
        LOG("exiting thread after the logger ended");
    }
};

static void logLateLines(int thread, int lines)
{
    for (int i = 0; i < lines; ++i)
    {
        if (i % 2 == 0)
            LOG("late thread %d line %d", thread, i);
        else
            LLOG("late thread %d line %d", thread, i);
    }
}

// Starts threads that log at once, once the logger has ended
struct LogsFromThreadsAtExit
{
    static constexpr int kThreads = 6;
    static constexpr int kLines = 40;

    ~LogsFromThreadsAtExit()
    {
        std::vector<std::thread> threads;
        for (int t = 0; t < kThreads; ++t)
            threads.emplace_back(logLateLines, t, kLines);
        for (std::thread& thread : threads)
            thread.join();
    }
};

static std::atomic<bool> gThreadLocalDestroyed {false};

struct MarksDestroyed
{
    ~MarksDestroyed()
    {
        gThreadLocalDestroyed.store(true);
    }
};

static void holdThreadLocal(std::atomic<int>* step)
{
    thread_local MarksDestroyed marks;
    static_cast<void>(marks);
    step->store(1);
    while (step->load() != 2)
        std::this_thread::yield();
}

static void logThenHoldThreadLocal(std::atomic<int>* step)
{
    LOG("thread line before its end in teardown");
    LOG("thread line before its end in teardown");
    holdThreadLocal(step);
}

// Ends its thread from a static destructor, then tells stderr whether the thread's thread_local destructor ran
struct EndsThreadAtExit
{
    std::atomic<int> step {0};
    std::thread thread;

    explicit EndsThreadAtExit(void (*body)(std::atomic<int>*) = holdThreadLocal) : thread(body, &step)
    {
        while (step.load() != 1)
            std::this_thread::yield();
    }

    ~EndsThreadAtExit()
    {
        step.store(2);
        thread.join();
        fputs(gThreadLocalDestroyed.load() ? "[destroyed]" : "[not destroyed]", stderr);
    }
};

// The printed time of the line that text[at] is in, in ms since 1970; -1 for a line without one
static long long msOfLine(const std::string& text, size_t at)
{
    const size_t lineStart = at == std::string::npos ? at : text.rfind('\n', at) + 1;
    tm printed {};
    int ms = 0;
    if (lineStart == std::string::npos
        || sscanf(text.c_str() + lineStart, "%d-%d-%d %d:%d:%d.%d", &printed.tm_year, &printed.tm_mon, &printed.tm_mday,
                  &printed.tm_hour, &printed.tm_min, &printed.tm_sec, &ms) != 7)
    {
        return -1;
    }
    printed.tm_year -= 1900;
    printed.tm_mon -= 1;
    printed.tm_isdst = -1;
    return static_cast<long long>(mktime(&printed)) * 1000 + ms;
}

// The printed time of the line at `at` lies between the clock's times that the first line "between ..." tells
static void expectBetweenTheLoggedTimes(const std::string& text, size_t at)
{
    const size_t between = text.find("between ");
    ASSERT_NE(at, std::string::npos) << text;
    ASSERT_NE(between, std::string::npos) << text;
    long long before = 0, after = 0;
    ASSERT_EQ(sscanf(text.c_str() + between, "between %lld and %lld ms", &before, &after), 2);
    const long long printed = msOfLine(text, at);
    EXPECT_GE(printed, before - 2);
    EXPECT_LE(printed, after + 2);
}

// Until the clock shows a later time than a line logged now has
static void passAFewMs()
{
    const long long until = ticksToMs(timeTicks()) + 20;
    while (ticksToMs(timeTicks()) < until)
        std::this_thread::yield();
}

static void logRepeats(int thread)
{
    for (int i = 0; i < 1000; ++i)
        LOG("thread %d says hello", thread);
}

TEST_F(LogTest, RepeatsAreCounted)
{
    EXPECT_EXIT(
    {
        for (int i = 0; i < 1000000; ++i)
            LOG("test hello %d", 1);
        LOG("after the repeats");
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    EXPECT_EQ(occurrencesOf(text, "test hello 1"), 1000000u);
    EXPECT_LT(count(text, "test hello 1"), 100u); // counted, not written line by line
    EXPECT_LT(text.rfind("repeated "), text.find("after the repeats"));
}

// The count written before the thread's next line has the time of the last repeat, not of that line
TEST_F(LogTest, RepeatCountHasTheLastRepeatsTime)
{
    EXPECT_EXIT(
    {
        // One statement: a build can keep equal texts at different addresses, and those are different lines
        const auto repeat = [] { LOG("timed repeat"); };
        setRepeatCountDelays(60 * 1000, 60 * 1000);
        repeat();
        repeat();
        const long long before = ticksToMs(timeTicks());
        repeat();
        const long long after = ticksToMs(timeTicks());
        passAFewMs();
        LOG("between %lld and %lld ms", before, after);
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    expectBetweenTheLoggedTimes(text, text.find("repeated 2 times: timed repeat"));
}

// The count the logger thread writes after the quiet delay has the time of the last repeat, not of its writing
TEST_F(LogTest, IdleRepeatCountHasTheLastRepeatsTime)
{
    // A count of one is the line itself
    EXPECT_EXIT(
    {
        setRepeatCountDelays(50, kRepeatCountMaxMs);
        LOG("timed repeat");
        const long long before = ticksToMs(timeTicks());
        LOG("timed repeat");
        const long long after = ticksToMs(timeTicks());
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        std::string content;
        while (count(content, "timed repeat") < 2 && std::chrono::steady_clock::now() < until)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            readTestFile(getenv("LOG_FILE"), content);
        }
        if (count(content, "timed repeat") < 2) // the next line would write the count in its place
            _Exit(1);
        LOG("between %lld and %lld ms", before, after);
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    ASSERT_LT(text.rfind("timed repeat"), text.find("between "));
    expectBetweenTheLoggedTimes(text, text.rfind("timed repeat"));
}

// A synchronous LLOG's count has the time of its last repeat too
TEST_F(LogTest, SyncRepeatCountHasTheLastRepeatsTime)
{
    EXPECT_EXIT(
    {
        const auto repeat = [] { LLOG("timed repeat"); };
        setRepeatCountDelays(60 * 1000, 60 * 1000);
        repeat();
        repeat();
        const long long before = ticksToMs(timeTicks());
        repeat();
        const long long after = ticksToMs(timeTicks());
        passAFewMs();
        LLOG("between %lld and %lld ms", before, after);
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    expectBetweenTheLoggedTimes(text, text.find("repeated 2 times: timed repeat"));
}

// A line on each side of midnight
TEST(LogTimeTest, LinesAcrossMidnightAreMsApart)
{
    const std::string text = "2026-03-01 23:59:59.990     1 main  first\n2026-03-02 00:00:00.010     1 main  second\n";
    EXPECT_EQ(msOfLine(text, text.find("second")) - msOfLine(text, text.find("first")), 20);
}

// Only a thread's first LOG may call into the logger's .cpp files: in x, x, x, y neither the repeats nor y do
TEST_F(LogTest, OnlyAThreadsFirstLogCallsIntoTheCpp)
{
    EXPECT_EXIT(
    {
        LOG("first %d", 1);
        const uint64_t calls = logCppCalls();
        const std::string text = "text";
        for (int i = 0; i < 3; ++i)
            LOG("x %d", 2);
        LOG("y %d", 3);
        for (int i = 0; i < 3; ++i)
            LOG("x literal");
        LOG("y literal");
        for (int i = 0; i < 3; ++i)
            LOG("x %s", text);
        LOG("y %s", text);
        // The exit status is the number of calls; Release builds count none
        exit(static_cast<int>(logCppCalls() - calls));
    },
    testing::ExitedWithCode(0), "");
}

TEST_F(LogTest, RepeatsArePerThread)
{
    EXPECT_EXIT(
    {
        std::thread first(logRepeats, 1);
        std::thread second(logRepeats, 2);
        first.join();
        second.join();
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    EXPECT_EQ(occurrencesOf(text, "thread 1 says hello"), 1000u);
    EXPECT_EQ(occurrencesOf(text, "thread 2 says hello"), 1000u);
    EXPECT_LT(count(text, "says hello"), 100u);
}

TEST_F(LogTest, PrintfArguments)
{
    EXPECT_EXIT(
    {
        char unterminated[4];
        memcpy(unterminated, "abcd", sizeof(unterminated));
        char pointer[32];
        snprintf(pointer, sizeof(pointer), "%p", static_cast<const void*>(unterminated));
        LOG("precision [%.*s] [%.2s]", 3, unterminated, "xyz");
        LOG("logged pointer %p", static_cast<const char*>(unterminated));
        LOG("expected pointer %s", pointer);
        LOG("long %ld, size %zu", 5L, sizeof(int));
        LOG("fmt {} and {}", 7, "text");
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    EXPECT_EQ(count(text, "precision [abc] [xy]"), 1u);
    const std::string_view label = "expected pointer ";
    const size_t start = text.find(label);
    ASSERT_NE(start, std::string::npos);
    const size_t end = text.find('\n', start);
    const std::string pointer = text.substr(start + label.size(), end - start - label.size());
    EXPECT_EQ(count(text, "logged pointer " + pointer + "\n"), 1u);
    EXPECT_EQ(count(text, "long 5, size 4"), 1u);
    EXPECT_EQ(count(text, "fmt 7 and text"), 1u);
}

TEST_F(LogTest, BurstLosesNoLines)
{
    EXPECT_EXIT(
    {
        static_cast<void>(freopen(kNullDevice, "w", stdout)); // keeps 100000 lines out of the test's console
        for (int i = 0; i < 100000; ++i)
            LOG("burst line %d", i);
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    EXPECT_EQ(count(text, "burst line "), 100000u);
    EXPECT_EQ(count(text, "burst line 99999\n"), 1u);
}

static void logTimedLine()
{
    const long long before = ticksToMs(timeTicks());
    LOG("timed line");
    const long long after = ticksToMs(timeTicks());
    LOG("between %lld and %lld ms", before, after);
}

TEST_F(LogTest, LinesStartWithLocalTime)
{
    EXPECT_EXIT(
    {
        LOG("starts the logger");
        logTimedLine();
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    expectBetweenTheLoggedTimes(text, text.find("timed line"));
}

// A wrong counter rate drifts further from the wall clock with time, so this line is logged 300 ms after the first
TEST_F(LogTest, ALineLoggedLaterIsStillOnTheWallClock)
{
    EXPECT_EXIT(
    {
        LOG("starts the logger");
        // A sleep can return early, so check steady_clock, which the logger does not use
        const auto later = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
        while (std::chrono::steady_clock::now() < later)
            std::this_thread::sleep_until(later);
        logTimedLine();
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    expectBetweenTheLoggedTimes(text, text.find("timed line"));
}

// The prefix as printf and a date conversion of the line's own time write it
size_t writePlainPrefix(char* line, long long ms, uint32_t threadId, std::string_view threadName)
{
    char prefix[kLogPrefixSize + 16];
    formatDateTimeMs(prefix, ms);
    const int nameWidth = static_cast<int>(kThreadNameWidth);
    const int nameLength = static_cast<int>(std::min(threadName.size(), kThreadNameWidth));
    char* threadPart = prefix + kDateTimeMsLength;
    const int length = snprintf(threadPart, 48, " %7u %-*.*s ", threadId, nameWidth, nameLength, threadName.data());
    const size_t start = kLogPrefixSize - kDateTimeMsLength - static_cast<size_t>(length);
    memcpy(line + start, prefix, kLogPrefixSize - start);
    return start;
}

struct PrefixThread
{
    uint32_t id;
    std::string_view name;
};

// A log's lines: 200000 up to 15 ms apart with pauses, over a midnight, from threads in turn; then older times
TEST(LogLinePrefixTest, WritesWhatPrintfAndTheDateConversionWrite)
{
    const PrefixThread threads[] = {{0, ""},
                                    {12345, "IbClient"},
                                    {12345, "IbClien"},
                                    {12345, "IbClient2"},
                                    {9999999, "Worker"},
                                    {10000000, "Worker"},
                                    {4294967295, "A name longer than the prefix has room for"},
                                    {4294967295, "A name longer than the room"}};
    std::vector<long long> times {0};
    long long at = 1792021267123;
    uint32_t random = 1;
    for (int i = 0; i < 200000; ++i)
    {
        random = random * 1664525 + 1013904223;
        at += (random >> 16) % 64 == 0 ? random >> 18 : random >> 28;
        times.push_back(at);
    }
    const long long earlier[] = {at - 1, at - 1000, at - 59999, at - 60000, 951782400007, 951782399999, 0, -1, at};
    times.insert(times.end(), std::begin(earlier), std::end(earlier));
    LogLinePrefix prefix;
    PrefixThread thread = threads[0];
    for (long long ms : times)
    {
        char kept[kLogPrefixSize], plain[kLogPrefixSize];
        LogThreadText threadText(thread.id, "A name the thread had before this one");
        threadText.setName(thread.name);
        ASSERT_EQ(threadText.name(), thread.name.substr(0, kThreadNameWidth));
        const size_t keptStart = prefix.write(kept, ms, threadText);
        const size_t plainStart = writePlainPrefix(plain, ms, thread.id, thread.name);
        ASSERT_EQ(std::string_view(kept + keptStart, kLogPrefixSize - keptStart),
                  std::string_view(plain + plainStart, kLogPrefixSize - plainStart)) << ms;
        random = random * 1664525 + 1013904223;
        if ((random >> 16) % 16 == 0)
            thread = threads[(random >> 24) % std::size(threads)];
    }
}

static void logFromNamedThread()
{
    setThreadName("LogTestThread");
    LOG("named thread %u", currentThreadId());
}

static void logAcrossRename()
{
    setThreadName("BeforeRename");
    LOG("before the rename");
    setThreadName("AfterRename");
    LOG("after the rename");
}

TEST_F(LogTest, LinesShowThreadIdAndName)
{
    EXPECT_EXIT(
    {
        std::thread thread(logFromNamedThread);
        thread.join();
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    const size_t at = text.find("named thread ");
    ASSERT_NE(at, std::string::npos);
    const unsigned id = static_cast<unsigned>(strtoul(text.c_str() + at + strlen("named thread "), nullptr, 10));
    EXPECT_EQ(count(text, fmtStr("%7u %-20s named thread %u\n", id, "LogTestThread", id)), 1u);
}

static void logNamedOnce(int number)
{
    setThreadName(fmtStr("short %d", number).c_str());
    LOG("short thread line");
}

static void logBeforeAndAfterShortThreads()
{
    setThreadName("StillRunning");
    LOG("running thread line before");
    gStep.store(1);
    while (gStep.load() != 2)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    LOG("running thread line after");
}

// Each ended thread's end record drops its name, and a running thread keeps its own through 200 of them
TEST_F(LogTest, ManyEndedThreadsLeaveTheRunningOneNamed)
{
    EXPECT_EXIT(
    {
        std::thread running(logBeforeAndAfterShortThreads);
        while (gStep.load() != 1)
            std::this_thread::yield();
        for (int i = 0; i < 200; ++i)
            std::thread(logNamedOnce, i).join();
        gStep.store(2);
        running.join();
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    EXPECT_EQ(count(text, fmtStr(" %-20s running thread line after\n", "StillRunning")), 1u);
    EXPECT_EQ(count(text, fmtStr(" %-20s short thread line\n", "short 199")), 1u);
}

TEST_F(LogTest, MainThreadIsLoggedAsMain)
{
    EXPECT_EXIT(
    {
        LOG("on the main thread");
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    EXPECT_EQ(count(logged(), fmtStr("%-20s on the main thread\n", "main")), 1u);
}

TEST_F(LogTest, RenameTagsTheThreadsNextLines)
{
    EXPECT_EXIT(
    {
        std::thread thread(logAcrossRename);
        thread.join();
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    EXPECT_EQ(count(text, fmtStr("%-20s before the rename\n", "BeforeRename")), 1u);
    EXPECT_EQ(count(text, fmtStr("%-20s after the rename\n", "AfterRename")), 1u);
}

TEST_F(LogTest, LogAtThreadExitComesAfterQueuedLines)
{
    EXPECT_EXIT(
    {
        std::thread thread(logThenExit);
        thread.join();
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    ASSERT_EQ(count(text, "queued line 999"), 1u);
    ASSERT_EQ(count(text, "logged at thread exit"), 1u);
    EXPECT_LT(text.find("queued line 999"), text.find("logged at thread exit"));
}

TEST_F(LogTest, FlushInTheThreadExitThatStartsTheLogger)
{
#ifdef __CYGWIN__
    GTEST_SKIP() << "Cygwin's emulated TLS frees thread_locals before ending one first made in the exit destructors";
#endif
    EXPECT_EXIT(
    {
        std::thread(logOnlyAtExit).join();
        exit(0);
    },
    testing::ExitedWithCode(0), "\\[written\\]");
    EXPECT_EQ(count(logged(), "first line, at a thread's exit"), 1u);
}

// With the logger running: the line is written, and the thread, gone, is not named as one still holding a queue
TEST_F(LogTest, ThreadsFirstLogInItsExitDestructors)
{
#ifdef __CYGWIN__
    GTEST_SKIP() << "Cygwin's emulated TLS frees thread_locals before ending one first made in the exit destructors";
#endif
    EXPECT_EXIT(
    {
        LOG("main line first");
        std::thread(logOnlyAtExit).join();
        exit(0);
    },
    testing::ExitedWithCode(0), "\\[written\\]");
    const std::string text = logged();
    EXPECT_EQ(count(text, "first line, at a thread's exit"), 1u);
    EXPECT_EQ(count(text, "threads still holding a log queue"), 0u);
}

TEST_F(LogTest, FirstLogFromGlobalDestructor)
{
    EXPECT_EXIT(
    {
        static LogsInDestructor logs {"first log from a global destructor"};
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    EXPECT_EQ(count(logged(), "first log from a global destructor"), 1u);
}

TEST_F(LogTest, FirstLogFromDestructionManager)
{
    EXPECT_EXIT(
    {
        DestructionManager::manage(15, std::make_shared<LogsInDestructor>("first log at level 15"));
        DestructionManager::manage(5, std::make_shared<LogsInDestructor>("then at level 5"));
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    EXPECT_EQ(count(text, "first log at level 15"), 1u);
    EXPECT_EQ(count(text, "then at level 5"), 1u);
}

TEST_F(LogTest, FirstLogBelowLoggerLevel)
{
    EXPECT_EXIT(
    {
        DestructionManager::manage(9, std::make_shared<LogsAndChecksFile>("first log at level 9"));
        exit(0);
    },
    testing::ExitedWithCode(0), "\\[written\\]");
    EXPECT_EQ(count(logged(), "first log at level 9"), 1u);
}

TEST_F(LogTest, FirstLogThenExit)
{
    EXPECT_EXIT(
    {
        LOG("first log, then exit");
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    EXPECT_EQ(count(logged(), "first log, then exit"), 1u);
    // What a library allocates before main and never frees makes the end of every Debug program slow
    EXPECT_EQ(count(logged(), "==== memory leaks,"), 0u);
}

TEST_F(LogTest, FirstLogThenAbort)
{
    EXPECT_DEATH(
    {
        LOG("first log, then abort");
        std::abort();
    },
    "");
    EXPECT_EQ(count(logged(), "first log, then abort"), 1u);
}

TEST_F(LogTest, FirstLogThenCrash)
{
    EXPECT_DEATH(
    {
        LOG("first log, then a crash");
        *(volatile int*)nullptr = 0;
    },
    "");
    EXPECT_EQ(count(logged(), "first log, then a crash"), 1u);
}

enum class Venue { Nyse, Nasdaq };

// The logger thread formats the line, so it throws there
template <>
struct std::formatter<Venue> : std::formatter<std::string_view>
{
    auto format(Venue venue, std::format_context& context) const
    {
        if (venue == Venue::Nyse)
            return std::formatter<std::string_view>::format("NYSE", context);
        throw std::out_of_range("unknown venue");
    }
};

enum class Side { Buy, Sell };

// The logger thread formats the line, so it faults there
template <>
struct std::formatter<Side> : std::formatter<int>
{
    auto format(Side side, std::format_context& context) const
    {
        const volatile int* none = nullptr;
        return std::formatter<int>::format(*none + static_cast<int>(side), context);
    }
};

enum class Exchange { Cboe };

// The logger thread formats the line, so it throws there something that is not a std::exception
template <>
struct std::formatter<Exchange> : std::formatter<int>
{
    auto format(Exchange exchange, std::format_context& context) const
    {
        if (exchange != Exchange::Cboe)
            return std::formatter<int>::format(0, context);
        throw 42;
    }
};

TEST_F(LogTest, ThrowingFormatterTerminates)
{
    EXPECT_DEATH({
        LOG("venue {}", static_cast<Venue>(7));
        LOG();
    }, "");
    EXPECT_EQ(count(logged(), "formatting \"venue {}\" threw an exception: unknown venue\n"), 1u);
}

// A class, not an enum: LOG formats it at the call, on the caller's thread
struct Quote
{
    int price;
};

template <>
struct std::formatter<Quote> : std::formatter<int>
{
    auto format(const Quote& quote, std::format_context& context) const
    {
        if (quote.price >= 0)
            return std::formatter<int>::format(quote.price, context);
        throw std::invalid_argument("negative price");
    }
};

// Formatted by the caller, the exception reaches the caller, and the log names the format
TEST_F(LogTest, FormatterThrowingAtTheCallThrowsToTheCaller)
{
    EXPECT_EXIT(
    {
        try
        {
            LOG("quote {}", Quote {-1});
        }
        catch (const std::invalid_argument&)
        {
            LOG();
            exit(3);
        }
        exit(0);
    },
    testing::ExitedWithCode(3), "");
    EXPECT_EQ(count(logged(), "formatting \"quote {}\" threw an exception: negative price\n"), 1u);
}

// With no async logger the LLOG is formatted by its own thread, which gets the exception
TEST_F(LogTest, FormatterThrowingInASynchronousLlogThrowsToTheCaller)
{
    EXPECT_EXIT(
    {
        try
        {
            LLOG("venue {}", static_cast<Venue>(7));
        }
        catch (const std::out_of_range&)
        {
            exit(3);
        }
        exit(0);
    },
    testing::ExitedWithCode(3), "");
    EXPECT_EQ(count(logged(), "formatting \"venue {}\" threw an exception: unknown venue\n"), 1u);
}

// A synchronous LLOG whose formatter threw wrote no line, so an equal LLOG after it is formatted again, not counted
TEST_F(LogTest, SynchronousLlogWhoseFormatterThrewIsNotRepeated)
{
    EXPECT_EXIT(
    {
        int thrown = 0;
        for (int i = 0; i < 2; ++i)
        {
            try
            {
                LLOG("venue {}", static_cast<Venue>(7));
            }
            catch (const std::out_of_range&)
            {
                ++thrown;
            }
        }
        exit(thrown == 2 ? 0 : 1);
    },
    testing::ExitedWithCode(0), "");
    EXPECT_EQ(count(logged(), "formatting \"venue {}\" threw an exception: unknown venue\n"), 2u);
}

TEST_F(LogTest, FormatterThrowingAnythingTerminates)
{
    EXPECT_DEATH({
        LOG("exchange {}", Exchange::Cboe);
        LOG();
    }, "");
    EXPECT_EQ(count(logged(), "formatting \"exchange {}\" threw an exception\n"), 1u);
}

TEST_F(LogTest, FaultingFormatterCrashesAfterTheLinesBeforeIt)
{
    EXPECT_DEATH(
    {
        LOG("the line before the fault");
        LOG();
        LOG("side {}", Side::Sell);
        LOG();
    },
    "");
    const std::string text = logged();
    EXPECT_EQ(count(text, "the line before the fault\n"), 1u);
    EXPECT_EQ(count(text, "side "), 0u);
}

// AddressSanitizer replaces the debug heap, whose hook these tests need
#if defined(_MSC_VER) && defined(_DEBUG) && !HAVE_ASAN
// The exit code a child takes at the first allocation a crash flush makes, before anything else can run
constexpr int kAllocatedInCrash = 77;
static _CRT_ALLOC_HOOK gPreviousAllocHook = nullptr;

static int failOnCrashAllocation(int allocType, void* data, size_t size, int blockType, long request,
                                 const unsigned char* file, int line)
{
    if (allocType != _HOOK_FREE && crashFlushing())
        _exit(kAllocatedInCrash);
    return gPreviousAllocHook != nullptr ? gPreviousAllocHook(allocType, data, size, blockType, request, file, line)
                                         : TRUE;
}

static bool notAllocatedInCrash(int status)
{
    return status != kAllocatedInCrash;
}

// The debug heap's hook sees every allocation: a crash while the logger thread formats the log's first line makes none
TEST_F(LogTest, ACrashOnTheFirstLogsFormattingAllocatesNothing)
{
    EXPECT_EXIT(
    {
        gPreviousAllocHook = _CrtSetAllocHook(failOnCrashAllocation);
        LOG("side {} {}", Side::Sell, std::string(3000, 'v'));
        LOG();
    },
    notAllocatedInCrash, "");
}

static void startTheLogger()
{
    LOG("the logger starts on another thread");
    LOG();
}

static void crashWithAPendingSyncRepeat()
{
    for (int i = 0; i < 3; ++i)
        LLOG("pending repeat %d", 1);
    std::thread(startTheLogger).join();
    gPreviousAllocHook = _CrtSetAllocHook(failOnCrashAllocation);
    *(volatile int*)nullptr = 0;
}

// A crash on a thread with synchronous repeats pending writes their count, and allocates nothing for it
TEST_F(LogTest, ACrashWithAPendingSyncRepeatAllocatesNothing)
{
    // On its own thread: gtest catches a crash in the test body before the crash handler sees it
    EXPECT_EXIT(std::thread(crashWithAPendingSyncRepeat).join(), notAllocatedInCrash, "");
    EXPECT_EQ(count(logged(), "repeated 2 times: \"pending repeat %d\"\n"), 1u);
}
#endif

TEST_F(LogTest, FirstLogsOfThreadsThenExit)
{
    EXPECT_EXIT(
    {
        std::vector<std::thread> threads;
        for (int i = 0; i < 4; ++i)
        {
            threads.emplace_back([i] {
                LOG("first log of thread %d", i);
            });
        }
        for (std::thread& thread : threads)
            thread.join();
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    EXPECT_EQ(count(logged(), "first log of thread "), 4u);
}

TEST_F(LogTest, LogAfterLoggerEnded)
{
    EXPECT_EXIT(
    {
        LOG("before the logger ends");
        DestructionManager::manage(5, std::make_shared<LogsInDestructor>("after the logger ended"));
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    EXPECT_EQ(count(text, "before the logger ends"), 1u);
    EXPECT_EQ(count(text, "after the logger ended"), 1u);
    EXPECT_LT(text.find("before the logger ends"), text.find("after the logger ended"));
}

TEST_F(LogTest, OtherThreadLogsAfterLoggerEnded)
{
    EXPECT_EXIT(
    {
        DestructionManager::manage(5, std::make_shared<LoggingThread>());
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    EXPECT_EQ(count(text, "thread line before the logger ends"), 2u);
    EXPECT_EQ(count(text, "repeated 2 times: thread line before the logger ends"), 1u);
    EXPECT_EQ(count(text, "thread line after the logger ended"), 1u);
    EXPECT_LT(text.find("thread line before the logger ends"), text.find("repeated 2 times"));
    EXPECT_LT(text.find("repeated 2 times"), text.find("thread line after the logger ended"));
    EXPECT_EQ(count(text, "threads still holding a log queue at the logger's end: "), 1u);
}

TEST_F(LogTest, NewThreadLogsAfterLoggerEnded)
{
    EXPECT_EXIT(
    {
        LOG("before the logger ends");
        DestructionManager::manage(5, std::make_shared<LogsFromNewThreadAtExit>());
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    EXPECT_EQ(count(text, "before the logger ends"), 1u);
    EXPECT_EQ(count(text, "new thread after the logger ended"), 1u);
    EXPECT_EQ(count(text, "exiting thread after the logger ended"), 1u);
    EXPECT_LT(text.find("new thread after the logger ended"), text.find("exiting thread after the logger ended"));
}

// No LOG before the teardown: the logger never starts, and each thread writes its LOGs and LLOGs itself
TEST_F(LogTest, ThreadsFirstLogsAfterTheLoggerEndedAreWritten)
{
    EXPECT_EXIT(
    {
        static_cast<void>(freopen(kNullDevice, "w", stdout)); // keeps the threads' lines out of the test's console
        DestructionManager::manage(5, std::make_shared<LogsFromThreadsAtExit>());
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    for (int t = 0; t < LogsFromThreadsAtExit::kThreads; ++t)
        EXPECT_EQ(numberedLinesInOrder(text, fmtStr("late thread %d line ", t)), LogsFromThreadsAtExit::kLines) << t;
}

TEST_F(LogTest, LogAfterTheLogClosedIsDropped)
{
    EXPECT_EXIT(
    {
        LOG("before the log closes");
        DebugTools::leakfinder_clear(); // what gtest still holds at this early end takes seconds to report
        DestructionManager::destroyNow();
        LOG("after the log closed");
        LLOG("llog after the log closed");
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    EXPECT_EQ(count(text, "before the log closes"), 1u);
    EXPECT_EQ(count(text, "after the log closed"), 0u);
}

static void programsTerminateHandler()
{
    std::abort();
}

// The logger's end restores the handler it replaced only while the handler is still its own
TEST_F(LogTest, TheLoggersEndKeepsATerminateHandlerSetAfterItsStart)
{
    EXPECT_EXIT(
    {
        LOG("starts the logger");
        std::set_terminate(programsTerminateHandler);
        DebugTools::leakfinder_clear(); // what gtest still holds at this early end takes seconds to report
        DestructionManager::destroyNow();
        fprintf(stderr, "[handler kept %d]", std::get_terminate() == programsTerminateHandler);
        exit(0);
    },
    testing::ExitedWithCode(0), "\\[handler kept 1\\]");
}

TEST_F(LogTest, LlogWritesWhatLogWritesWithoutTheAsyncLogger)
{
    EXPECT_EXIT(
    {
        logStatementsWithLlog();
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    EXPECT_TRUE(linesInOrder(logged(), statementLines()));
}

TEST_F(LogTest, LlogWritesWhatLogWritesAfterTheAsyncLoggerEnded)
{
    EXPECT_EXIT(
    {
        LOG("before the logger ends");
        DestructionManager::manage(5, std::make_shared<LogsStatementsAtExit>());
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::vector<std::string> once = statementLines();
    std::vector<std::string> twice = once;
    twice.insert(twice.end(), once.begin(), once.end());
    EXPECT_TRUE(linesInOrder(logged(), twice));
}

// Without a LOG the async logger never starts, and LLOG writes and counts its repeats itself
TEST_F(LogTest, LlogWithoutTheAsyncLogger)
{
    EXPECT_EXIT(
    {
        for (int i = 0; i < 3; ++i)
            LLOG("same %d", 1);
        LLOG("fmt {} {}", 2, std::string("two"));
        LLOG("custom {}", Counter {3});
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    EXPECT_EQ(count(text, "same 1\n"), 2u);
    EXPECT_EQ(count(text, "repeated 2 times: same 1\n"), 1u);
    EXPECT_EQ(count(text, "fmt 2 two\n"), 1u);
    EXPECT_EQ(count(text, "custom 3\n"), 1u);
    EXPECT_LT(text.find("repeated 2 times: same 1"), text.find("fmt 2 two"));
}

// A rename ends a run of synchronous repeats, and their count is written under the name the lines had
TEST_F(LogTest, LlogRepeatCountKeepsTheNameBeforeARename)
{
    EXPECT_EXIT(
    {
        setThreadName("BeforeRename");
        for (int i = 0; i < 3; ++i)
            LLOG("same %d", 1);
        setThreadName("AfterRename");
        LLOG("same %d", 1);
        LLOG("other line");
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    EXPECT_EQ(count(text, fmtStr(" %-20s same 1\n", "BeforeRename")), 1u);
    EXPECT_EQ(count(text, fmtStr(" %-20s repeated 2 times: same 1\n", "BeforeRename")), 1u);
    EXPECT_EQ(count(text, fmtStr(" %-20s same 1\n", "AfterRename")), 1u);
    EXPECT_EQ(count(text, fmtStr(" %-20s other line\n", "AfterRename")), 1u);
}

TEST_F(LogTest, LogFlushWritesTheSyncRepeatCount)
{
    EXPECT_EXIT(
    {
        for (int i = 0; i < 3; ++i)
            LLOG("startup retry");
        LOG();
        std::string content;
        readTestFile(getenv("LOG_FILE"), content);
        fputs(content.find("repeated 2 times: startup retry") != std::string::npos ? "[counted]" : "[pending]", stderr);
        exit(0);
    },
    testing::ExitedWithCode(0), "\\[counted\\]");
}

// A crash names the repeated LLOG by its statement as written: no formatter and no allocator runs in the handler
TEST_F(LogTest, ACrashFlushWritesTheSyncRepeatCountAsTheStatement)
{
    EXPECT_EXIT(
    {
        for (int i = 0; i < 3; ++i)
            LLOG("sync line %d", 5);
        flushAsyncLogForCrash();
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    EXPECT_EQ(count(text, "sync line 5\n"), 1u);
    EXPECT_EQ(count(text, "repeated 2 times: \"sync line %d\"\n"), 1u);
}

TEST_F(LogTest, SyncRepeatCountComesBeforeTheFirstLog)
{
    EXPECT_EXIT(
    {
        for (int i = 0; i < 3; ++i)
            LLOG("before the logger starts");
        LOG("ready");
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    EXPECT_TRUE(linesInOrder(logged(),
                             {"before the logger starts", "repeated 2 times: before the logger starts", "ready"}));
}

// After the logger's end: a LOG between equal LLOGs ends their run, so the LLOG after it is a line of its own
struct LogsSyncRunAroundLog
{
    ~LogsSyncRunAroundLog()
    {
        const std::string_view run = "sync run";
        LLOG(run);
        LLOG(run);
        LOG("a different line");
        LLOG(run);
        LLOG();
    }
};

TEST_F(LogTest, LogEndsTheSyncRepeatRun)
{
    EXPECT_EXIT(
    {
        LOG("before the logger ends");
        DestructionManager::manage(5, std::make_shared<LogsSyncRunAroundLog>());
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    EXPECT_TRUE(linesInOrder(text, {"sync run", "sync run", "a different line", "sync run"}));
    EXPECT_EQ(count(text, "sync run"), 3u);
}

struct LogsSyncRunInDestructor
{
    const char* text;

    ~LogsSyncRunInDestructor()
    {
        for (int i = 0; i < 3; ++i)
            LLOG("%s", text);
    }
};

// The thread_local is destroyed after the thread's synchronous count was written, the teardown after every thread_local
TEST_F(LogTest, SyncRepeatsAtExitAreAllWritten)
{
    EXPECT_EXIT(
    {
        thread_local LogsSyncRunInDestructor beforeTheFirstLlog {"thread_local made before the first llog"};
        static_cast<void>(beforeTheFirstLlog);
        LLOG("first llog");
        DestructionManager::manage(5, std::make_shared<LogsSyncRunInDestructor>("in the teardown"));
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    EXPECT_EQ(occurrencesOf(text, "thread_local made before the first llog"), 3u)
        << "the main thread's thread_local destructors ran after the statics', after the log closed, as MINGW64's did "
           "before MSYS2's mingw-w64 r495 and gcc 16.2.0-6: update the runtime";
    EXPECT_EQ(occurrencesOf(text, "in the teardown"), 3u);
}

// Fails once a runtime listed here runs them; AsyncLog keeps a thread's ThreadQueue on the heap, so skipping them leaks
TEST(RuntimeTest, ThreadLocalDestructorsOfThreadEndingAtExit)
{
#if defined(__MINGW32__) && (defined(__MINGW64__) || defined(_UCRT))
    const char* expected = "\\[not destroyed\\]";
#else
    const char* expected = "\\[destroyed\\]";
#endif
    EXPECT_EXIT(
    {
        static EndsThreadAtExit endsThread;
        exit(0);
    },
    testing::ExitedWithCode(0), expected);
}

// Whether or not the runtime runs the thread's thread_local destructors there, its line and its count are written
TEST_F(LogTest, ThreadEndingInDestructionManagerLosesNoLines)
{
    EXPECT_EXIT(
    {
        DestructionManager::manage(15, std::make_shared<EndsThreadAtExit>(logThenHoldThreadLocal));
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    EXPECT_EQ(count(text, "thread line before its end in teardown"), 2u);
    EXPECT_EQ(count(text, "repeated "), 0u);
}

// mingw-w64 and Cygwin run no thread_local destructor of a thread ending in DestructionManager's teardown
TEST_F(LogTest, ThreadEndingBeforeLoggerEnds)
{
    EXPECT_EXIT(
    {
        DestructionManager::manage(15, std::make_shared<LoggingThread>());
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    EXPECT_EQ(count(text, "thread line before the logger ends"), 2u);
    EXPECT_EQ(count(text, "repeated 2 times: thread line before the logger ends"), 1u);
    EXPECT_EQ(count(text, "thread line after the logger ended"), 1u);
}

TEST_F(LogTest, CrashOnAnotherThreadWritesQueuedLines)
{
    EXPECT_DEATH(
    {
        std::thread waiting(logThenWait);
        std::thread(abortOnceLogged).join();
        waiting.join();
    },
    "");
    const std::string text = logged();
    EXPECT_EQ(count(text, "waiting thread line "), 1000u);
    EXPECT_EQ(count(text, "waiting thread repeat"), 2u);
    EXPECT_EQ(count(text, "repeated 2 times: waiting thread repeat"), 1u);
}

static void logAroundCrashFlush()
{
    for (int i = 0; i < 3; ++i)
        LOG("thread line before the crash");
    gStep.store(1);
    while (gStep.load() != 2)
        std::this_thread::yield();
    setThreadName("renamed");
    LOG("thread line after the crash");
}

// A crash the program outlives: its lines and counts are in the file once the flush returns, and every thread logs on
TEST_F(LogTest, LoggerGoesOnAfterACrashFlush)
{
    EXPECT_EXIT(
    {
        std::thread thread(logAroundCrashFlush);
        while (gStep.load() != 1)
            std::this_thread::yield();
        flushAsyncLogForCrash();
        std::string content;
        readTestFile(getenv("LOG_FILE"), content);
        const bool counted = content.find("repeated 2 times: thread line before the crash") != std::string::npos;
        fputs(counted ? "[written]" : "[queued]", stderr);
        gStep.store(2);
        thread.join();
        LOG("main line after the crash");
        exit(0);
    },
    testing::ExitedWithCode(0), "\\[written\\]");
    const std::string text = logged();
    EXPECT_EQ(occurrencesOf(text, "thread line before the crash"), 3u);
    EXPECT_EQ(count(text, "thread line after the crash"), 1u);
    EXPECT_EQ(count(text, "main line after the crash"), 1u);
}

// Returns, so the program goes on
static void recoveringAbortHandler(int)
{
}

// A handler installed before ours recovers from the abort: the flush runs, then the logger and every thread go on
TEST_F(LogTest, RecoveredCrashLetsTheLoggerGoOn)
{
    EXPECT_EXIT(
    {
        signal(SIGABRT, recoveringAbortHandler);
        std::thread thread(logAroundCrashFlush);
        while (gStep.load() != 1)
            std::this_thread::yield();
        raise(SIGABRT);
        gStep.store(2);
        thread.join();
        LOG("main line after the recovered crash");
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    EXPECT_EQ(occurrencesOf(text, "thread line before the crash"), 3u);
    EXPECT_EQ(count(text, "thread line after the crash"), 1u);
    EXPECT_EQ(count(text, "main line after the recovered crash"), 1u);
}

// Holds stdout's lock, as a thread crashing inside a printf does
static void lockStdout()
{
#ifdef _WIN32
    _lock_file(stdout);
#else
    flockfile(stdout);
#endif
}

// The crash flush has the logger thread write its line, which then waits for stdout forever; the crash still ends
TEST_F(LogTest, CrashWhileTheLineWriterIsStuckEnds)
{
    EXPECT_DEATH(
    {
        setCrashWaitMs(50);
        LOG("line before the crash");
        LOG();
        lockStdout();
        LOG("line the logger thread cannot write");
        abort();
    },
    "");
    EXPECT_EQ(count(logged(), "line before the crash"), 1u);
}

static void endingAbortHandler(int)
{
    static const char text[] = "[earlier handler ran]";
#ifdef _WIN32
    _write(2, text, sizeof(text) - 1);
#else
    static_cast<void>(write(STDERR_FILENO, text, sizeof(text) - 1));
#endif
    _Exit(1); // TSan's _exit flushes stdio first, and the blocked logger thread holds stdout's lock
}

// Nobody reads the pipe, so the logger thread ends up blocked writing stdout, holding stdout's lock and the log's
static void sendStdoutToAPipeNobodyReads()
{
    int ends[2];
#ifdef _WIN32
    if (_pipe(ends, 4096, _O_BINARY) == 0)
        _dup2(ends[1], 1);
#else
    if (pipe(ends) == 0)
        dup2(ends[1], STDOUT_FILENO);
#endif
}

// A crash on another thread than the blocked logger thread leaves stdout alone and goes on to the earlier handler
TEST_F(LogTest, CrashWhileStdoutIsBlockedGoesOn)
{
    EXPECT_EXIT(
    {
        setCrashWaitMs(50);
        signal(SIGABRT, endingAbortHandler);
        sendStdoutToAPipeNobodyReads();
        for (int i = 0; i < 4000; ++i)
            LOG("line for a pipe nobody reads %d", i);
        raise(SIGABRT);
    },
    testing::ExitedWithCode(1), "earlier handler ran");
}

#if !defined(_WIN32) || !HAVE_ASAN // on Windows AddressSanitizer ends the program at a fault itself
#ifdef _WIN32
static LONG WINAPI earlierFilter(EXCEPTION_POINTERS*)
{
    fputs("[earlier handler ran]", stderr);
    fflush(stderr);
    return EXCEPTION_CONTINUE_SEARCH;
}
#else
static void earlierHandler(int sig)
{
    static const char text[] = "[earlier handler ran]";
    static_cast<void>(write(STDERR_FILENO, text, sizeof(text) - 1));
    signal(sig, SIG_DFL);
    raise(sig);
}
#endif

// Installed before the first LOG, as a dump writer is, so the log's crash handlers hand on to it
static void installEarlierFaultHandler()
{
#ifdef _WIN32
    SetUnhandledExceptionFilter(earlierFilter);
#else
    signal(SIGSEGV, earlierHandler);
#endif
}

static volatile int* volatile gNowhere = nullptr;

// On another thread: gtest catches a structured exception in a death test's own statement
TEST_F(LogTest, FaultGoesOnToTheEarlierHandler)
{
    EXPECT_DEATH(
    {
        installEarlierFaultHandler();
        LOG("line before the fault");
        std::thread([] {
            *gNowhere = 1;
        }).join();
    },
    "earlier handler ran");
    EXPECT_EQ(count(logged(), "line before the fault"), 1u);
}
#endif

static void earlierTerminate()
{
    fputs("[earlier terminate handler ran]", stderr);
    fflush(stderr);
    abort();
}

TEST_F(LogTest, TerminateGoesOnToTheEarlierHandler)
{
    EXPECT_DEATH(
    {
        std::set_terminate(earlierTerminate);
        LOG("line before terminate");
        std::terminate();
    },
    "earlier terminate handler ran");
    EXPECT_EQ(count(logged(), "line before terminate"), 1u);
}

static void growQueueThenWait()
{
    for (int i = 0; i < 2000; ++i)
        LOG("growing thread line %d", i);
    gStep.store(1);
    while (gStep.load() != 2)
        std::this_thread::yield();
}

static std::atomic<bool> gQueueRemoved {false};

static void noteQueueEnd(LogTransition transition)
{
    if (transition == LogTransition::AsyncQueueEnd)
        gQueueRemoved.store(true);
}

// A throw flushes twice: a thread ending between the two leaves no queue listed that Quill freed (ASan sees it)
TEST_F(LogTest, ThreadEndingBetweenTwoCrashFlushes)
{
    EXPECT_EXIT(
    {
        setLogQueueCapacity(2 * 1024, 16 * 1024);
        setLogTransitionHook(noteQueueEnd);
        std::thread thread(growQueueThenWait);
        while (gStep.load() != 1)
            std::this_thread::yield();
        flushAsyncLogForCrash();
        gStep.store(2);
        thread.join();
        while (!gQueueRemoved.load())
            std::this_thread::yield();
        LOG(); // the logger thread has finished the pass that removed the queue
        flushAsyncLogForCrash();
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    EXPECT_EQ(count(logged(), "growing thread line "), 2000u);
}

#if defined(_MSC_VER) && defined(_DEBUG)
static void logAfterReport()
{
    LOG("thread line after the report");
}

// A CRT report the program goes past leaves every thread logging
TEST_F(LogTest, CrtReportLeavesTheLoggerRunning)
{
    EXPECT_EXIT(
    {
        LOG("main line before the report");
        _CrtSetReportMode(_CRT_WARN, _CRTDBG_MODE_FILE);
        _CrtSetReportFile(_CRT_WARN, _CRTDBG_FILE_STDERR);
        _CrtDbgReport(_CRT_WARN, nullptr, 0, nullptr, "a warning the program goes past\n");
        std::thread(logAfterReport).join();
        LOG("main line after the report");
        exit(0);
    },
    testing::ExitedWithCode(0), "a warning the program goes past");
    const std::string text = logged();
    EXPECT_EQ(count(text, "thread line after the report"), 1u);
    EXPECT_EQ(count(text, "main line after the report"), 1u);
}
#endif

// A line too big for its queue goes on the heap, so the equal lines around it are no repeats of each other
TEST_F(LogTest, LineTooBigForTheQueueEndsARunOfRepeats)
{
    const std::string big(20000, 'b');
    EXPECT_EXIT(
    {
        setLogQueueCapacity(2 * 1024, 16 * 1024);
        LOG("line around a big one");
        LOG("big {}", big);
        LOG("line around a big one");
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    EXPECT_TRUE(linesInOrder(text, {"line around a big one", "big " + big, "line around a big one"}));
    EXPECT_EQ(repeatsOf(text, "line around a big one"), 0u);
}

static std::atomic<bool> gHoldFirstRead {false};

static void holdFirstRead(LogTransition transition)
{
    while (transition == LogTransition::AsyncFirstRead && gHoldFirstRead.load())
        std::this_thread::yield();
}

// Before the logger thread reads, the big line on the heap keeps its place between the queued lines and the name
TEST_F(LogTest, LineTooBigForTheQueueBeforeTheLoggerReads)
{
    const std::string big(20000, 'b');
    EXPECT_EXIT(
    {
        setLogQueueCapacity(2 * 1024, 16 * 1024);
        setThreadName("TooBigLine");
        gHoldFirstRead.store(true);
        setLogTransitionHook(holdFirstRead);
        LOG("queued before the big line");
        LOG("big {}", big);
        LOG("queued after the big line");
        gHoldFirstRead.store(false);
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    EXPECT_TRUE(linesInOrder(text, {"queued before the big line", "big " + big, "queued after the big line"}));
    EXPECT_EQ(count(text, fmtStr(" %-20s queued after the big line\n", "TooBigLine")), 1u);
}

static void logQueuedThenBig()
{
    LOG("queued while the logger starts");
    LOG("big {}", std::string(20000, 'b'));
}

// Another thread logs while the starting LOG is held before anything of the start
static void logWhileStarting(LogTransition transition)
{
    if (transition == LogTransition::AsyncStart)
        std::thread(logQueuedThenBig).join();
}

// A thread's line too big for its queue, logged before the logger is published, comes after the lines it queued
TEST_F(LogTest, LineTooBigForTheQueueWhileTheLoggerStarts)
{
    EXPECT_EXIT(
    {
        setLogQueueCapacity(2 * 1024, 16 * 1024);
        setLogTransitionHook(logWhileStarting);
        LOG("starting line");
        LOG();
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    EXPECT_TRUE(linesInOrder(logged(), {"queued while the logger starts", "big " + std::string(20000, 'b')}));
}

static std::atomic<bool> gMarkerQueued {false};
static std::atomic<bool> gMarkerWritten {false};
static std::atomic<bool> gFlushWaits {false};
static std::atomic<int> gFlushSawMarker {-1};
static std::thread gMarkerThread;
static std::thread gFlushThread;

static void noteMarker(uint32_t, std::string_view, std::string_view message)
{
    if (message == "marker queued while the logger starts")
        gMarkerWritten.store(true);
}

// Alive until the flush returned: an ending thread writes its own queued lines
static void queueMarker()
{
    LOG("marker queued while the logger starts");
    gMarkerQueued.store(true);
    while (gFlushSawMarker.load() < 0)
        std::this_thread::yield();
}

static void flushFromAnotherThread()
{
    LOG();
    gFlushSawMarker.store(gMarkerWritten.load() ? 1 : 0);
}

// One thread queues a line and another flushes while the starting LOG is held, until the flush waits or has returned
static void flushWhileStarting(LogTransition transition)
{
    if (transition == LogTransition::AsyncStartWait)
        gFlushWaits.store(true);
    if (transition != LogTransition::AsyncStart)
        return;
    gMarkerThread = std::thread(queueMarker);
    while (!gMarkerQueued.load())
        std::this_thread::yield();
    gFlushThread = std::thread(flushFromAnotherThread);
    while (gFlushSawMarker.load() < 0 && !gFlushWaits.load())
        std::this_thread::yield();
}

// A flush returns once every line queued before it is written, also those other threads queued while the logger starts
TEST_F(LogTest, FlushWhileTheLoggerStartsWritesOtherThreadsLines)
{
    EXPECT_EXIT(
    {
        static_cast<void>(freopen(kNullDevice, "w", stdout)); // keeps the lines out of the test's console
        setLogLineHook(noteMarker);
        setLogTransitionHook(flushWhileStarting);
        LOG("starting line");
        gMarkerThread.join();
        gFlushThread.join();
        fprintf(stderr, "[flush saw the marker %d]", gFlushSawMarker.load());
        exit(0);
    },
    testing::ExitedWithCode(0), "\\[flush saw the marker 1\\]");
}

static std::atomic<bool> gRaceGo {false};

static void logLinesAtTheGo(int thread, int lines)
{
    while (!gRaceGo.load())
        std::this_thread::yield();
    for (int i = 0; i < lines; ++i)
        LOG("racing thread %d line %d", thread, i);
}

// The thread's lines 0 to lines - 1, each once and in that order
static bool racingLinesInOrder(const std::string& text, int thread, int lines)
{
    size_t at = 0;
    for (int i = 0; i < lines; ++i)
    {
        at = text.find(fmtStr("racing thread %d line %d\n", thread, i), at);
        if (at == std::string::npos)
            return false;
    }
    const std::string start = fmtStr("racing thread %d line ", thread);
    int found = 0;
    for (at = text.find(start); at != std::string::npos; at = text.find(start, at + start.size()))
        ++found;
    return found == lines;
}

// The process's first LOGs, from many threads at the same time: one of them starts the logger, and no line is lost
TEST_F(LogTest, ManyThreadsFirstLogsAtOnceLoseNoLines)
{
    constexpr int kThreads = 32;
    constexpr int kLines = 200;
    EXPECT_EXIT(
    {
        static_cast<void>(freopen(kNullDevice, "w", stdout)); // keeps the threads' lines out of the test's console
        std::vector<std::thread> threads;
        for (int t = 0; t < kThreads; ++t)
            threads.emplace_back(logLinesAtTheGo, t, kLines);
        gRaceGo.store(true);
        for (std::thread& thread : threads)
            thread.join();
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    for (int t = 0; t < kThreads; ++t)
        EXPECT_TRUE(racingLinesInOrder(text, t, kLines)) << "thread " << t;
}

// Threads that make the first LOGs and end before the logger thread reads write their own lines, and none is lost
TEST_F(LogTest, ThreadsEndingBeforeTheLoggerReadsLoseNoLines)
{
    constexpr int kThreads = 16;
    constexpr int kLines = 5;
    EXPECT_EXIT(
    {
        static_cast<void>(freopen(kNullDevice, "w", stdout)); // keeps the threads' lines out of the test's console
        gHoldFirstRead.store(true);
        setLogTransitionHook(holdFirstRead);
        std::vector<std::thread> threads;
        for (int t = 0; t < kThreads; ++t)
            threads.emplace_back(logLinesAtTheGo, t, kLines);
        gRaceGo.store(true);
        for (std::thread& thread : threads)
            thread.join();
        gHoldFirstRead.store(false);
        LOG("after the threads ended");
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    for (int t = 0; t < kThreads; ++t)
        EXPECT_TRUE(racingLinesInOrder(text, t, kLines)) << "thread " << t;
    EXPECT_EQ(count(text, "after the threads ended"), 1u);
}

static std::atomic<bool> gHoldLoggerStart {false};
static std::atomic<bool> gLoggerHeld {false};

// Before Quill's backend lists the threads' queues for the first time
static void holdLoggerStart(LogTransition transition)
{
    while (transition == LogTransition::AsyncRunning && gHoldLoggerStart.load())
    {
        gLoggerHeld.store(true);
        std::this_thread::yield();
    }
}

// Each line twice: its record's count of one, written as the line itself
static void logLinesOverSeveralQueueBlocks()
{
    for (int i = 0; i < 100; ++i)
    {
        LOG("long queue line %d", i);
        LOG("long queue line %d", i);
    }
}

// A thread that ends before the logger thread lists its queue writes its own lines, the queue grown over several blocks
TEST_F(LogTest, ThreadEndingBeforeTheLoggerReadsWritesALongQueue)
{
    EXPECT_EXIT(
    {
        static_cast<void>(freopen(kNullDevice, "w", stdout)); // keeps the thread's lines out of the test's console
        setLogQueueCapacity(2 * 1024, 16 * 1024);
        gHoldLoggerStart.store(true);
        setLogTransitionHook(holdLoggerStart);
        std::thread(logLinesOverSeveralQueueBlocks).join();
        gHoldLoggerStart.store(false);
        LOG("after the thread ended");
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    for (int i = 0; i < 100; ++i)
        EXPECT_EQ(count(text, fmtStr("long queue line %d\n", i)), 2u) << "line " << i;
    EXPECT_TRUE(linesInOrder(text, {"long queue line 0", "long queue line 50", "long queue line 99"}));
    EXPECT_EQ(count(text, "after the thread ended"), 1u);
}

static void logTwoEmptyLines()
{
    LOG("");
    LOG("");
    LOG("after the empty lines");
}

static std::atomic<int> gEmptyLines {0};

static void countEmptyLines(uint32_t, std::string_view, std::string_view message)
{
    if (message.empty())
        ++gEmptyLines;
}

// The thread writes its own queued lines as it ends, a count of one written as the empty line itself
TEST_F(LogTest, ThreadEndingBeforeTheLoggerReadsWritesARepeatedEmptyLine)
{
    EXPECT_EXIT(
    {
        setLogLineHook(countEmptyLines);
        gHoldLoggerStart.store(true);
        setLogTransitionHook(holdLoggerStart);
        std::thread(logTwoEmptyLines).join();
        gHoldLoggerStart.store(false);
        LOG();
        fprintf(stderr, "[empty lines %d]", gEmptyLines.load());
        exit(0);
    },
    testing::ExitedWithCode(0), "\\[empty lines 2\\]");
}

// The logger thread reads the queue's blocks only once the thread grew it
static void logOverSeveralQueueBlocks()
{
    for (int i = 0; i < 300; ++i)
        LOG("growing line %d", i);
    gHoldLoggerStart.store(false);
    LOG();
}

// Quill reports each new block of a thread's queue as it reads it; that is no line of the log
TEST_F(LogTest, AGrowingQueueWritesNoQuillLine)
{
    EXPECT_EXIT(
    {
        static_cast<void>(freopen(kNullDevice, "w", stdout)); // keeps the thread's lines out of the test's console
        setLogQueueCapacity(2 * 1024, 16 * 1024);
        gHoldLoggerStart.store(true);
        setLogTransitionHook(holdLoggerStart);
        std::thread(logOverSeveralQueueBlocks).join();
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    EXPECT_EQ(count(text, "growing line 299\n"), 1u);
    EXPECT_EQ(count(text, "Quill"), 0u);
}

// As a synchronous line: a message that ends its line itself gets no empty line after it
TEST_F(LogTest, AMessageEndingItsLineGetsNoEmptyLineAfterIt)
{
    EXPECT_EXIT(
    {
        LOG("ends its line\n");
        LOG("the next line");
        LOG();
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    EXPECT_EQ(count(text, "ends its line\n"), 1u);
    EXPECT_EQ(count(text, "ends its line\n\n"), 0u);
}

// Fills the 2, 4 and 8 KiB blocks of the queue, then logs a record over half the largest queue and one under it
static void logLargeRecordsAfterTheQueueGrew()
{
    for (int i = 0; i < 450; ++i)
        LOG("fill %d", i);
    LOG("first big {}", std::string(12000, 'a'));
    gHoldLoggerStart.store(false);
    LOG();
    LOG("second big {}", std::string(6000, 'b'));
    LOG();
}

// Twice what the largest queue holds, while the logger thread has not started reading
static void fillTheQueueBeforeTheLoggerReads()
{
    for (int i = 0; i < 1000; ++i)
        LOG("filling line %d", i);
    gHoldLoggerStart.store(false);
    LOG();
}

// A thread whose queue is full before the logger thread reads writes its queued lines itself instead of waiting
TEST_F(LogTest, AQueueFullBeforeTheLoggerReadsIsWrittenByItsThread)
{
    EXPECT_EXIT(
    {
        static_cast<void>(freopen(kNullDevice, "w", stdout)); // keeps the thread's lines out of the test's console
        setLogQueueCapacity(2 * 1024, 16 * 1024);
        gHoldLoggerStart.store(true);
        setLogTransitionHook(holdLoggerStart);
        std::thread(fillTheQueueBeforeTheLoggerReads).join();
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    for (int i = 0; i < 1000; ++i)
        EXPECT_EQ(count(text, fmtStr("filling line %d\n", i)), 1u) << "line " << i;
    EXPECT_TRUE(linesInOrder(text, {"filling line 0", "filling line 500", "filling line 999"}));
}

static void fillTheQueueWithTextBeforeTheLoggerReads()
{
    const std::string text(100, 't');
    for (int i = 0; i < 300; ++i)
        LOG("text line %d %s", i, text);
    gHoldLoggerStart.store(false);
    LOG();
}

// A text record that finds the queue full waits for room and is written there, once
TEST_F(LogTest, TextLinesThatFindTheQueueFullAreWrittenOnce)
{
    EXPECT_EXIT(
    {
        static_cast<void>(freopen(kNullDevice, "w", stdout)); // keeps the thread's lines out of the test's console
        setLogQueueCapacity(2 * 1024, 16 * 1024);
        gHoldLoggerStart.store(true);
        setLogTransitionHook(holdLoggerStart);
        std::thread(fillTheQueueWithTextBeforeTheLoggerReads).join();
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    const std::string line = std::string(100, 't') + "\n";
    for (int i = 0; i < 300; ++i)
        EXPECT_EQ(count(text, fmtStr("text line %d ", i) + line), 1u) << "line " << i;
    EXPECT_TRUE(linesInOrder(text, {"text line 0 " + std::string(100, 't'), "text line 299 " + std::string(100, 't')}));
}

// Each thread's lines a different length, so that blocks end at different places in the ring of long records
static std::string longLineText(int thread)
{
    return std::string(200 * 1024 + 1000 * static_cast<size_t>(thread), 'w');
}

static void logLongLines(int thread)
{
    const std::string text = longLineText(thread);
    for (int i = 0; i < 40; ++i)
        LOG("long %d %d %s", thread, i, text);
}

// Four times what the ring of long records holds, from several threads at once: each line is written once
TEST_F(LogTest, LongLinesOfSeveralThreadsGoRoundTheirRing)
{
    EXPECT_EXIT(
    {
        static_cast<void>(freopen(kNullDevice, "w", stdout)); // keeps the threads' lines out of the test's console
        std::vector<std::thread> threads;
        for (int thread = 0; thread < 4; ++thread)
            threads.emplace_back(logLongLines, thread);
        for (std::thread& thread : threads)
            thread.join();
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    std::map<std::string_view, int> lines; // read once: a search for each of them reads the whole file each time
    for (size_t at = text.find("long "); at != std::string::npos; at = text.find("long ", at))
    {
        const size_t end = std::min(text.find('\n', at), text.size());
        ++lines[std::string_view(text).substr(at, end - at)];
        at = end;
    }
    EXPECT_EQ(lines.size(), 160u);
    for (int thread = 0; thread < 4; ++thread)
    {
        for (int i = 0; i < 40; ++i)
        {
            const auto line = lines.find(fmtStr("long %d %d ", thread, i) + longLineText(thread));
            ASSERT_TRUE(line != lines.end()) << thread << " " << i;
            EXPECT_EQ(line->second, 1) << thread << " " << i;
        }
    }
}

static const size_t kQuarterLineSize = 256 * 1024;
static const size_t kLargeLineSize = 7 * 1024 * 1024;
static const int kQuarterLinesMax = 400;
static std::atomic<int> gQuarterLinesLogged {0};
static std::atomic<bool> gLargeLineLogged {false};

// Until the large line is logged: a large line that never gets room lets each thread log all its lines
static void logQuarterLines(int thread)
{
    const std::string text(kQuarterLineSize, 'q');
    for (int i = 0; i < kQuarterLinesMax && !gLargeLineLogged.load(); ++i)
    {
        LOG("quarter %d %d %s", thread, i, text);
        gQuarterLinesLogged.fetch_add(1);
    }
}

// Other threads keep the ring of long records full: a record nearly as large as the ring still gets room in its turn
TEST_F(LogTest, ALargeLongRecordIsNotPassedBySmallerOnes)
{
    EXPECT_EXIT(
    {
        static_cast<void>(freopen(kNullDevice, "w", stdout)); // keeps the threads' lines out of the test's console
        // The thread's queue is made before the ring is full, so that the large line's LOG goes straight to its turn
        LOG("first");
        std::vector<std::thread> threads;
        for (int thread = 0; thread < 3; ++thread)
            threads.emplace_back(logQuarterLines, thread);
        while (gQuarterLinesLogged.load() < 60)
            std::this_thread::yield();
        LOG("large %s", std::string(kLargeLineSize, 'L'));
        gLargeLineLogged.store(true);
        for (std::thread& thread : threads)
            thread.join();
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    EXPECT_EQ(count(text, "large " + std::string(kLargeLineSize, 'L') + "\n"), 1u);
    for (int thread = 0; thread < 3; ++thread)
        EXPECT_EQ(count(text, fmtStr("quarter %d %d ", thread, kQuarterLinesMax - 1)), 0u) << thread;
}

// Renames between the lines, so that one of them finds the queue full before the logger thread reads
static void renameWhileFillingTheQueue()
{
    const std::string longName(100, 'n');
    for (int i = 0; i < 1000; ++i)
    {
        LOG("renamed line %d", i);
        setThreadName(longName.c_str());
    }
    gHoldLoggerStart.store(false);
    LOG();
}

TEST_F(LogTest, ARenameThatFindsTheQueueFullBeforeTheLoggerReadsWritesTheQueuedLines)
{
    EXPECT_EXIT(
    {
        static_cast<void>(freopen(kNullDevice, "w", stdout)); // keeps the thread's lines out of the test's console
        setLogQueueCapacity(2 * 1024, 16 * 1024);
        gHoldLoggerStart.store(true);
        setLogTransitionHook(holdLoggerStart);
        std::thread(renameWhileFillingTheQueue).join();
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    EXPECT_EQ(count(text, "renamed line 999\n"), 1u);
    EXPECT_EQ(count(text, fmtStr(" %s renamed line 999\n", std::string(20, 'n').c_str())), 1u);
}

// A record over half the largest queue goes on the heap: in the queue it could leave the next large one no room
TEST_F(LogTest, RecordsOverHalfTheLargestQueueGoOnTheHeap)
{
    EXPECT_EXIT(
    {
        static_cast<void>(freopen(kNullDevice, "w", stdout)); // keeps the thread's lines out of the test's console
        setLogQueueCapacity(2 * 1024, 16 * 1024);
        gHoldLoggerStart.store(true);
        setLogTransitionHook(holdLoggerStart);
        std::thread(logLargeRecordsAfterTheQueueGrew).join();
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    EXPECT_TRUE(linesInOrder(logged(), {"fill 449", "first big " + std::string(12000, 'a'),
                                        "second big " + std::string(6000, 'b')}));
}

#if defined(_WIN32) || defined(__linux__)
static size_t pageSize()
{
#ifdef _WIN32
    return 4096;
#else
    return static_cast<size_t>(sysconf(_SC_PAGESIZE));
#endif
}

// 1 or 0, or -1 when the system could not tell
static int pageIsInMemory(const unsigned char* page)
{
#ifdef _WIN32
    PSAPI_WORKING_SET_EX_INFORMATION info {};
    info.VirtualAddress = const_cast<unsigned char*>(page);
    if (!QueryWorkingSetEx(GetCurrentProcess(), &info, sizeof(info)))
        return -1;
    return info.VirtualAttributes.Valid != 0;
#else
    unsigned char state = 0;
    if (mincore(const_cast<unsigned char*>(page), 1, &state) != 0)
        return -1;
    return (state & 1) != 0;
#endif
}

// A thread's first LOG touches only the page it writes; the logger thread faults in the rest ahead of the thread's LOGs
TEST_F(LogTest, LoggerThreadFaultsInTheRestOfAThreadsQueue)
{
    EXPECT_EXIT(
    {
        gHoldLoggerStart.store(true);
        setLogTransitionHook(holdLoggerStart);
        LOG("first line of the queue");
        const logdetail::Writer& writer = *logdetail::tWriter;
        const unsigned char* lastPage = writer.storage + writer.mask + 1 - pageSize();
        const int before = pageIsInMemory(lastPage);
        gHoldLoggerStart.store(false);
        LOG();
        fprintf(stderr, "[before %d after %d]", before, pageIsInMemory(lastPage));
        exit(0);
    },
    testing::ExitedWithCode(0), "\\[before 0 after 1\\]");
}
#endif

#if defined(_MSC_VER) && defined(_DEBUG) && !HAVE_ASAN
// The C runtime's own allocations fail, among them the one _beginthreadex makes, so no thread can be made.
// What it lets pass is told to the leak finder's hook, which would report each block whose end it did not see.
static _CRT_ALLOC_HOOK gLeakFinderHook = nullptr;

static int failCrtAllocation(int allocType, void* data, size_t size, int blockType, long request,
                             const unsigned char* file, int line)
{
    if (allocType != _HOOK_FREE && blockType == _CRT_BLOCK)
        return FALSE;
    return gLeakFinderHook ? gLeakFinderHook(allocType, data, size, blockType, request, file, line) : TRUE;
}

static void failTheLoggerThread(LogTransition transition)
{
    if (transition == LogTransition::AsyncPublished)
    {
        // Another thread queues its lines while the logger is published and its thread not made yet
        gStep.store(1);
        while (gStep.load() != 2)
            std::this_thread::yield();
        gLeakFinderHook = _CrtSetAllocHook(failCrtAllocation);
    }
    // The failed start's first line opens the log file
    if (transition == LogTransition::SyncLogOpen)
        _CrtSetAllocHook(gLeakFinderHook);
}

static void queueThenLogAfterTheFailedStart()
{
    while (gStep.load() != 1)
        std::this_thread::yield();
    for (int i = 0; i < 3; ++i)
        LOG("queued before the failed start %d", i);
    gStep.store(2);
    while (gStep.load() != 3)
        std::this_thread::yield();
    LOG("logged after the failed start");
}

// Lines a thread queued before the logger thread failed to start are written, before that thread's later lines
TEST_F(LogTest, LinesQueuedBeforeAFailedStartAreWritten)
{
    EXPECT_EXIT(
    {
        setLogTransitionHook(failTheLoggerThread);
        std::thread other(queueThenLogAfterTheFailedStart);
        LOG("the first LOG");
        gStep.store(3);
        other.join();
        LOG();
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    EXPECT_EQ(count(text, "the async logger did not start: "), 1u);
    EXPECT_TRUE(linesInOrder(text, {"queued before the failed start 0", "queued before the failed start 1",
                                    "queued before the failed start 2", "logged after the failed start"}));
    EXPECT_EQ(count(text, "the first LOG"), 1u);
}
#endif

#ifdef _WIN32
TEST_F(LogTest, TerminatedThreadLinesAreWritten)
{
    EXPECT_EXIT(
    {
        HANDLE thread = CreateThread(nullptr, 0, logThenSleep, nullptr, 0, nullptr);
        while (gStep.load() != 1)
            std::this_thread::yield();
        TerminateThread(thread, 0);
        WaitForSingleObject(thread, INFINITE);
        CloseHandle(thread);
        LOG("after the termination");
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    EXPECT_EQ(count(text, "terminated thread line "), 1000u);
    EXPECT_EQ(count(text, "terminated thread repeat"), 2u);
    EXPECT_EQ(count(text, "repeated 2 times: terminated thread repeat"), 1u);
    EXPECT_EQ(count(text, "after the termination"), 1u);
}
#endif

TEST_F(LogTest, BlockedThreadRepeatsAreWrittenAtExit)
{
    EXPECT_EXIT(
    {
        std::thread(repeatThenBlock).detach();
        while (gStep.load() != 1)
            std::this_thread::yield();
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    EXPECT_EQ(count(text, "blocked thread repeat"), 2u);
    EXPECT_EQ(count(text, "repeated 2 times: blocked thread repeat"), 1u);
}

TEST_F(LogTest, ThreadsLoggingThroughTheLoggersEndLeaveNoGaps)
{
    EXPECT_EXIT(
    {
        DestructionManager::manage(5, std::make_shared<HardLoggers>());
        while (gHardStarted.load() != kHardThreads)
            std::this_thread::yield();
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    for (int t = 0; t < kHardThreads; ++t)
    {
        const std::string summary = fmtStr("hard thread %d logged ", t);
        const size_t at = text.find(summary);
        ASSERT_NE(at, std::string::npos);
        const long lines = strtol(text.c_str() + at + summary.size(), nullptr, 10);
        const int written = hardLinesInOrder(text, t);
        EXPECT_EQ(written, lines) << "thread " << t;
    }
    EXPECT_EQ(count(text, "threads still holding a log queue at the logger's end: "), 1u);
}

TEST_F(LogTest, DetachedThreadLogsWhileProcessExits)
{
    EXPECT_EXIT(
    {
        static_cast<void>(freopen(kNullDevice, "w", stdout)); // keeps the thread's lines out of the test's console
        std::thread(logUntilExit).detach();
        while (gStep.load() != 1)
            std::this_thread::yield();
        LOG("main thread exits");
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    EXPECT_EQ(count(text, "main thread exits"), 1u);
    EXPECT_EQ(count(text, "detached thread line 0\n"), 1u);
}

TEST_F(LogTest, LogFileThatCannotOpenIsReported)
{
    const std::string missing = (std::filesystem::temp_directory_path() / "no such dir" / "log.txt").string();
    EXPECT_EXIT(
    {
        // Only in the child: a parent that had not opened its own log file yet would fail on it for the rest of the run
        setenv("LOG_FILE", missing.c_str(), 1);
        static_cast<void>(freopen(kNullDevice, "w", stdout));
        LOG("first line");
        LOG("second line");
        exit(0);
    },
    testing::ExitedWithCode(0), "cannot open");
}

#if defined(__linux__) || defined(__CYGWIN__)
// /dev/full takes the buffered lines and fails their flush
TEST_F(LogTest, LogFileThatCannotFlushIsReported)
{
    setenv("LOG_FILE", "/dev/full", 1);
    EXPECT_EXIT(
    {
        static_cast<void>(freopen(kNullDevice, "w", stdout));
        LOG("first line");
        LOG();
        exit(0);
    },
    testing::ExitedWithCode(0), "cannot flush");
}
#endif

// The file a process logs to while another process holds its log file: "<stem>-<pid><extension>" beside it
static std::filesystem::path fallbackFileOf(const std::filesystem::path& logFile)
{
    const std::filesystem::path::string_type prefix = logFile.stem().native() + std::filesystem::path::value_type('-');
    for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(logFile.parent_path()))
    {
        if (entry.path().filename().native().starts_with(prefix))
            return entry.path();
    }
    return {};
}

// "<stem>-20261021-094011-1234.txt": the run's first line's time, then its process's id
static bool isDatedPidName(const std::filesystem::path& file, const std::filesystem::path& logFile)
{
    const std::string name = file.filename().string();
    const std::string stem = logFile.stem().string() + "-";
    if (!name.starts_with(stem) || !name.ends_with(".txt") || name.size() < stem.size() + 21)
        return false;
    const std::string_view rest = std::string_view(name).substr(stem.size(), name.size() - stem.size() - 4);
    for (size_t i = 0; i < rest.size(); ++i)
    {
        const bool dash = i == 8 || i == 15;
        if (dash ? rest[i] != '-' : rest[i] < '0' || rest[i] > '9')
            return false;
    }
    return true;
}

[[maybe_unused]] static std::filesystem::path datedPidFileOf(const std::filesystem::path& logFile)
{
    for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(logFile.parent_path()))
    {
        if (isDatedPidName(entry.path(), logFile))
            return entry.path();
    }
    return {};
}

// A previous run's log past 100 MB, by default with its first line from 2026-01-02 03:04:05
static void writeLargeLog(const std::string& path,
                          const char* firstLine = "2026-01-02 03:04:05.678       1                      old run line\n")
{
    FILE* file = fopen(path.c_str(), "wb");
    ASSERT_NE(file, nullptr);
    fputs(firstLine, file);
    fclose(file);
    std::filesystem::resize_file(path, 100 * 1024 * 1024 + 1);
}

// Holds the file as SyncLog does, with a line in it, so that another process logging to it finds it in use
static FILE* holdLogFile(const std::string& path)
{
#ifdef _WIN32
    FILE* file = _fsopen(path.c_str(), "wb", _SH_DENYWR);
#else
    FILE* file = fopen(path.c_str(), "wb");
    if (file != nullptr && flock(fileno(file), LOCK_EX) != 0)
    {
        fclose(file);
        file = nullptr;
    }
#endif
    if (file != nullptr)
    {
        fputs("the holder's line\n", file);
        fflush(file);
    }
    return file;
}

// The logger thread flushes the file when idle, with no LOG() asking for it
TEST_F(LogTest, IdleLoggerThreadFlushesTheFile)
{
    EXPECT_EXIT(
    {
        LOG("line flushed while idle");
        bool flushed = false;
        for (int i = 0; i < 300 && !flushed; ++i)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            std::string content;
            readTestFile(getenv("LOG_FILE"), content);
            flushed = content.find("line flushed while idle") != std::string::npos;
        }
        fputs(flushed ? "[flushed]" : "[not flushed]", stderr);
        exit(0);
    },
    testing::ExitedWithCode(0), "\\[flushed\\]");
}

TEST_F(LogTest, LogFileHeldByAnotherProcessIsLeftToIt)
{
    // The child runs the test again up to EXPECT_EXIT, without a logFile of its own
    FILE* holder = logFile.empty() ? nullptr : holdLogFile(logFile);
    EXPECT_EXIT(
    {
        LOG("first line");
        exit(0);
    },
    testing::ExitedWithCode(0), "is in use by another process");
    ASSERT_NE(holder, nullptr);
    fclose(holder);
    EXPECT_EQ(logged(), "the holder's line\n");
    const std::filesystem::path fallback = fallbackFileOf(logFile);
    ASSERT_FALSE(fallback.empty());
    EXPECT_TRUE(isDatedPidName(fallback, logFile)) << fallback.string();
    std::string content;
    readTestFile(fallback.string(), content);
    remove(fallback.string().c_str());
    EXPECT_EQ(count(content, "first line\n"), 1u);
}

// Held when it is past 100 MB: the holder's file stays where it is, and the run goes to its own
TEST_F(LogTest, LargeLogFileAnotherProcessHoldsStays)
{
    FILE* holder = logFile.empty() ? nullptr : holdLogFile(logFile);
    if (holder != nullptr)
    {
#ifdef _WIN32
        _chsize_s(_fileno(holder), 100 * 1024 * 1024 + 1);
#else
        static_cast<void>(ftruncate(fileno(holder), 100 * 1024 * 1024 + 1));
#endif
    }
    EXPECT_EXIT(
    {
        LOG("run beside the held file");
        exit(0);
    },
    testing::ExitedWithCode(0), "is in use by another process");
    ASSERT_NE(holder, nullptr);
    fclose(holder);
    EXPECT_GT(std::filesystem::file_size(logFile), 100u * 1024 * 1024);
    const std::filesystem::path fallback = fallbackFileOf(logFile);
    ASSERT_FALSE(fallback.empty());
    EXPECT_TRUE(isDatedPidName(fallback, logFile)) << fallback.string();
    std::string content;
    readTestFile(fallback.string(), content);
    remove(fallback.string().c_str());
    EXPECT_EQ(count(content, "run beside the held file\n"), 1u);
}

#if HAVE_LEAKFINDER && !HAVE_ASAN
// Give the allocation its own frame in the report, even when the test is built with inlining.
__declspec(noinline) static char* allocateExitProbe()
{
    return new char[137];
}

TEST_F(LogTest, OnlyTheRunWithALeakAppendsItsReport)
{
    EXPECT_EXIT(
    {
        LOG("first run");
        // One worker logs on both sides of the async shutdown. Another starts only after it.
        DestructionManager::make_shared<LoggingThread>(5);
        DestructionManager::make_shared<LogsFromNewThreadAtExit>(4);
        LOG();
        DebugTools::leakfinder_enable(true, true);
        DebugTools::leakfinder_clear();
        DebugTools::leakfinder_track_allocations(true);
        char* held = allocateExitProbe();
        delete[] new char[101];
        DestructionManager::destroyNow();
        LOG("after file close");
        std::thread([] { LLOG("worker after file close"); }).join();
        delete[] held;
        DestructionManager::destroyNow();
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    EXPECT_EXIT(
    {
        LLOG("second run");
        DebugTools::leakfinder_enable(true, true);
        DebugTools::leakfinder_clear();
        DebugTools::leakfinder_track_allocations(true);
        delete[] new char[101];
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string both = logged();
    const std::string_view marker = "==== log start, pid ";
    const size_t start = both.find(marker);
    ASSERT_NE(start, std::string::npos);
    const size_t pid = start + marker.size();
    const std::string heading = "==== memory leaks, pid " + both.substr(pid, both.find(':', pid) - pid)
                              + ", log started " + both.substr(0, 23) + " ====";
    ASSERT_NE(both.find(heading), std::string::npos);
    EXPECT_TRUE(linesInOrder(both, {"first run", "thread line before the logger ends",
                                   "thread line after the logger ended", "new thread after the logger ended",
                                   "exiting thread after the logger ended"}));
    EXPECT_LT(both.find("exiting thread after the logger ended\n"), both.find(heading));
    EXPECT_LT(both.find(heading), both.find(marker, pid));
    EXPECT_EQ(count(both, "after file close"), 0u);
    EXPECT_EQ(count(both, "CRT-Leaks: 1 outstanding, 137 bytes"), 1u);
    EXPECT_EQ(count(both, "Symbol-SearchPath:"), 0u);
    EXPECT_EQ(count(both, "fileVersion:"), 0u);
    EXPECT_EQ(count(both, "(tracked)"), 0u);
    EXPECT_EQ(count(both, "==== memory leaks,"), 1u);
    EXPECT_TRUE(both.ends_with("second run\n"));
}

TEST_F(LogTest, ALeakDoesNotOpenALogFile)
{
    EXPECT_EXIT(
    {
        DebugTools::leakfinder_enable(true, true);
        DebugTools::leakfinder_clear();
        char* held = new char[137];
        DestructionManager::destroyNow();
        delete[] held;
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    EXPECT_FALSE(std::filesystem::exists(logFile));
}
#endif

TEST_F(LogTest, EachRunIsAppendedAfterItsStartLine)
{
    EXPECT_EXIT(
    {
        LOG("first run line");
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    EXPECT_EXIT(
    {
        LOG("second run line");
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    const std::string_view start = "==== log start, pid ";
    const size_t firstStart = text.find(start);
    const size_t firstLine = text.find("first run line");
    const size_t secondStart = text.find(start, firstStart + 1);
    const size_t secondLine = text.find("second run line");
    ASSERT_NE(secondLine, std::string::npos);
    EXPECT_LT(firstStart, firstLine);
    EXPECT_LT(firstLine, secondStart);
    EXPECT_LT(secondStart, secondLine);
    // The executable's full path, without the arguments that made it a death test's child
    const size_t path = text.find(": ", firstStart) + 2;
#ifdef _WIN32
    EXPECT_EQ(text.compare(path + 1, 2, ":\\"), 0);
#else
    EXPECT_EQ(text[path], '/');
#endif
    EXPECT_EQ(count(text, "--gtest_internal_run_death_test"), 0u);
}

// The logger thread opens the file after the first line was queued; the start line still has that line's time
TEST_F(LogTest, StartLineHasTheFirstLinesTime)
{
    EXPECT_EXIT(
    {
        gHoldLoggerStart.store(true);
        setLogTransitionHook(holdLoggerStart);
        LOG("queued before the file opens");
        while (!gLoggerHeld.load())
            std::this_thread::yield();
        passAFewMs();
        gHoldLoggerStart.store(false);
        LOG();
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    const size_t start = text.find("==== log start, pid ");
    const size_t first = text.find("queued before the file opens");
    ASSERT_NE(start, std::string::npos);
    ASSERT_NE(first, std::string::npos);
    const size_t startLine = text.rfind('\n', start) == std::string::npos ? 0 : text.rfind('\n', start) + 1;
    const size_t firstLine = text.rfind('\n', first) + 1;
    // The date and the time to the millisecond
    EXPECT_EQ(text.substr(startLine, 23), text.substr(firstLine, 23));
}

// An appended file past 100 MB is moved aside, named after its first line's time, and the run starts a new one
TEST_F(LogTest, LargeLogFileIsMovedAside)
{
    if (!logFile.empty())
        writeLargeLog(logFile);
    EXPECT_EXIT(
    {
        LOG("new run line");
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    const std::string text = logged();
    EXPECT_EQ(count(text, "new run line"), 1u);
    EXPECT_EQ(count(text, "old run line"), 0u);
    const std::filesystem::path aside = fallbackFileOf(logFile);
    ASSERT_FALSE(aside.empty());
    EXPECT_EQ(aside.filename(), std::filesystem::path(logFile).stem().string() + "-20260102-030405.txt");
    EXPECT_GT(std::filesystem::file_size(aside), 100u * 1024 * 1024);
    std::filesystem::remove(aside);
}

// One whose first line has no time is named after its last write, in local time
TEST_F(LogTest, LargeLogFileWithoutATimeIsNamedAfterItsLastWrite)
{
    const time_t before = time(nullptr);
    if (!logFile.empty())
        writeLargeLog(logFile, "old run line\n");
    const time_t after = time(nullptr);
    EXPECT_EXIT(
    {
        LOG("new run line");
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    EXPECT_EQ(count(logged(), "old run line"), 0u);
    const std::filesystem::path aside = fallbackFileOf(logFile);
    ASSERT_FALSE(aside.empty());
    bool named = false;
    for (time_t written = before; written <= after; ++written)
    {
        tm local {};
        localtime_r(&written, &local);
        char name[64];
        snprintf(name, sizeof(name), "-%04d%02d%02d-%02d%02d%02d.txt", local.tm_year + 1900, local.tm_mon + 1,
                 local.tm_mday, local.tm_hour, local.tm_min, local.tm_sec);
        named = named || aside.filename() == std::filesystem::path(logFile).stem().string() + name;
    }
    EXPECT_TRUE(named) << aside.filename();
    std::filesystem::remove(aside);
}

#ifndef _WIN32
// The environment's string, not a copy: exit() destroys statics while the logger thread still opens the file
static std::atomic<const char*> gLogToMoveAside {nullptr};

// As another process would do between this one's open and its lock: move the large log aside and hold a new one
static void moveAsideUnderTheOpener(LogTransition transition)
{
    if (transition != LogTransition::SyncLogLocking)
        return;
    const char* const logToMoveAside = gLogToMoveAside.exchange(nullptr);
    if (logToMoveAside == nullptr)
        return;
    const std::filesystem::path name = logToMoveAside;
    const std::filesystem::path aside = name.parent_path() / (name.stem().string() + "-20260102-030405.txt");
    static_cast<void>(link(name.c_str(), aside.c_str()));
    static_cast<void>(unlink(name.c_str()));
    const int other = open(name.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
    static_cast<void>(flock(other, LOCK_EX));
    static const char line[] = "the other process's line\n";
    static_cast<void>(write(other, line, sizeof(line) - 1));
}

// The name moves on to a new file between the open and the lock: the run writes neither the archive nor the new file
TEST_F(LogTest, LogMovedAsideBetweenOpenAndLock)
{
    if (!logFile.empty())
        writeLargeLog(logFile);
    EXPECT_EXIT(
    {
        gLogToMoveAside = getenv("LOG_FILE");
        setLogTransitionHook(moveAsideUnderTheOpener);
        LOG("run after the move");
        exit(0);
    },
    testing::ExitedWithCode(0), "is in use by another process");
    const std::filesystem::path log(logFile);
    const std::filesystem::path aside = log.parent_path() / (log.stem().string() + "-20260102-030405.txt");
    EXPECT_EQ(std::filesystem::file_size(aside), 100u * 1024 * 1024 + 1);
    std::filesystem::remove(aside);
    EXPECT_EQ(logged(), "the other process's line\n");
    const std::filesystem::path own = datedPidFileOf(log);
    ASSERT_FALSE(own.empty());
    std::string content;
    readTestFile(own.string(), content);
    remove(own.string().c_str());
    EXPECT_EQ(count(content, "run after the move\n"), 1u);
}
#endif

// LogEarlyInit.cpp logs from an init_seg(lib) initializer when this variable is set
TEST_F(LogTest, LogFromEarlyInitializer)
{
    setenv("LOG_EARLY_INIT_TEST", "1", 1);
    EXPECT_EXIT(
    {
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    unsetenv("LOG_EARLY_INIT_TEST");
    EXPECT_EQ(count(logged(), "logged from an early initializer"), 1u);
}

// The early line comes before the main thread is called "main", so it has no name; the main thread's later lines do
TEST_F(LogTest, MainThreadIsNamedAfterAnEarlyLog)
{
    setenv("LOG_EARLY_INIT_TEST", "1", 1);
    EXPECT_EXIT(
    {
        LOG("on the main thread after the early line");
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    unsetenv("LOG_EARLY_INIT_TEST");
    const std::string text = logged();
    EXPECT_EQ(count(text, fmtStr("%-20s logged from an early initializer\n", "")), 1u);
    EXPECT_EQ(count(text, fmtStr("%-20s on the main thread after the early line\n", "main")), 1u);
}

// setThreadName in an early initializer comes before the main thread would be called "main": its name stays
TEST_F(LogTest, EarlySetThreadNameIsKept)
{
    setenv("LOG_EARLY_INIT_TEST", "rename", 1);
    EXPECT_EXIT(
    {
        LOG("on the main thread named early");
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    unsetenv("LOG_EARLY_INIT_TEST");
    EXPECT_EQ(count(logged(), fmtStr("%-20s on the main thread named early\n", "early name")), 1u);
}

struct CapturedLine
{
    uint32_t threadId;
    std::string threadName;
    std::string message;
};

static std::mutex gCapturedMutex;
static std::vector<CapturedLine> gCaptured;
static const std::string_view kStraddlingRecord = "straddling record";
static const std::string_view kHoldTheLoggerThread = "hold the logger thread";

// The logger thread has read the line's record and checks no pending count until released
static void holdTheLoggerThread()
{
    gStep.store(1);
    while (gStep.load() != 2)
        std::this_thread::yield();
}

// 1 while the logger thread is held writing "held line", 2 lets it go on
static std::atomic<int> gHeldLine {0};

// Called on the logger thread for its lines
static void captureLine(uint32_t threadId, std::string_view threadName, std::string_view message)
{
    {
        std::lock_guard lock(gCapturedMutex);
        gCaptured.push_back({threadId, std::string(threadName), std::string(message)});
    }
    if (message == kStraddlingRecord || message == kHoldTheLoggerThread)
        holdTheLoggerThread();
    // Held only from 0: a case that gave up on the line has let it go for good
    int notHeld = 0;
    if (message == "held line" && gHeldLine.compare_exchange_strong(notHeld, 1))
    {
        while (gHeldLine.load() != 2)
            std::this_thread::yield();
    }
}

// In this process, lines taken from the sink; each case logs from a new thread, so nothing earlier counts as a repeat
class LogLinesTest : public testing::Test
{
protected:
    void SetUp() override
    {
        std::lock_guard lock(gCapturedMutex);
        gCaptured.clear();
        setLogLineHook(captureLine);
        setRepeatCountDelays(100, 1000);
    }

    void TearDown() override
    {
        setRepeatCountDelays(kRepeatCountQuietMs, kRepeatCountMaxMs);
        setLogLineHook(nullptr);
    }

    // What body logged on a new thread, once the thread ended and LOG() returned
    static std::vector<std::string> linesOf(void (*body)())
    {
        uint32_t id = 0;
        std::thread thread([&id, body] {
            id = currentThreadId();
            body();
        });
        thread.join();
        LOG();
        std::vector<std::string> lines;
        std::lock_guard lock(gCapturedMutex);
        for (const CapturedLine& line : gCaptured)
        {
            if (line.threadId == id)
                lines.push_back(line.message);
        }
        return lines;
    }
};

static void logPrintf()
{
    LOG("int %d %i %u %x %X %o %c", -5, 6, 7u, 255, 255, 8, 'z');
    LOG("long %ld %lu %lld %llu %zu", -9L, 10UL, -11LL, 12ULL, sizeof(int));
    LOG("float %f %.2f %e %g [%10.3f] [%-8.1f]", 1.5, 2.25, 3e10, 0.0001, 4.5, 5.5);
    LOG("string %s [%10s] [%-6s] [%.3s] [%.*s] [%s]", "text", "right", "left", "abcdef", 2, "xyz", "");
    LOG("percent 100%% %s", "done");
}

TEST_F(LogLinesTest, PrintfConversions)
{
    const std::vector<std::string> expected {
        fmtStr("int %d %i %u %x %X %o %c", -5, 6, 7u, 255, 255, 8, 'z'),
        fmtStr("long %ld %lu %lld %llu %zu", -9L, 10UL, -11LL, 12ULL, sizeof(int)),
        fmtStr("float %f %.2f %e %g [%10.3f] [%-8.1f]", 1.5, 2.25, 3e10, 0.0001, 4.5, 5.5),
        "string text [     right] [left  ] [abc] [xy] []",
        "percent 100% done",
    };
    EXPECT_EQ(linesOf(logPrintf), expected);
}

static void logFmt()
{
    LOG("fmt {} {} {} {}", 1, -2LL, 3.5, true);
    const char* pointer = "pointer";
    LOG("strings {} {} {} {}", "literal", std::string("string"), std::string_view("view"), pointer);
    LOG("spec [{:>6}] [{:<6}] [{:^7}] [{:08.3f}] [{:#x}]", 42, "ab", "mid", 3.14159, 255);
    LOG("escaped {{}} {}", 7);
}

TEST_F(LogTest, InvalidFormatWidthTerminates)
{
    EXPECT_DEATH({ LOG("{:{}}", 42, -1); LOG(); }, "");
    EXPECT_EQ(count(logged(), "formatting \"{:{}}\" threw an exception: "), 1u);
}

// A custom type is formatted by the LOG's caller, so its exception reaches the caller
TEST_F(LogTest, InvalidFormatWidthOfACustomTypeThrows)
{
    EXPECT_THROW(LOG("{:{}}", Counter {7}, -1), std::format_error);
}

TEST_F(LogLinesTest, FmtFields)
{
    const std::vector<std::string> expected {
        std::format("fmt {} {} {} {}", 1, -2LL, 3.5, true),
        "strings literal string view pointer",
        std::format("spec [{:>6}] [{:<6}] [{:^7}] [{:08.3f}] [{:#x}]", 42, "ab", "mid", 3.14159, 255),
        "escaped {} 7",
    };
    EXPECT_EQ(linesOf(logFmt), expected);
}

static void logText()
{
    LOG("plain text");
    LOG("");
    LOG("literal with {} and 100%");
    LOG(std::string("std::string text"));
    LOG(std::string());
    LOG(std::string_view("string_view text"));
    LLOG("llog %d %s", 5, "printf");
    LLOG(std::string_view("llog text"));
    const int x = 3;
    const int y = 4;
    LOG_ARGS(x, y);
}

TEST_F(LogLinesTest, TextLines)
{
    const std::vector<std::string> expected {
        "plain text", "", "literal with {} and 100%", "std::string text", "", "string_view text", "llog 5 printf",
        "llog text", "x:3, y:4",
    };
    EXPECT_EQ(linesOf(logText), expected);
}

static void logLiteralArguments()
{
    LOG("literal argument %s", "kept by its address");
    LOG("literal argument {}", "in a fmt format");
    char local[] = "a local array";
    LOG("local argument %s", local);
    // A record that kept the array's address would show this later
    local[0] = 'X';
    const char* pointer = "a pointer";
    LOG("chosen argument %s", local[0] == 'X' ? "a literal" : pointer);
}

TEST_F(LogLinesTest, LiteralArguments)
{
    const std::vector<std::string> expected {
        "literal argument kept by its address", "literal argument in a fmt format", "local argument a local array",
        "chosen argument a literal",
    };
    EXPECT_EQ(linesOf(logLiteralArguments), expected);
}

static void logEmbeddedNuls()
{
    const char array[] = "a\0b";
    const char* pointer = "a\0b";
    LOG("printf [%s]", "a\0b");
    LOG("printf [%s]", array);
    LOG("printf [%s]", pointer);
    LOG("fmt [{}]", "a\0b");
    LOG("fmt [{}]", array);
    LOG("fmt [{}]", pointer);
    LOG("a\0b");
    LOG(array);
    LOG("fmt [{}]", std::string_view("a\0b", 3));
    LOG("after the last");
}

// A literal ends at its first NUL however it is spelled; only a std::string_view keeps its own length
TEST_F(LogLinesTest, EmbeddedNuls)
{
    const std::vector<std::string> expected {
        "printf [a]", "printf [a]", "printf [a]", "fmt [a]", "fmt [a]", "fmt [a]", "a", "a",
        std::string("fmt [a\0b]", 9), "after the last",
    };
    EXPECT_EQ(linesOf(logEmbeddedNuls), expected);
}

// Spelled with a literal first, each argument is a local array; the logger thread formats it after the array changed
static void logArraysSpelledLikeLiterals()
{
    LOG(kHoldTheLoggerThread);
    while (gStep.load() != 1)
        std::this_thread::yield();
    const std::string side = "BUY";
    char label[] = "BUY";
    static_assert(std::is_same_v<decltype(("BUY" == side ? label : "N/A")), const char (&)[4]>);
    LOG("printf %s", "BUY" == side ? label : "N/A");
    LOG("fmt {}", "BUY" == side ? label : "N/A");
    LOG("raw {} {}", R"(", "fake", )", label);
    LOG("BUY" == side ? label : "N/A");
    LLOG("llog %s", "BUY" == side ? label : "N/A");
    LLOG("BUY" == side ? label : "N/A");
    label[0] = 'X';
    gStep.store(2);
}

TEST_F(LogLinesTest, ArraysSpelledLikeLiteralsAreCopied)
{
    gStep.store(0);
    const std::vector<std::string> expected {
        std::string(kHoldTheLoggerThread), "printf BUY", "fmt BUY", R"(raw ", "fake",  BUY)", "BUY", "llog BUY", "BUY",
    };
    EXPECT_EQ(linesOf(logArraysSpelledLikeLiterals), expected);
}

TEST_F(LogLinesTest, LlogWritesWhatLogWrites)
{
    EXPECT_EQ(linesOf(logStatementsWithLog), statementLines());
    EXPECT_EQ(linesOf(logStatementsWithLlog), statementLines());
}

static void logChangedArguments()
{
    char buffer[16] = "before";
    std::string text = "before";
    Counter counter {1};
    LOG("buffer %s", buffer);
    LOG(buffer);
    LOG("string {}", text);
    LOG("counter {}", counter);
    memcpy(buffer, "after", 6);
    text = "after";
    counter.value = 2;
}

TEST_F(LogLinesTest, ArgumentsAreTakenAtTheCall)
{
    const std::vector<std::string> expected {"buffer before", "before", "string before", "counter 1"};
    EXPECT_EQ(linesOf(logChangedArguments), expected);
}

static void logRepeats()
{
    for (int i = 0; i < 5; ++i)
        LOG("same %d", 1);
    LOG("other");
    LOG("same %d", 1);
    LOG("same %d", 1);
}

TEST_F(LogLinesTest, RepeatsAreCounted)
{
    const std::vector<std::string> expected {
        "same 1", "repeated 4 times: same 1", "other", "same 1", "same 1",
    };
    EXPECT_EQ(linesOf(logRepeats), expected);
}

// Each LOG() waits until the logger thread has read and written the line before it
static void repeatALineTheLoggerThreadRead()
{
    const auto read = [] { LOG("read repeat"); };
    const auto split = [] { LOG("split repeat"); };
    read();
    LOG();
    read();
    read();
    LOG("after the read repeats");
    split();
    LOG();
    split();
    LOG();
    split();
    split();
    LOG();
}

// The queue keeps the line the logger thread read, so repeats added to it later are all counted, each exactly once
TEST_F(LogLinesTest, RepeatsOfALineAlreadyReadAreCounted)
{
    const std::vector<std::string> expected {
        "read repeat", "repeated 2 times: read repeat", "after the read repeats",
        "split repeat", "split repeat", "repeated 2 times: split repeat",
    };
    EXPECT_EQ(linesOf(repeatALineTheLoggerThreadRead), expected);
}

static void logLookAlikes()
{
    LOG("n %d", 1);
    LOG("n %d", 2);
    LOG("s %s", "a");
    LOG("s %s", "ab");
    LOG("{}", 0.0);
    LOG("{}", -0.0);
    LOG("{}", std::numeric_limits<double>::quiet_NaN());
    LOG("{}", std::numeric_limits<double>::quiet_NaN());
}

TEST_F(LogLinesTest, OnlyEqualArgumentsRepeat)
{
    const std::vector<std::string> expected {
        "n 1", "n 2", "s a", "s ab", "0", "-0", std::format("{}", std::numeric_limits<double>::quiet_NaN()),
        std::format("{}", std::numeric_limits<double>::quiet_NaN()),
    };
    EXPECT_EQ(linesOf(logLookAlikes), expected);
}

static void logRepeatedText()
{
    for (int i = 0; i < 3; ++i)
        LOG(std::string("text line"));
    for (int i = 0; i < 2; ++i)
        LLOG("llog %d", 1);
    for (int i = 0; i < 2; ++i)
        LOG("counter {}", Counter {7});
    for (int i = 0; i < 3; ++i)
        LOG("literal line");
}

TEST_F(LogLinesTest, TextRepeatsAreCounted)
{
    const std::vector<std::string> expected {
        "text line", "repeated 2 times: text line", "llog 1", "llog 1",
        "counter 7", "counter 7", "literal line", "repeated 2 times: literal line",
    };
    EXPECT_EQ(linesOf(logRepeatedText), expected);
}

static void logRepeatText()
{
    LOG("repeated 5 times: a");
    LOG("a");
    LOG("a");
}

TEST_F(LogLinesTest, RepeatTextFromTheCallerIsLogged)
{
    const std::vector<std::string> expected {
        "repeated 5 times: a", "a", "a",
    };
    EXPECT_EQ(linesOf(logRepeatText), expected);
}

static const size_t kHugeSize = 3 * 1024 * 1024;

static void logHugeString()
{
    LOG("before the huge line");
    LOG("{}", std::string(kHugeSize, 'x'));
    LOG("after the huge line");
}

TEST_F(LogLinesTest, LineBiggerThanTheQueue)
{
    const std::vector<std::string> lines = linesOf(logHugeString);
    ASSERT_EQ(lines.size(), 3u);
    EXPECT_EQ(lines[0], "before the huge line");
    EXPECT_EQ(lines[1], std::string(kHugeSize, 'x'));
    EXPECT_EQ(lines[2], "after the huge line");
}

static const size_t kLongSize = 100 * 1024;

static void logLongLineThreeTimes()
{
    const std::string text(kLongSize, 'r');
    for (int i = 0; i < 3; ++i)
        LOG("{}", text);
}

// A record on the heap is not in the ring to count its repeats in
TEST_F(LogLinesTest, LongLineRepeatedIsWrittenEachTime)
{
    EXPECT_TRUE(linesOf(logLongLineThreeTimes) == std::vector<std::string>(3, std::string(kLongSize, 'r')));
}

static const size_t kOverHeapLimitSize = 9 * 1024 * 1024;

// More than the heap records' 8 MiB at once, so a LOG waits for the logger thread to free some; then one over it alone
static void logPastTheHeapLimit()
{
    for (int i = 0; i < 4; ++i)
    {
        LOG("small %d", i);
        LOG("{} {}", i, std::string(kHugeSize, 'h'));
    }
    LOG("{}", std::string(kOverHeapLimitSize, 'o'));
    LOG("last");
}

TEST_F(LogLinesTest, LinesPastTheHeapLimitAreAllWritten)
{
    const std::vector<std::string> lines = linesOf(logPastTheHeapLimit);
    ASSERT_EQ(lines.size(), 10u);
    for (size_t i = 0; i < 4; ++i)
    {
        EXPECT_EQ(lines[2 * i], fmtStr("small %zu", i));
        EXPECT_TRUE(lines[2 * i + 1] == fmtStr("%zu ", i) + std::string(kHugeSize, 'h')) << "line " << i;
    }
    EXPECT_TRUE(lines[8] == std::string(kOverHeapLimitSize, 'o'));
    EXPECT_EQ(lines[9], "last");
}

static const size_t kMovingSize = 512 * 1024;

static void repeatBeforeQueueMoves()
{
    for (int i = 0; i < 3; ++i)
        LOG("line before the move");
    LLOG("%s", std::string(kMovingSize, 'm')); // an LLOG record bigger than the queue's first buffer moves it
}

TEST_F(LogLinesTest, CountNamesItsLineAfterTheQueueMoves)
{
    const std::vector<std::string> lines = linesOf(repeatBeforeQueueMoves);
    ASSERT_EQ(lines.size(), 3u);
    EXPECT_EQ(lines[0], "line before the move");
    EXPECT_EQ(lines[1], "repeated 2 times: line before the move");
    EXPECT_EQ(lines[2], std::string(kMovingSize, 'm'));
}

// A copied text's record: header, length, the text and its NUL
static size_t textRecordSize(size_t length)
{
    return logdetail::kRecordHeader + sizeof(uint32_t) + length + 1;
}

// From the thread's next record to where a record starts whose tag begins at the ring's end
static size_t bytesToTheStraddle()
{
    const logdetail::Writer& writer = *logdetail::tWriter;
    return (writer.mask + 1 - sizeof(uint64_t) - (writer.position & writer.mask)) & writer.mask;
}

static std::vector<std::string> gExpectedLines;

static void logExpected(std::string text)
{
    LOG(text);
    gExpectedLines.push_back(std::move(text));
}

// Each LOG() empties the queue, so every record lands where the thread's position says
static void overwriteTheStraddlingRecord()
{
    gExpectedLines.clear();
    logExpected("before the straddling record");
    LOG();
    if (bytesToTheStraddle() < textRecordSize(1))
    {
        logExpected(std::string(64, 's'));
        LOG();
    }
    logExpected(std::string(bytesToTheStraddle() - textRecordSize(0), 'f'));
    LOG();
    for (int i = 0; i < 3; ++i)
        LOG(kStraddlingRecord);
    gExpectedLines.emplace_back(kStraddlingRecord);
    gExpectedLines.push_back("repeated 2 times: " + std::string(kStraddlingRecord));
    while (gStep.load() != 1)
        std::this_thread::yield();
    // As big as the ring: the logger thread has read the repeated record, so this lands right after it in the same ring
    logExpected(std::string(logdetail::tWriter->mask + 1 - textRecordSize(0), 'x'));
    gStep.store(2);
}

TEST_F(LogLinesTest, CountNamesItsLineAfterTheRingOverwritesIt)
{
    gStep.store(0);
    const std::vector<std::string> lines = linesOf(overwriteTheStraddlingRecord);
    EXPECT_EQ(lines, gExpectedLines);
}

TEST_F(LogLinesTest, FlushWritesLinesOfRunningThreads)
{
    gStep.store(0);
    std::thread thread(logThenWait);
    while (gStep.load() != 1)
        std::this_thread::yield();
    LOG();
    size_t written = 0;
    size_t repeats = 0;
    {
        std::lock_guard lock(gCapturedMutex);
        for (const CapturedLine& line : gCaptured)
        {
            written += line.message.starts_with("waiting thread line ") ? 1 : 0;
            repeats += repeatsIn(line.message, "waiting thread repeat");
        }
    }
    gStep.store(2);
    thread.join();
    EXPECT_EQ(written, 1000u);
    EXPECT_EQ(repeats, 2u);
}

// A pause of the logging thread can split one run into several counts
static size_t capturedRepeats(std::string_view line)
{
    std::lock_guard lock(gCapturedMutex);
    size_t total = 0;
    for (const CapturedLine& captured : gCaptured)
        total += repeatsIn(captured.message, line);
    return total;
}

// A wait for the logger thread fails its test after this instead of hanging it
constexpr auto kLoggerThreadWait = std::chrono::seconds(30);

static bool waitForLoggerThreadRepeats(std::string_view line, size_t repeats)
{
    const auto until = std::chrono::steady_clock::now() + kLoggerThreadWait;
    while (capturedRepeats(line) < repeats)
    {
        if (std::chrono::steady_clock::now() >= until)
            return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return true;
}

static void repeatThenWait()
{
    for (int i = 0; i < 3; ++i)
        LOG("idle repeat");
    gStep.store(1);
    while (gStep.load() != 2)
        std::this_thread::yield();
}

TEST_F(LogLinesTest, LoggerThreadWritesAnIdleCount)
{
    gStep.store(0);
    std::thread thread(repeatThenWait);
    while (gStep.load() != 1)
        std::this_thread::yield();
    EXPECT_TRUE(waitForLoggerThreadRepeats("idle repeat", 2));
    gStep.store(2);
    thread.join();
    LOG();
    EXPECT_EQ(capturedRepeats("idle repeat"), 2u);
}

static void logLinesBehindAHeldOne()
{
    LOG("held line");
    for (int i = 0; i < 30; ++i)
        LOG("line behind the held one %d", i);
}

static void repeatThenWaitForTheCount(std::atomic<bool>& repeated)
{
    for (int i = 0; i < 3; ++i)
        LOG("repeat behind held lines");
    repeated.store(true);
    while (gStep.load() != 2)
        std::this_thread::yield();
}

// The logger thread is held writing a line while the repeats are logged, so the repeated line waits behind the lines
TEST_F(LogLinesTest, IdleCountFollowsALineThatWaitsToBeWritten)
{
    if constexpr (kLogMode == 0)
        GTEST_SKIP() << "logging is compiled out";
    gStep.store(0);
    gHeldLine.store(0);
    std::thread held(logLinesBehindAHeldOne);
    held.join();
    const auto until = std::chrono::steady_clock::now() + kLoggerThreadWait;
    while (gHeldLine.load() != 1 && std::chrono::steady_clock::now() < until)
        std::this_thread::yield();
    if (gHeldLine.load() != 1)
    {
        gHeldLine.store(2);
        FAIL() << "the logger thread did not write the held line";
    }
    uint32_t id = 0;
    std::atomic<bool> repeated{false};
    std::thread repeater([&id, &repeated] {
        id = currentThreadId();
        repeatThenWaitForTheCount(repeated);
    });
    while (!repeated.load())
        std::this_thread::yield();
    gHeldLine.store(2);
    EXPECT_TRUE(waitForLoggerThreadRepeats("repeat behind held lines", 2));
    gStep.store(2);
    repeater.join();
    LOG();
    std::vector<std::string> lines;
    {
        std::lock_guard lock(gCapturedMutex);
        for (const CapturedLine& line : gCaptured)
        {
            if (line.threadId == id)
                lines.push_back(line.message);
        }
    }
    ASSERT_EQ(lines.size(), 2u);
    EXPECT_EQ(lines[0], "repeat behind held lines");
    EXPECT_EQ(repeatsIn(lines[1], "repeat behind held lines"), 2u);
}

static void repeatUntilTold()
{
    LOG("running repeat");
    while (gStep.load() != 2)
    {
        LOG("running repeat");
        // Blocks for a moment each time: a loop that never blocks can keep the logger thread from running
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

TEST_F(LogLinesTest, LoggerThreadWritesARunningCount)
{
    setRepeatCountDelays(kRepeatCountQuietMs, 100);
    gStep.store(0);
    std::thread thread(repeatUntilTold);
    const auto until = std::chrono::steady_clock::now() + kLoggerThreadWait;
    bool written = false;
    while (!written && std::chrono::steady_clock::now() < until)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        std::lock_guard lock(gCapturedMutex);
        for (const CapturedLine& line : gCaptured)
            written = written || line.message.ends_with(" times: running repeat");
    }
    EXPECT_TRUE(written);
    gStep.store(2);
    thread.join();
    setRepeatCountDelays(kRepeatCountQuietMs, kRepeatCountMaxMs);
}

static void repeatAcrossRename()
{
    setThreadName("BeforeRepeats");
    LOG("renamed repeat");
    LOG("renamed repeat");
    setThreadName("AfterRepeats");
    LOG("renamed repeat");
}

// A rename ends the run: the count goes out under the old name, the next line under the new one
TEST_F(LogLinesTest, RepeatsEndAtARename)
{
    const std::vector<std::string> expected {"renamed repeat", "renamed repeat", "renamed repeat"};
    EXPECT_EQ(linesOf(repeatAcrossRename), expected);
    std::lock_guard lock(gCapturedMutex);
    std::vector<std::string> names;
    for (const CapturedLine& line : gCaptured)
    {
        if (line.message.ends_with("renamed repeat"))
            names.push_back(line.threadName);
    }
    const std::vector<std::string> expectedNames {"BeforeRepeats", "BeforeRepeats", "AfterRepeats"};
    EXPECT_EQ(names, expectedNames);
}

// A chain of calls passing an FmtArgs on, as a library's log callbacks do; below 0 the last one drops the line
static void fmtHop(int hops, const FmtArgs& args)
{
    if (hops < 0)
        return;
    if (hops > 0)
    {
        fmtHop(hops - 1, args);
        return;
    }
    vLOG(args);
}

template <typename... Args>
static void fmtLog(int hops, FmtString<Args...> format, const Args&... args)
{
    fmtForward<&fmtHop>(hops, format, args...);
}

enum class FmtSide { Buy = 1, Sell = -1 };

static void logThroughFmtArgs()
{
    const std::string reason = "price moved";
    const std::string_view venue = "ISLAND";
    char buffer[16] = "buffer";
    fmtLog(3, "order {} rejected: {}", 7, reason);
    fmtLog(3, "printf %d %u %lld %.2f %s %s %c %d", -5, 6u, -7LL, 2.5, "literal", buffer, 'z', FmtSide::Sell);
    fmtLog(3, "fmt {} {} {} {}", true, venue, 1.25, -3);
    fmtLog(3, "no placeholders");
    fmtLog(3, "printf 100%% %s", reason.c_str());
    fmtLog(3, "counter {}", Counter {4});
}

TEST_F(LogLinesTest, FmtArgsWriteWhatLogWrites)
{
    const std::vector<std::string> expected {"order 7 rejected: price moved", "printf -5 6 -7 2.50 literal buffer z -1",
                                             "fmt true ISLAND 1.25 -3", "no placeholders", "printf 100% price moved",
                                             "counter 4"};
    EXPECT_EQ(linesOf(logThroughFmtArgs), expected);
}

// Each line three times, every second one longer, from one vLOG statement, while the queue grows over several blocks
static void logRepeatedVlogsOverSeveralQueueBlocks()
{
    for (int i = 0; i < 100; ++i)
    {
        const std::string text(i % 2 == 0 ? 5 : 60, 'v');
        for (int repeat = 0; repeat < 3; ++repeat)
            fmtLog(0, "grown vlog {} {}", i, text);
    }
    gHoldLoggerStart.store(false);
    LOG();
}

// A repeat is recognized also when the line it repeats is the last one in the block before
TEST_F(LogTest, VlogRepeatsAreCountedWhileTheQueueGrows)
{
    EXPECT_EXIT(
    {
        static_cast<void>(freopen(kNullDevice, "w", stdout)); // keeps the thread's lines out of the test's console
        setLogQueueCapacity(2 * 1024, 64 * 1024);
        setRepeatCountDelays(60 * 1000, 60 * 1000);
        gHoldLoggerStart.store(true);
        setLogTransitionHook(holdLoggerStart);
        std::thread(logRepeatedVlogsOverSeveralQueueBlocks).join();
        exit(0);
    },
    testing::ExitedWithCode(0), "");
    EXPECT_EQ(count(logged(), "repeated 2 times: grown vlog "), 100u);
}

// The caller's text is gone before the logger thread formats the line: the record must hold a copy
static void logFreedTextThroughFmtArgs()
{
    auto* text = new std::string(100, 'a');
    auto* view = new std::string(50, 'v');
    char* buffer = new char[32];
    memcpy(buffer, "heap buffer", 12);
    fmtLog(2, "freed {} {}", *text, std::string_view(*view));
    fmtLog(2, "freed %s", buffer);
    std::fill(text->begin(), text->end(), 'x');
    std::fill(view->begin(), view->end(), 'x');
    memcpy(buffer, "overwritten", 12);
    delete text;
    delete view;
    delete[] buffer;
}

TEST_F(LogLinesTest, FmtArgsCopyTheirText)
{
    const std::vector<std::string> expected {"freed " + std::string(100, 'a') + " " + std::string(50, 'v'),
                                             "freed heap buffer"};
    EXPECT_EQ(linesOf(logFreedTextThroughFmtArgs), expected);
}

static void fmtWarnSink(int, const FmtArgs& args)
{
    vLOG(LogLevel::Warn, args);
}

static void logWithLevelThroughFmtArgs()
{
    fmtForward<&fmtWarnSink>(0, "order {} rejected", 7);
    fmtForward<&fmtWarnSink>(0, "counter {}", Counter {4});
    fmtForward<&fmtWarnSink>(0, "plain");
}

TEST_F(LogLinesTest, FmtArgsLevelStartsTheLine)
{
    const std::vector<std::string> expected {"[WARN] order 7 rejected", "[WARN] counter 4", "[WARN] plain"};
    EXPECT_EQ(linesOf(logWithLevelThroughFmtArgs), expected);
}

enum class FmtColor { Red, Green };

template <>
struct std::formatter<FmtColor> : std::formatter<std::string_view>
{
    auto format(FmtColor color, std::format_context& context) const
    {
        return std::formatter<std::string_view>::format(color == FmtColor::Red ? "red" : "green", context);
    }
};

static void logFieldsThroughFmtArgs()
{
    fmtLog(0, "{} {} {} {} {} {}", true, 'c', static_cast<int8_t>(-5), static_cast<uint8_t>(200), 0.1f, 0.1);
    fmtLog(0, "{:>6}|{:<4}|{:08.3f}|{:>7}", 42, "ab", 3.14159, FmtColor::Green);
    fmtLog(0, "{1} {0} {1} {{}}", "a", std::string("b"));
    fmtLog(0, "{:{}}|{:.{}f}", 7, 4, 2.5, 2);
    fmtLog(0, "%5s|%-*d|%.3s|%.*s|%lld|%c|%%", "ab", 4, 7, std::string("abcdef"), 2, std::string_view("xyz"), -1LL,
           'q');
}

static const std::vector<std::string> kFieldLines {"true c -5 200 0.1 0.1", "    42|ab  |0003.142|  green", "b a b {}",
                                                   "   7|2.50", "   ab|7   |abc|xy|-1|q|%"};

TEST_F(LogLinesTest, FmtArgsFormatEachFieldAsItsType)
{
    EXPECT_EQ(linesOf(logFieldsThroughFmtArgs), kFieldLines);
}

#if defined(_WIN32) || defined(__linux__)
// An int underneath on every compiler: g++ and clang give such an enum an unsigned type, which %.*s refuses
enum PrecisionOfThree : int { kThreeChars = 3 };

// "ABC" ends a readable page, and the page after it cannot be read
static void logBoundedTextAtThePageEnd()
{
    const size_t page = pageSize();
#ifdef _WIN32
    auto* pages = static_cast<char*>(VirtualAlloc(nullptr, 2 * page, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    DWORD previous = 0;
    VirtualProtect(pages + page, page, PAGE_NOACCESS, &previous);
#else
    void* mapped = mmap(nullptr, 2 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    auto* pages = static_cast<char*>(mapped);
    mprotect(pages + page, page, PROT_NONE);
#endif
    char* text = pages + page - 3;
    memcpy(text, "ABC", 3);
    fmtLog(0, "%.*s", 3, text);
    fmtLog(0, "short %.*s", static_cast<short>(3), text);
    fmtLog(0, "enum %.*s", kThreeChars, text);
    LOG("direct enum %.*s", kThreeChars, text);
#ifdef _WIN32
    VirtualFree(pages, 0, MEM_RELEASE);
#else
    munmap(pages, 2 * page);
#endif
}

TEST_F(LogLinesTest, FmtArgsReadAPrecisionBoundedTextNoFurther)
{
    EXPECT_EQ(linesOf(logBoundedTextAtThePageEnd),
              (std::vector<std::string> {"ABC", "short ABC", "enum ABC", "direct enum ABC"}));
}
#endif

// The second empty line is a repeat of the first, and a count of one is written as the line itself
TEST_F(LogLinesTest, TwoEmptyLinesInARow)
{
    const std::vector<std::string> expected {"", "", "after the empty lines"};
    EXPECT_EQ(linesOf(logTwoEmptyLines), expected);
}

// 70 numbers, a record larger than the thread's buffer for one that misses the ring, as a thread's first LOG does
template <size_t... I>
static void logManyNumbers(std::index_sequence<I...>)
{
    fmtLog(0,
           "{} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} "
           "{} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {}",
           static_cast<double>(I)...);
}

static void logManyNumbersFirst()
{
    logManyNumbers(std::make_index_sequence<70> {});
}

TEST_F(LogLinesTest, FmtArgsWithManyNumbersAsAThreadsFirstLog)
{
    std::string expected = "0";
    for (int i = 1; i < 70; ++i)
        expected += " " + std::to_string(i);
    EXPECT_EQ(linesOf(logManyNumbersFirst), std::vector<std::string> {expected});
}

static void logDroppedThroughFmtArgs()
{
    fmtLog(-1, "dropped {}", 1);
    fmtLog(0, "kept");
}

TEST_F(LogLinesTest, FmtArgsDroppedWriteNothing)
{
    const std::vector<std::string> expected {"kept"};
    EXPECT_EQ(linesOf(logDroppedThroughFmtArgs), expected);
}

static std::string gFmtFormatted;

static void fmtFormatSink(int, const FmtArgs& args)
{
    gFmtFormatted = args.format();
}

template <typename... Args>
static std::string fmtFormat(FmtString<Args...> format, const Args&... args)
{
    fmtForward<&fmtFormatSink>(0, format, args...);
    return gFmtFormatted;
}

TEST(FmtArgs, EmptyOutputPreservesTheOriginalLength)
{
    EXPECT_TRUE(fmtStr("%s", "").empty());
    std::string text = "SPY";
    fmtStrAppend(text, "%s", "");
    EXPECT_EQ(text, "SPY");
    text.reserve(512);
    fmtStrAppend(text, "%.*s", 0, "ignored");
    EXPECT_EQ(text, "SPY");
}

TEST(FmtArgs, FormatNow)
{
    EXPECT_EQ(fmtFormat("order {} rejected: {}", 7, std::string("late")), "order 7 rejected: late");
    // A view of part of a text has no NUL after it, which printf needs
    EXPECT_EQ(fmtFormat("view %s|", std::string_view("abcdef").substr(0, 3)), "view abc|");
    EXPECT_EQ(fmtFormat("%d %s %.1f", FmtSide::Buy, "x", 0.25f), "1 x 0.2");
    EXPECT_EQ(fmtFormat("counter {}", Counter {5}), "counter 5");
    EXPECT_EQ(fmtFormat("plain"), "plain");
}

TEST(FmtArgs, FormatNowEachFieldAsItsType)
{
    const std::vector<std::string> lines {
        fmtFormat("{} {} {} {} {} {}", true, 'c', static_cast<int8_t>(-5), static_cast<uint8_t>(200), 0.1f, 0.1),
        fmtFormat("{:>6}|{:<4}|{:08.3f}|{:>7}", 42, "ab", 3.14159, FmtColor::Green),
        fmtFormat("{1} {0} {1} {{}}", "a", std::string("b")), fmtFormat("{:{}}|{:.{}f}", 7, 4, 2.5, 2),
        fmtFormat("%5s|%-*d|%.3s|%.*s|%lld|%c|%%", "ab", 4, 7, std::string("abcdef"), 2, std::string_view("xyz"), -1LL,
                  'q')};
    EXPECT_EQ(lines, kFieldLines);
}

TEST(FmtArgs, RuntimeErrorMessage)
{
    const auto message = [](auto raise) -> std::string {
        try
        {
            raise();
        }
        catch (const std::runtime_error& error)
        {
            return error.what();
        }
        ADD_FAILURE() << "expected std::runtime_error";
        return {};
    };
    EXPECT_EQ(message([] {
        throw_runtime_error("order %04d: %s", 7, std::string_view("late!").substr(0, 4));
    }), "order 0007: late");
    EXPECT_EQ(message([] {
        throw_runtime_error("order {:04}: {}", 7, Counter {5});
    }), "order 0007: 5");
    const char* runtimeFormat = "order %d";
    EXPECT_EQ(message([&] {
        throw_runtime_error(runtimeFormat, 7);
    }), "order 7");
}

static std::vector<std::string> gFmtSeen;

static void fmtIterateSink(int, const FmtArgs& args)
{
    gFmtSeen.clear();
    for (size_t i = 0; i < args.size(); ++i)
    {
        const FmtArg arg = args[i];
        switch (arg.type())
        {
        case FmtType::Bool:
            gFmtSeen.push_back(std::format("bool {}", arg.asInt()));
            break;
        case FmtType::Char:
            gFmtSeen.push_back(std::format("char {}", static_cast<char>(arg.asInt())));
            break;
        case FmtType::Int:
            gFmtSeen.push_back(std::format("int {}", arg.asInt()));
            break;
        case FmtType::UInt:
            gFmtSeen.push_back(std::format("uint {}", arg.asUInt()));
            break;
        case FmtType::Float:
            gFmtSeen.push_back(std::format("float {}", arg.asDouble()));
            break;
        case FmtType::Text:
            gFmtSeen.push_back(std::format("text {}", arg.asText()));
            break;
        case FmtType::Pointer:
            gFmtSeen.push_back(std::format("pointer {}", arg.asPointer() == &gFmtSeen));
            break;
        case FmtType::Other:
            gFmtSeen.push_back("other");
            break;
        }
    }
}

TEST(FmtArgs, IterateTypesAndValues)
{
    const void* pointer = &gFmtSeen;
    const int16_t small = -300;
    const uint8_t byte = 200;
    fmtForward<&fmtIterateSink>(0, "%d %c %d %u %f %s %s %s %p %d %llu %d %u", true, 'c', -5, 7u, 2.5,
                                std::string("text"), std::string_view("view"), "literal", pointer, FmtSide::Sell,
                                18446744073709551615ULL, small, byte);
    const std::vector<std::string> expected {"bool 1", "char c", "int -5", "uint 7", "float 2.5", "text text",
                                             "text view", "text literal", "pointer true", "int -1",
                                             "uint 18446744073709551615", "int -300", "uint 200"};
    EXPECT_EQ(gFmtSeen, expected);
    fmtForward<&fmtIterateSink>(0, "{} {}", Counter {1}, 2.0f);
    const std::vector<std::string> custom {"other", "float 2"};
    EXPECT_EQ(gFmtSeen, custom);
}
