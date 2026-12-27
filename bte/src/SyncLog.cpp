#include "SyncLog.h"
#include "DestructionManager.h"
#include "debug.h"
#include "sysutil.h"
#include "date.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <algorithm>
#include <atomic>
#include <charconv>
#include <string_view>
#if defined(_WIN32) || defined(__CYGWIN__)
#include "GetProcAddr.h"
#include <windows.h>
#endif
#ifdef _WIN32
#include <share.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

bool AsyncLogSilent = false;

static const char kLogFileName[] = "log.txt";

static const char* logFileName()
{
    const char* envName = getenv("LOG_FILE");
    return (envName && envName[0]) ? envName : kLogFileName;
}

// Plain statics, still usable during static destruction
static constinit std::atomic_flag gLogLock;
static constinit FILE* gLogFile = nullptr;
static constinit bool gLogFileFailed = false; // reported once; a file that never opened is not tried again
static constinit char gFallbackFile[4096] = {}; // the file this process logs to while another process holds its own
static constexpr bool kAppendLogFile = (kLogMode & LogFileAppend) != 0;
static constexpr long long kLogFileMaxBytes = 100LL * 1024 * 1024; // an appended file past it is moved aside
static constinit std::atomic<LogLineHook> gLogLineHook {nullptr};
static constinit std::atomic<bool> gLogClosed {false}; // set under the log's lock
static constinit std::atomic<bool> gWrittenSinceFlush {false};
static constinit std::atomic<LogTransitionHook> gLogTransitionHook {nullptr};

#if defined(_WIN32) || defined(__CYGWIN__)
using ShutdownInProgress = BOOLEAN(NTAPI*)();

static ShutdownInProgress lookUpShutdownInProgress()
{
    ShutdownInProgress inProgress = nullptr;
    GetProcAddr("ntdll.dll", "RtlDllShutdownInProgress", inProgress);
    return inProgress;
}

// Looked up before main: at the exit the lookup would wait for the loader lock
static const ShutdownInProgress gShutdownInProgress = lookUpShutdownInProgress();
#endif

FIRST_LOG_CODE bool processExiting()
{
#if defined(_WIN32) || defined(__CYGWIN__)
    return gShutdownInProgress != nullptr && gShutdownInProgress() != FALSE;
#else
    return false;
#endif
}

FIRST_LOG_CODE void readThreadName(char (&name)[kThreadNameWidth + 1])
{
    const char* given = givenThreadName();
    size_t length = 0;
    for (; length < kThreadNameWidth && given[length] != 0; ++length)
        name[length] = given[length];
    name[length] = '\0';
}

// Taken once, so log times stay monotonic across clock and daylight saving changes
static long long localTimeOffsetSeconds()
{
    static constinit bool known = false;
    static constinit long long offset = 0;
    if (!known)
    {
        offset = localTimeOffset(time(nullptr));
        known = true;
    }
    return offset;
}

LogThreadText::LogThreadText(uint32_t threadId, std::string_view threadName) : id(threadId)
{
    memset(text, ' ', sizeof(text));
    char* at = text + sizeof(text) - 2 - kThreadNameWidth;
    const char* idEnd = at;
    do
    {
        *--at = static_cast<char>('0' + threadId % 10);
        threadId /= 10;
    } while (threadId != 0);
    const size_t digits = static_cast<size_t>(idEnd - at);
    size = static_cast<uint8_t>(1 + std::max<size_t>(digits, 7) + 1 + kThreadNameWidth + 1);
    setName(threadName);
}

void LogThreadText::setName(std::string_view threadName)
{
    nameLength = static_cast<uint8_t>(std::min(threadName.size(), kThreadNameWidth));
    char* at = text + sizeof(text) - 1 - kThreadNameWidth;
    memcpy(at, threadName.data(), nameLength);
    memset(at + nameLength, ' ', kThreadNameWidth - nameLength);
}

void LogLinePrefix::setMinute(long long ms)
{
    const long long inMinute = ms % kMsInMinute;
    minuteStartMs = ms - (inMinute < 0 ? inMinute + kMsInMinute : inMinute);
    formatDateTimeMs(minuteText, minuteStartMs);
}

// Under the log's lock
static constinit LogLinePrefix gLinePrefix;

// line: kLogPrefixSize bytes; returns where in them the prefix starts
static size_t printLogPrefix(char* line, long long epochMicro, const LogThreadText& thread)
{
    return gLinePrefix.write(line, epochMicro / 1000 + localTimeOffsetSeconds() * 1000, thread);
}

static constinit thread_local bool tHoldsLogLock = false;
static constinit thread_local bool tCrashFlushing = false;
static constinit std::atomic<long long> gCrashWaitMs {kCrashWaitMs};

// False only on a crash-flushing thread that waited a second, or the shorter time of a test
static bool lockLog()
{
    long long waitingSince = 0;
    while (gLogLock.test_and_set(std::memory_order_acquire))
    {
        if (tCrashFlushing)
        {
            const long long now = timeTicks();
            if (waitingSince == 0)
                waitingSince = now;
            else if (ticksToMs(now - waitingSince) >= std::min(1000LL, crashWaitMs()))
                return false;
        }
        yieldThread();
    }
    tHoldsLogLock = true;
    return true;
}

static void unlockLog()
{
    tHoldsLogLock = false;
    gLogLock.clear(std::memory_order_release);
}

bool holdsLogLock()
{
    return tHoldsLogLock;
}

void setCrashFlushing(bool flushing)
{
    tCrashFlushing = flushing;
}

bool crashFlushing()
{
    return tCrashFlushing;
}

void setCrashWaitMs(long long ms)
{
    gCrashWaitMs.store(ms, std::memory_order_relaxed);
}

long long crashWaitMs()
{
    return gCrashWaitMs.load(std::memory_order_relaxed);
}

// Under the log lock or after the last writer has finished
static void reportLogFileFailure(const char* what)
{
    const int error = errno;
    const char* name = gFallbackFile[0] ? gFallbackFile : logFileName();
    if (!gLogFileFailed)
        fprintf(stderr, "log file %s: %s: %s\n", name, what, strerror(error));
    gLogFileFailed = true;
}

// "log.txt" and "1234" give "log-1234.txt" beside it; false if it doesn't fit
static bool nameBeside(const char* name, const char* suffix, char* out, size_t size)
{
    const char* base = name;
    for (const char* c = name; *c; ++c)
    {
        if (*c == '/' || *c == '\\')
            base = c + 1;
    }
    const char* extension = strrchr(base, '.');
    if (extension == nullptr)
        extension = base + strlen(base);
    const int length = snprintf(out, size, "%.*s-%s%s", static_cast<int>(extension - name), name, suffix, extension);
    return length > 0 && static_cast<size_t>(length) < size;
}

// A line starting "2026-10-21 09:40:11" gives "20261021-094011", which sorts as the times do
static bool stampOfLine(const char* line, size_t length, char (&stamp)[16])
{
    static constexpr char kShape[] = "0000-00-00 00:00:00";
    if (length < sizeof(kShape) - 1)
        return false;
    size_t out = 0;
    for (size_t i = 0; i + 1 < sizeof(kShape); ++i)
    {
        const bool digit = line[i] >= '0' && line[i] <= '9';
        if (kShape[i] == '0' ? !digit : line[i] != kShape[i])
            return false;
        if (digit)
            stamp[out++] = line[i];
        if (i == 9)
            stamp[out++] = '-';
    }
    stamp[out] = '\0';
    return true;
}

// "log.txt" gives "log-20261021-094011.txt" beside it: its first line's time, else its last write's
static bool asideName(const char* name, const char* firstBytes, size_t length, time_t written, char* out, size_t size)
{
    char stamp[16];
    if (!stampOfLine(firstBytes, length, stamp))
    {
        tm local {};
        localtime_r(&written, &local);
        const int stampLength = snprintf(stamp, sizeof(stamp), "%04d%02d%02d-%02d%02d%02d", local.tm_year + 1900,
                                         local.tm_mon + 1, local.tm_mday, local.tm_hour, local.tm_min, local.tm_sec);
        if (stampLength >= static_cast<int>(sizeof(stamp)))
            return false;
    }
    return nameBeside(name, stamp, out, size);
}

// "log.txt" gives "log-20261021-094011-1234.txt" beside it: this run's first line's time, then the process's id
static bool setFallbackFile(const char* name, long long epochMicro)
{
    char prefix[kLogPrefixSize];
    const size_t start = printLogPrefix(prefix, epochMicro, LogThreadText(0, ""));
    char stamp[16];
    char suffix[48];
    if (stampOfLine(prefix + start, kLogPrefixSize - start, stamp))
        snprintf(suffix, sizeof(suffix), "%s-%u", stamp, currentProcessId());
    else
        snprintf(suffix, sizeof(suffix), "%u", currentProcessId());
    if (nameBeside(name, suffix, gFallbackFile, sizeof(gFallbackFile)))
        return true;
    gFallbackFile[0] = '\0';
    return false;
}

#ifdef _WIN32
// Before the open: a file another process holds refuses the rename, and rename never replaces an existing file
static void moveAsideIfLarge(const char* name)
{
    WIN32_FILE_ATTRIBUTE_DATA info {};
    if (!GetFileAttributesExA(name, GetFileExInfoStandard, &info))
        return;
    if ((static_cast<long long>(info.nFileSizeHigh) << 32 | info.nFileSizeLow) <= kLogFileMaxBytes)
        return;
    const FILETIME at = info.ftLastWriteTime;
    // FILETIME counts 100 ns steps from 1601
    const time_t written = time_t((static_cast<long long>(at.dwHighDateTime) << 32 | at.dwLowDateTime) / 10000000 -
                                  11644473600LL);
    char firstBytes[32];
    size_t length = 0;
    if (FILE* file = _fsopen(name, "rb", _SH_DENYNO))
    {
        length = fread(firstBytes, 1, sizeof(firstBytes), file);
        fclose(file);
    }
    char aside[sizeof(gFallbackFile)];
    if (asideName(name, firstBytes, length, written, aside, sizeof(aside)))
        rename(name, aside);
}
#else
// Once this process holds the file at the name: link refuses an existing name, so another file there stays
static bool moveAside(const char* name, time_t written)
{
    // A descriptor of its own: the log's is write-only
    char firstBytes[32];
    ssize_t length = -1;
    const int reader = open(name, O_RDONLY | O_CLOEXEC);
    if (reader >= 0)
    {
        length = read(reader, firstBytes, sizeof(firstBytes));
        close(reader);
    }
    char aside[sizeof(gFallbackFile)];
    if (!asideName(name, firstBytes, length > 0 ? static_cast<size_t>(length) : 0, written, aside, sizeof(aside)))
        return false;
    return link(name, aside) == 0 && unlink(name) == 0;
}

static FILE* streamOf(int fd)
{
    FILE* file = fdopen(fd, kAppendLogFile ? "ab" : "wb");
    if (file == nullptr)
        close(fd);
    return file;
}
#endif

// Taken exclusively, so that two processes never write one file; nullptr with held set when another process has it
static FILE* openExclusively(const char* name, bool& held, [[maybe_unused]] bool mayMoveAside)
{
#ifdef _WIN32
    // N: a child process inheriting the handle would hold the file after this process ended
    FILE* file = _fsopen(name, kAppendLogFile ? "abN" : "wbN", _SH_DENYWR);
    held = file == nullptr && _doserrno == ERROR_SHARING_VIOLATION;
    return file;
#else
    // Tries again when the name has moved on to a new file by the time the lock is taken, as when moved aside meanwhile
    for (int attempt = 0; attempt < 4; ++attempt)
    {
        const int fd = open(name, O_WRONLY | O_CREAT | O_CLOEXEC | (kAppendLogFile ? O_APPEND : 0), 0666);
        // EBUSY: Cygwin's word for a file a Windows process holds
        held = fd < 0 && errno == EBUSY;
        if (fd < 0)
            return nullptr;
        // A device such as /dev/null is every process's; only a regular file is locked, then emptied unless appended
        struct stat info {};
        if (fstat(fd, &info) != 0 || !S_ISREG(info.st_mode))
            return streamOf(fd);
        logTransition(LogTransition::SyncLogLocking);
        // Only another holder sends this process elsewhere; on a file system without locks the file is written unlocked
        held = flock(fd, LOCK_EX | LOCK_NB) != 0 && errno == EWOULDBLOCK;
        struct stat named {};
        const bool moved =
            !held && (stat(name, &named) != 0 || named.st_ino != info.st_ino || named.st_dev != info.st_dev);
        if (held || moved || (!kAppendLogFile && ftruncate(fd, 0) != 0))
        {
            close(fd);
            if (moved)
                continue;
            return nullptr;
        }
        // Its size now that it is this process's
        if (fstat(fd, &info) == 0 && kAppendLogFile && mayMoveAside && info.st_size > kLogFileMaxBytes &&
            moveAside(name, info.st_mtime))
        {
            close(fd);
            mayMoveAside = false;
            continue;
        }
        return streamOf(fd);
    }
    return nullptr;
#endif
}

#ifdef _WIN32
static void appendUtf8(std::string& out, const wchar_t* text, int length)
{
    const int size = WideCharToMultiByte(CP_UTF8, 0, text, length, nullptr, 0, nullptr, nullptr);
    if (size <= 0)
        return;
    const size_t at = out.size();
    out.resize(at + static_cast<size_t>(size));
    WideCharToMultiByte(CP_UTF8, 0, text, length, out.data() + at, size, nullptr, nullptr);
}
#endif

// The executable's full path; not its arguments, which can hold a credential (TradingApp's --telegram token)
static void appendExecutablePath(std::string& out)
{
#ifdef _WIN32
    wchar_t path[MAX_PATH * 4];
    const DWORD length = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
    appendUtf8(out, path, static_cast<int>(length));
#elif defined(__linux__) || defined(__CYGWIN__)
    char path[4096];
    const ssize_t length = readlink("/proc/self/exe", path, sizeof(path));
    if (length > 0)
        out.append(path, static_cast<size_t>(length));
#elif defined(__APPLE__)
    char path[4096];
    uint32_t size = sizeof(path);
    if (_NSGetExecutablePath(path, &size) == 0)
        out += path;
#endif
}

// The run's start line, made as the file opens; a file opened ahead of the first line waits to take that line's time.
// Plain data: lines are written past the static destructors, until DestructionManager closes the log
struct RunStart
{
    char line[kLogPrefixSize + 4096];
    size_t size; // 0: none waits
#if HAVE_LEAKFINDER
    const char* timestamp; // the start line's first 23 characters
#endif
    long long openedAt; // in microseconds since 1970
    uint32_t threadId;
    char threadName[kThreadNameWidth + 1];
};

static constinit RunStart gRunStart {}; // under the log's lock

// A first line logged longer than this before the file opened gives the start line the time of the open instead
static constexpr long long kRunStartMaxEarlierMicro = 10 * 1000000LL;

// Under the log's lock: by the thread that opens the file
static void makeRunStart(long long openedAt)
{
    std::string line(kLogPrefixSize, ' ');
    line += "==== log start, pid " + std::to_string(currentProcessId()) + ": ";
    appendExecutablePath(line);
    line.resize(std::min(line.size(), sizeof(gRunStart.line) - 1));
    line += '\n';
    memcpy(gRunStart.line, line.data(), line.size());
    gRunStart.size = line.size();
    gRunStart.openedAt = openedAt;
    gRunStart.threadId = currentThreadId();
    readThreadName(gRunStart.threadName);
}

// Under the log's lock
static void writeRunStart(long long firstLineAt)
{
    const bool longBefore = gRunStart.openedAt - firstLineAt > kRunStartMaxEarlierMicro;
    const long long at = longBefore ? gRunStart.openedAt : firstLineAt;
    const size_t start = printLogPrefix(gRunStart.line, at, LogThreadText(gRunStart.threadId, gRunStart.threadName));
#if HAVE_LEAKFINDER
    gRunStart.timestamp = gRunStart.line + start;
#endif
    fwrite(gRunStart.line + start, 1, gRunStart.size - start, gLogFile);
    gRunStart.size = 0;
}

// Under the log's lock; a file another process holds stays that process's, and this one logs to a file beside it
static void openLogFile(long long epochMicro, bool ahead)
{
#ifdef _WIN32
    if constexpr (kAppendLogFile)
        moveAsideIfLarge(logFileName());
#endif
    bool held = false;
    gLogFile = openExclusively(logFileName(), held, true);
    if (held && setFallbackFile(logFileName(), epochMicro))
    {
        gLogFile = openExclusively(gFallbackFile, held, false);
        if (gLogFile != nullptr)
        {
            fprintf(stderr, "log file %s is in use by another process; this one logs to %s\n", logFileName(),
                    gFallbackFile);
        }
    }
    if (gLogFile == nullptr)
        reportLogFileFailure("cannot open");
    else
    {
        makeRunStart(epochMicro);
        if (!ahead)
            writeRunStart(epochMicro);
    }
}

void writeLogLine(char* line, size_t size, long long epochMicro, const LogThreadText& thread, bool flush)
{
    if (AsyncLogSilent || !lockLog())
        return;
    if (gLogClosed)
    {
        unlockLog();
        return;
    }
    if (const LogLineHook hook = gLogLineHook.load(std::memory_order_acquire))
    {
        const std::string_view message(line + kLogPrefixSize, size - kLogPrefixSize - 1);
        {
            const logdetail::CallbackRun callback;
            hook(thread.id, thread.name(), message);
        }
        unlockLog();
        return;
    }
    const size_t start = printLogPrefix(line, epochMicro, thread);
    const std::string_view text = std::string_view(line, size).substr(start);
    if constexpr ((kLogMode & (LogFileTruncate | LogFileAppend)) != 0)
    {
        // Never from a crash: opening allocates, and the logger thread opened it ahead at its first poll
        if (gLogFile == nullptr && !gLogFileFailed && !tCrashFlushing)
        {
            logTransition(LogTransition::SyncLogOpen);
            openLogFile(epochMicro, false);
        }
        if (gLogFile != nullptr)
        {
            if (gRunStart.size != 0)
                writeRunStart(epochMicro);
            if (fwrite(text.data(), 1, text.size(), gLogFile) != text.size() || (flush && fflush(gLogFile) != 0))
                reportLogFileFailure("cannot write");
        }
    }
#if defined(_WIN32) || defined(__CYGWIN__)
    if constexpr ((kLogMode & LogDebugger) != 0)
    {
        // Without a debugger the call takes a mutex every process of the session shares, and only a viewer reads it
        if (IsDebuggerPresent())
            OutputDebugStringA(text.data());
    }
#endif
    if constexpr ((kLogMode & LogStdout) != 0)
    {
        if (!tCrashFlushing)
            fwrite(text.data(), 1, text.size(), stdout);
    }
    if constexpr ((kLogMode & LogStderr) != 0)
    {
        if (!tCrashFlushing)
            fwrite(text.data(), 1, text.size(), stderr);
    }
    gWrittenSinceFlush.store(true, std::memory_order_relaxed);
    unlockLog();
}

void writeLogLine(std::string& line, long long epochMicro, const LogThreadText& thread, bool flush)
{
    writeLogLine(line.data(), line.size(), epochMicro, thread, flush);
}

void openLogFileAhead()
{
    if constexpr ((kLogMode & (LogFileTruncate | LogFileAppend)) != 0)
    {
        if (AsyncLogSilent || !lockLog())
            return;
        if (!gLogClosed && gLogFile == nullptr && !gLogFileFailed
            && gLogLineHook.load(std::memory_order_acquire) == nullptr)
        {
            logTransition(LogTransition::SyncLogOpen);
            openLogFile(timeMicro(), true);
        }
        unlockLog();
    }
}

// Every later line, on any thread, is dropped
static void closeSyncLog()
{
    logTransition(LogTransition::SyncLogClose);
    // Where the runtime skips thread_local destructors at exit, the closing thread's count is still pending
    writeSyncRepeats(false);
    lockLog();
    FILE* file = gLogFile;
    gLogFile = nullptr;
    gLogClosed = true;
    unlockLog();
    if (file != nullptr)
    {
#if HAVE_LEAKFINDER
        // No more writers. Resolve the stacks outside the log lock and only for a run that opened a file.
        if (writeExitLeakReport && gRunStart.timestamp)
        {
            char heading[128];
            snprintf(heading, sizeof(heading), "\n==== memory leaks, pid %u, log started %.23s ====\n",
                     currentProcessId(), gRunStart.timestamp);
            writeExitLeakReport(file, heading);
            if (ferror(file))
                reportLogFileFailure("cannot write leak report");
        }
#endif
        if (fclose(file) != 0)
            reportLogFileFailure("cannot flush");
    }
    fflush(stdout);
    logTransition(LogTransition::SyncLogClosed);
}

// A shared owner for this callback would itself appear in the exit leak report.
[[maybe_unused]] static const bool gSyncLogCloserRegistered = (DestructionManager::onDestroy(1, closeSyncLog), true);

bool logdetail::syncLinesDropped()
{
    return gLogClosed.load(std::memory_order_acquire) || processExiting();
}

void setLogLineHook(LogLineHook hook)
{
    gLogLineHook.store(hook, std::memory_order_release);
}

void setLogTransitionHook(LogTransitionHook hook)
{
    gLogTransitionHook.store(hook, std::memory_order_release);
}

FIRST_LOG_CODE void logTransition(LogTransition transition)
{
    if (const LogTransitionHook hook = gLogTransitionHook.load(std::memory_order_acquire))
        hook(transition);
}

void flushSyncLog()
{
    if (!lockLog())
        return;
    gWrittenSinceFlush.store(false, std::memory_order_relaxed);
    if (gLogFile != nullptr && fflush(gLogFile) != 0)
        reportLogFileFailure("cannot flush");
    unlockLog();
    // A crash flushes only the file: a pipe nobody reads or a selection in the console could hold stdio for good
    if (tCrashFlushing)
        return;
    fflush(stdout);
    fflush(stderr);
}

void flushSyncLogIfWritten()
{
    if (gWrittenSinceFlush.load(std::memory_order_relaxed))
        flushSyncLog();
}

static void writeSyncLine(long long timeTick, std::string_view msg, std::string_view threadName)
{
    std::string line;
    line.reserve(kLogPrefixSize + 128);
    line.resize(kLogPrefixSize);
    line += msg;

    if (line.back() != '\n')
        line += '\n';
    writeLogLine(line, ticksToMicro(timeTick), LogThreadText(currentThreadId(), threadName), false);
}

void logSync(long long timeTick, std::string_view msg)
{
    char threadName[kThreadNameWidth + 1];
    readThreadName(threadName);
    writeSyncLine(timeTick, msg, threadName);
}

void writeFormatException(std::string_view format, const char* what)
{
    std::string line(kLogPrefixSize, ' ');
    line += "formatting ";
    logdetail::appendQuoted(line, format);
    line += " threw an exception";
    if (what != nullptr)
    {
        line += ": ";
        line += what;
    }
    line += '\n';
    char name[kThreadNameWidth + 1];
    readThreadName(name);
    writeLogLine(line, timeMicro(), LogThreadText(currentThreadId(), name), false);
    flushSyncLog();
}

static constinit std::atomic<LlogRecordSink> gLlogSink {nullptr};
static constinit std::atomic<void (*)()> gLlogFlush {nullptr};
static constinit std::atomic<long long> gRepeatQuietMs {kRepeatCountQuietMs};
static constinit std::atomic<long long> gRepeatMaxMs {kRepeatCountMaxMs};

void setLlogRedirect(LlogRecordSink sink, void (*flush)())
{
    gLlogFlush.store(flush, std::memory_order_release);
    gLlogSink.store(sink, std::memory_order_release);
}

void setRepeatCountDelays(long long quietMs, long long maxMs)
{
    gRepeatQuietMs.store(quietMs, std::memory_order_relaxed);
    gRepeatMaxMs.store(maxMs, std::memory_order_relaxed);
}

long long repeatCountQuietMs()
{
    return gRepeatQuietMs.load(std::memory_order_relaxed);
}

long long repeatCountMaxMs()
{
    return gRepeatMaxMs.load(std::memory_order_relaxed);
}

static void formatRecord(const unsigned char* record, std::string& text)
{
    uint64_t tag;
    memcpy(&tag, record + sizeof(uint64_t), sizeof(tag));
    logdetail::siteOf(tag).format(record + logdetail::kRecordHeader, text);
}

// The thread's last synchronous LLOG record and the repeats of it counted since; no heap, so the leak finder sees none
struct SyncRepeats
{
    unsigned char last[512] {};
    size_t size = 0; // 0: none kept, as for a record too big for last
    uint64_t count = 0;
    long long firstRepeatAt = 0;
    long long lastRepeatAt = 0;
    char threadName[kThreadNameWidth + 1] {}; // the thread's name when the kept line was written

    FIRST_LOG_CODE void writeCount();
};

// Not defined in the class: g++ puts no inline function into a section of plain ones
FIRST_LOG_CODE void SyncRepeats::writeCount()
{
    if (count == 0)
        return;
    const uint64_t repeats = count;
    count = 0;
    std::string text;
    formatRecord(last, text);
    // One repeat is the line itself again
    if (repeats > 1)
        text.insert(0, "repeated " + std::to_string(repeats) + " times: ");
    writeSyncLine(lastRepeatAt, text, threadName);
}

// No destructor: LLOGs in the thread's own thread_local destructors and in static destruction still find it
static constinit thread_local SyncRepeats tSyncRepeats;
static constinit thread_local bool tSyncRepeatsEnded = false;

// Made at the thread's first synchronous LLOG; after its destructor no one writes a count, so each LLOG is its own line
struct SyncRepeatsAtExit
{
    ~SyncRepeatsAtExit()
    {
        // ExitProcess may have ended the log lock's holder
        if (!processExiting())
            tSyncRepeats.writeCount();
        tSyncRepeatsEnded = true;
    }
};

FIRST_LOG_CODE void writeSyncRepeats(bool endRun)
{
    tSyncRepeats.writeCount();
    if (endRun)
        tSyncRepeats.size = 0;
}

void writeSyncRepeatsForCrash()
{
    SyncRepeats& repeats = tSyncRepeats;
    if (repeats.count == 0)
        return;
    const uint64_t count = repeats.count;
    repeats.count = 0;
    uint64_t tag;
    memcpy(&tag, repeats.last + sizeof(uint64_t), sizeof(tag));
    const logdetail::Site& site = logdetail::siteOf(tag);
    constexpr size_t kTextMax = 512;
    char line[kLogPrefixSize + kTextMax + 2];
    memset(line, ' ', kLogPrefixSize);
    logdetail::BoundedText text {line + kLogPrefixSize, kTextMax};
    char number[24] {};
    text += "repeated ";
    text += std::string_view(number, std::to_chars(number, number + sizeof(number), count).ptr - number);
    text += count > 1 ? " times: " : " time: ";
    if (site.text == nullptr)
        text += "a LOG";
    else
        logdetail::appendQuoted(text, site.text);
    text.markCut();
    const size_t size = kLogPrefixSize + text.size;
    line[size] = '\n';
    line[size + 1] = '\0';
    const LogThreadText thread(currentThreadId(), repeats.threadName);
    writeLogLine(line, size + 1, ticksToMicro(repeats.lastRepeatAt), thread, false);
}

// With no async logger, LLOG counts its thread's repeats as LOG does; only their thread writes the count
static void writeLlogRecord(const unsigned char* record, size_t size)
{
    SyncRepeats& repeats = tSyncRepeats;
    if (kLogRepeatCheck && !tSyncRepeatsEnded)
    {
        thread_local SyncRepeatsAtExit atExit;
        static_cast<void>(atExit);
        // The tag and the arguments equal, a record repeats the last one; a rename between the two ends the run
        constexpr size_t kTag = sizeof(uint64_t);
        constexpr size_t kArgs = logdetail::kRecordHeader;
        if (repeats.size == size && memcmp(repeats.last + kTag, record + kTag, sizeof(uint64_t)) == 0 &&
            memcmp(repeats.last + kArgs, record + kArgs, size - kArgs) == 0 &&
            strncmp(repeats.threadName, givenThreadName(), kThreadNameWidth) == 0)
        {
            const long long now = timeTicks();
            if (repeats.count == 0)
                repeats.firstRepeatAt = now;
            ++repeats.count;
            repeats.lastRepeatAt = now;
            if (ticksToMs(now - repeats.firstRepeatAt) >= repeatCountMaxMs())
                repeats.writeCount();
            return;
        }
        repeats.writeCount();
        // None kept until this record's line is written: its formatter may throw, and then it is no line to repeat
        repeats.size = 0;
    }
    std::string text;
    formatRecord(record, text);
    logSync(timeTicks(), text);
    if (kLogRepeatCheck && !tSyncRepeatsEnded && size <= sizeof(repeats.last))
    {
        memcpy(repeats.last, record, size);
        repeats.size = size;
        readThreadName(repeats.threadName);
    }
}

void logdetail::logFromCallback()
{
    fputs("LOG called from a std::formatter or the line hook, which must not log\n", stderr);
    abort();
}

void logdetail::submitLlog(const unsigned char* record, size_t size)
{
    countLogCppCall();
    if (syncLinesDropped())
        return;
    if (const LlogRecordSink sink = gLlogSink.load(std::memory_order_acquire))
    {
        sink(record, size);
        return;
    }
    writeLlogSync(record, size);
}

void writeLlogSync(const unsigned char* record, size_t size)
{
    // ExitProcess may have ended the log lock's holder where it stood
    if (processExiting())
        return;
    writeLlogRecord(record, size);
}

void logdetail::llogText(std::string_view text)
{
    countLogCppCall();
    recordFields<true>(kTextSite, text);
}

void logdetail::llogFlush()
{
    countLogCppCall();
    if (syncLinesDropped())
        return;
    writeSyncRepeats(false);
    if (void (*const flush)() = gLlogFlush.load(std::memory_order_acquire))
        flush();
    else
        flushSyncLog();
}
