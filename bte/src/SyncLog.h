#pragma once
#include "format.h"
#include "date.h"
#include <string.h>

void logSync(long long timeTick, std::string_view msg);
void flushSyncLog();
void flushSyncLogIfWritten(); // the idle flush: nothing to do when no line was written since the last flush

// A line that names the format whose formatting threw, with a std::exception's what(); then the file is flushed
void writeFormatException(std::string_view format, const char* what);

extern bool AsyncLogSilent; // if set, logger discards logged messages
static const size_t kLogPrefixSize = 64;
static const size_t kThreadNameWidth = 20;

// A thread's ID and name as a line shows them, " 12345 IbClient             ", made once: a line only copies them
struct LogThreadText
{
    LogThreadText(uint32_t threadId, std::string_view threadName);
    void setName(std::string_view threadName);

    std::string_view name() const
    {
        return {text + sizeof(text) - 1 - kThreadNameWidth, nameLength};
    }

    uint32_t id;
    uint8_t nameLength = 0;
    uint8_t size;
    char text[1 + 10 + 1 + kThreadNameWidth + 1]; // ends at the array's end
};

// A line's date and time, kept as text: a date conversion is heavy math, so it runs once a minute, not for each line
class LogLinePrefix
{
public:
    // "2026-10-14 23:41:07.123   12345 IbClient             " to end at line + kLogPrefixSize; returns where it starts
    size_t write(char* line, long long ms, const LogThreadText& thread)
    {
        // Unsigned: a time before the kept minute is of another minute too
        if (static_cast<unsigned long long>(ms) - static_cast<unsigned long long>(minuteStartMs) >= kMsInMinute)
            setMinute(ms);
        const unsigned inMinute = static_cast<unsigned>(ms - minuteStartMs);
        const unsigned seconds = inMinute / 1000;
        const unsigned milli = inMinute % 1000;
        // The whole array, for a copy of a constant size: the date covers what is before the thread's text
        memcpy(line + kLogPrefixSize - sizeof(thread.text), thread.text, sizeof(thread.text));
        const size_t start = kLogPrefixSize - thread.size - kDateTimeMsLength;
        memcpy(line + start, minuteText, kDateTimeMsLength);
        char* tail = line + start + kDateTimeMsLength - 6; // "07.123"
        tail[0] = static_cast<char>('0' + seconds / 10);
        tail[1] = static_cast<char>('0' + seconds % 10);
        tail[3] = static_cast<char>('0' + milli / 100);
        tail[4] = static_cast<char>('0' + milli / 10 % 10);
        tail[5] = static_cast<char>('0' + milli % 10);
        return start;
    }

private:
    void setMinute(long long ms);

    static constexpr unsigned kMsInMinute = 60000;
    long long minuteStartMs = 0;
    char minuteText[kDateTimeMsLength + 1] = "1970-01-01 00:00:00.000";
};

// setThreadName's name for the calling thread, from this process's own copy: a crash reads it without allocating
FIRST_LOG_CODE void readThreadName(char (&name)[kThreadNameWidth + 1]);

// line: kLogPrefixSize bytes for the prefix, the message and '\n'; shared by the logger thread and synchronous writes
// epochMicro: the line's time in microseconds since 1970, as timeMicro() gives it
void writeLogLine(std::string& line, long long epochMicro, const LogThreadText& thread, bool flush);
// The same over a caller's buffer, a crash handler's on its stack: `size` bytes and a NUL after them
void writeLogLine(char* line, size_t size, long long epochMicro, const LogThreadText& thread, bool flush);
// The logger thread's first poll opens the file before any record is formatted, so a crash never has to
void openLogFileAhead();

// True while the calling thread holds the log's lock: a crash inside writeLogLine never releases it
bool holdsLogLock();

// While set, the thread's waits for the log's lock end after a second and it leaves stdio alone, so a crash goes on
void setCrashFlushing(bool flushing);
bool crashFlushing();

// A crash flush stops waiting for lines once none was written for this long
constexpr long long kCrashWaitMs = 10000;
void setCrashWaitMs(long long ms); // tests shorten it
long long crashWaitMs();

// True once ExitProcess ended the process's other threads where they stood, maybe holding a lock; never on POSIX
FIRST_LOG_CODE bool processExiting();

// While set, every line goes to it instead of the file, stdout and the debugger; it runs under the log's lock
using LogLineHook = void (*)(uint32_t threadId, std::string_view threadName, std::string_view message);
void setLogLineHook(LogLineHook hook);

// The logger's lifetime transitions; a test holds the thread making one while other threads log
enum class LogTransition
{
    SyncLogOpen,    // under the log's lock, before the log file's first open
    SyncLogLocking, // POSIX, a log file opened and not yet locked
    AsyncStart,     // on the LOG that claimed the start, before anything of it
    AsyncStartWait, // on a thread that flushes, which waits for the logger thread's first read
    AsyncPublished, // LOG sees the logger running
    AsyncRunning,   // on the logger thread, as Quill's backend is about to run there
    AsyncFirstRead, // on the logger thread, before its first read of the queues
    AsyncQueueEnd,  // on the logger thread, an ended thread's queue is read to its end and about to be removed
    AsyncEnd,       // the async logger's end, before anything ended
    AsyncDetached,  // the exiting thread's queue ended; the other threads' LOGs still queue
    AsyncEnded,     // the logger thread stopped, with every queued line and count written
    SyncLogClose,   // DestructionManager's last object, before the log file closes
    SyncLogClosed,  // the log file closed: from here on nothing is logged
};

// While set, it runs on the thread making each transition
using LogTransitionHook = void (*)(LogTransition transition);
void setLogTransitionHook(LogTransitionHook hook);
FIRST_LOG_CODE void logTransition(LogTransition transition);

// The calling thread's pending synchronous LLOG count; endRun: a different line follows, so an equal LLOG is a new line
FIRST_LOG_CODE void writeSyncRepeats(bool endRun);
// The same for a crash: the statement as written stands for the line, so no formatter and no allocator runs
void writeSyncRepeatsForCrash();

// Set by the async logger from before main on: LLOG's records and flushes go to it
using LlogRecordSink = void (*)(const unsigned char* record, size_t size);
void setLlogRedirect(LlogRecordSink sink, void (*flush)());
// An LLOG's record written synchronously, its repeats counted
void writeLlogSync(const unsigned char* record, size_t size);

#ifndef NDEBUG
inline constinit thread_local uint64_t tLogCppCalls = 0;
#endif

// First in each function that LOG or LLOG calls in the logger's .cpp files
inline void countLogCppCall()
{
#ifndef NDEBUG
    ++tLogCppCalls;
#endif
}

// The calls the thread's LOGs and LLOGs made into the logger's .cpp files, which a test checks; 0 in Release builds
inline uint64_t logCppCalls()
{
#ifndef NDEBUG
    return tLogCppCalls;
#else
    return 0;
#endif
}

// A pending repeat count is written once it stays the same for quietMs, or maxMs after its first repeat
constexpr long long kRepeatCountQuietMs = 2000;
constexpr long long kRepeatCountMaxMs = 10000;
void setRepeatCountDelays(long long quietMs, long long maxMs); // tests shorten them
long long repeatCountQuietMs();
long long repeatCountMaxMs();
