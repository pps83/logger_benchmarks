// The sink takes thread names from bte's own name records, so Quill doesn't read them on each thread's first log
#define QUILL_NO_THREAD_NAME_SUPPORT
#include "AsyncLog.h"
#include "SyncLog.h"
#include "DestructionManager.h"
#include "sysutil.h"
#include "quill/Backend.h"
#include "quill/Frontend.h"
#include "quill/GlobalState.h"
#include "quill/sinks/Sink.h"
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <atomic>
#include <bit>
#include <charconv>
#include <chrono>
#include <exception>
#include <memory>
#include <new>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif


// A burst grows the queue up to 2 MiB; past that the caller waits for the logger thread, no line is dropped
struct QueueOptions : quill::FrontendOptions
{
    static constexpr quill::QueueType queue_type = quill::QueueType::UnboundedBlocking;
    static constexpr size_t initial_queue_capacity = 256u * 1024u;
    static constexpr size_t unbounded_queue_max_capacity = 2u * 1024u * 1024u;
    static constexpr bool enable_immediate_flush = false;
};

static constinit size_t gQueueCapacity = QueueOptions::initial_queue_capacity;
static constinit size_t gQueueMaxCapacity = QueueOptions::unbounded_queue_max_capacity;

using Frontend = quill::FrontendImpl<QueueOptions>;
using Queue = quill::detail::UnboundedSPSCQueue;

static constexpr bool quillRoundsAsRingSize()
{
    for (size_t size = 0; size <= 4 * logdetail::kRecordAlign; ++size)
    {
        if (quill::detail::align_queue_record_size(size) != logdetail::ringSize(size))
            return false;
    }
    return true;
}
static_assert(quillRoundsAsRingSize(),
              "Quill rounds a record's room differently: set logdetail::kRecordAlign to match");

// Distinct tags stop the linker from merging these
static constexpr quill::MacroMetadata kLineMetadata {"", "", "{}", "line", quill::LogLevel::Info,
                                               quill::MacroMetadata::Event::Log};
static constexpr quill::MacroMetadata kThreadNameMetadata {"", "", "{}", "thread name", quill::LogLevel::Info,
                                                     quill::MacroMetadata::Event::Log};
// A thread's last record: at it the logger thread drops the thread's name, so its names do not grow with every thread
static constexpr quill::MacroMetadata kThreadEndMetadata {"", "", "{}", "thread end", quill::LogLevel::Info,
                                                    quill::MacroMetadata::Event::Log};

using logdetail::siteOf;

// A queued record's line; returns where its arguments end. noexcept: a formatter's exception has no caller to go to
static const unsigned char* formatRecord(const unsigned char* record, std::string& out) noexcept
{
    uint64_t tag;
    memcpy(&tag, record + sizeof(uint64_t), sizeof(tag));
    out.clear();
    // Caught too: MinGW's g++ at -O0 lets the exception pass the noexcept, and Quill decodes the record without end
    try
    {
        return siteOf(tag).format(record + logdetail::kRecordHeader, out);
    }
    catch (...)
    {
        std::terminate();
    }
}

// "repeated N times: " and the repeated record's line; one repeat is the line itself again
static void formatRepeatCount(std::string& out, uint64_t count, const unsigned char* record)
{
    formatRecord(record, out);
    if (count > 1)
        out.insert(0, "repeated " + std::to_string(count) + " times: ");
}

// The ring that every thread's long records are built in, made at the first; its pages, kept, fault in only once
#ifndef LOG_LONG_RECORD_RING
#define LOG_LONG_RECORD_RING (8 * 1024 * 1024)
#endif
static constexpr size_t kLongRingSize = LOG_LONG_RECORD_RING;
static_assert(std::has_single_bit(kLongRingSize), "the ring of long records takes a power of two bytes");

// Starts each block of the ring: its record follows; a block at the ring's end that no record fits in has none
struct LongBlock
{
    size_t size;               // the whole block's bytes
    std::atomic<bool> written; // the logger thread wrote its line: the block's room can be taken again
};
static constexpr size_t kLongBlockHeader = 16;
static_assert(sizeof(LongBlock) <= kLongBlockHeader);

struct LongRing
{
    // A spin lock, as gQueuesLock: a LOG may come before constructors run, and std::mutex is not constinit everywhere
    std::atomic_flag lock;
    std::atomic<unsigned char*> storage {nullptr}; // made under the lock, read without it by whoever gives room back
    // Counted from the ring's start without wrapping: the oldest block not given back, and where the next one starts
    size_t read = 0;
    size_t write = 0;
    // The tickets of the LOGs waiting for room: the next one given out, and the one whose turn it is
    size_t nextTicket = 0;
    size_t serving = 0;
};
static constinit LongRing gLongRing;

struct LongRingLock
{
    LongRingLock()
    {
        take();
    }
    ~LongRingLock()
    {
        gLongRing.lock.clear(std::memory_order_release);
    }
    // Lets the other LOGs take the lock, and takes it again
    void pause()
    {
        gLongRing.lock.clear(std::memory_order_release);
        std::this_thread::yield();
        take();
    }
    static void take()
    {
        while (gLongRing.lock.test_and_set(std::memory_order_acquire))
            std::this_thread::yield();
    }
};

// The long records larger than the ring, or made when its room could not be waited for, on the heap; in bytes
static constinit std::atomic<size_t> gHeapRecordBytes {0};

static bool inLongRing(const unsigned char* record)
{
    const auto at = reinterpret_cast<uintptr_t>(record);
    const auto start = reinterpret_cast<uintptr_t>(gLongRing.storage.load(std::memory_order_acquire));
    return start != 0 && at >= start && at < start + kLongRingSize;
}

const unsigned char* logdetail::formatLongRecord(const unsigned char* bytes, std::string& out)
{
    uintptr_t address;
    size_t size;
    memcpy(&address, bytes, sizeof(address));
    memcpy(&size, bytes + sizeof(address), sizeof(size));
    auto* record = reinterpret_cast<unsigned char*>(address);
    formatRecord(record, out);
    if (inLongRing(record))
    {
        reinterpret_cast<LongBlock*>(record - kLongBlockHeader)->written.store(true, std::memory_order_release);
        return bytes + sizeof(address) + sizeof(size);
    }
    delete[] record;
    gHeapRecordBytes.fetch_sub(size, std::memory_order_relaxed);
    return bytes + sizeof(address) + sizeof(size);
}

// The name and end records of a thread's queue, as text records
static constexpr logdetail::Site kThreadNameSite {&logdetail::formatText, "thread name"};
static constexpr logdetail::Site kThreadEndSite {&logdetail::formatText, "thread end"};

// The time LOG read `counter`, in microseconds since 1970: the unit of a line's time everywhere below
static long long toEpochMicro(uint64_t counter)
{
    return tsc::ticksToMicro(tsc::rawToTicks(static_cast<long long>(counter)));
}

// The milliseconds since LOG read `counter`
static long long msSince(uint64_t counter)
{
    return tsc::ticksToMs(static_cast<long long>(logdetail::timestamp() - counter));
}

// A crash waits for the queued lines as long as this keeps moving
static constinit std::atomic<uint64_t> gLinesWritten {0};
// A crash flush's request for the pending counts, and the last request the logger thread served
static constinit std::atomic<uint64_t> gCountsWanted {0};
static constinit std::atomic<uint64_t> gCountsWritten {0};

static uint32_t threadIdOf(std::string_view id)
{
    uint32_t value = 0;
    std::from_chars(id.data(), id.data() + id.size(), value);
    return value;
}

// The logger thread's state for one queue: its thread's ID and name, how much of its last record's count is written
struct QueueReader
{
    quill::detail::ThreadContext* context;
    QueueReader* next;
    LogThreadText thread;
    uint64_t writtenRepeats;
    long long pendingSince; // when the idle check first saw a count to write, in timeTicks (0: none)
};

// A decoded record's message: its count line's length, last repeat's counter value, queue's reader; that line; its text
static constexpr size_t kMessageReader = sizeof(uint32_t) + sizeof(uint64_t);
static constexpr size_t kMessageHeader = kMessageReader + sizeof(QueueReader*);

static void startMessage(std::string& message, QueueReader* reader)
{
    message.assign(kMessageHeader, '\0');
    memcpy(message.data() + kMessageReader, &reader, sizeof(reader));
}

// A count of one is the line itself, which may be empty, so no count line has a length of its own
static constexpr uint32_t kNoCountLine = UINT32_MAX;

static void endCountLine(std::string& message, bool counted, uint64_t repeatedAt)
{
    const auto size = counted ? static_cast<uint32_t>(message.size() - kMessageHeader) : kNoCountLine;
    memcpy(message.data(), &size, sizeof(size));
    memcpy(message.data() + sizeof(size), &repeatedAt, sizeof(repeatedAt));
}

// Writes lines to the log file, stdout and the debugger
class LogSink : public quill::Sink
{
public:
    void write_log(const quill::LogRecord& record) override
    {
        const quill::MacroMetadata* metadata = record.log_metadata;
        uint32_t countSize;
        uint64_t repeatedAt;
        memcpy(&countSize, record.log_message.data(), sizeof(countSize));
        memcpy(&repeatedAt, record.log_message.data() + sizeof(countSize), sizeof(repeatedAt));
        const bool counted = countSize != kNoCountLine;
        const std::string_view countLine = record.log_message.substr(kMessageHeader, counted ? countSize : 0);
        const std::string_view message = record.log_message.substr(kMessageHeader + countLine.size());
        QueueReader* reader;
        memcpy(&reader, record.log_message.data() + kMessageReader, sizeof(reader));
        const long long time = toEpochMicro(record.log_timestamp);
        if (counted)
            writeLine(countLine, toEpochMicro(repeatedAt), reader->thread);
        if (metadata == &kThreadNameMetadata)
        {
            reader->thread.setName(message);
            return;
        }
        if (metadata == &kThreadEndMetadata)
            return;
        writeLine(message, time, reader->thread);
    }

    void flush_sink(quill::SinkFlushReason reason) override
    {
        if (reason == quill::SinkFlushReason::Periodic)
            flushSyncLogIfWritten();
        else
            flushSyncLog();
    }

private:
    void writeLine(std::string_view text, long long time, const LogThreadText& thread)
    {
        line.resize(kLogPrefixSize);
        line.append(text);
        // As logSync does: a message that ends its line itself gets no empty line after it
        if (line.back() != '\n')
            line += '\n';
        writeLogLine(line, time, thread, false);
        gLinesWritten.fetch_add(1, std::memory_order_relaxed);
    }

    std::string line;
};

static constinit std::atomic<bool> gLoggerStarted {false};

// The logger thread's start: claimed by one first LOG, which makes the thread, and the thread runs Quill's backend
enum class StartStage
{
    None,
    Claimed,    // the claiming LOG makes the thread
    ThreadMade, // the logger thread makes Quill's state and backend
    Running,    // Quill's backend runs on the logger thread until the end stops it
    NoThread,   // the thread failed to start, the logger ended before any LOG, or the thread stopped at the end
};
static constinit std::atomic<StartStage> gStartStage {StartStage::None};
static constinit std::atomic<bool> gLoggerEnded {false};
static constinit std::atomic<int> gQuillUsers {0};

// No logger thread reads the queues: each thread writes the lines it queued itself
static bool noLoggerThread()
{
    return gStartStage.load(std::memory_order_acquire) == StartStage::NoThread;
}

// Taken around a Quill call made without gQueuesLock: the logger's end waits for it before it frees Quill's managers
struct QuillUse
{
    QuillUse()
    {
        gQuillUsers.fetch_add(1);
    }

    ~QuillUse()
    {
        gQuillUsers.fetch_sub(1);
    }

    QuillUse(const QuillUse&) = delete;
    QuillUse& operator=(const QuillUse&) = delete;

    // Sequentially consistent with the logger's end: either this sees no logger or the end sees this use
    explicit operator bool() const
    {
        return gLoggerStarted.load();
    }
};
static constinit thread_local bool tQueueEnded = false; // the thread's later LOGs write synchronously

#ifdef _WIN32
static constinit thread_local bool tThreadExiting = false;

// Before the runtime's thread_local destructors (.CRT$XLD), as Windows calls TLS callbacks in their section's order
static void NTAPI markThreadExiting(PVOID, DWORD reason, PVOID)
{
    if (reason == DLL_THREAD_DETACH)
        tThreadExiting = true;
}
#endif

// No queue for a thread whose first LOG comes in its exit destructors: on Windows its ThreadExit would never run
static bool exitingWithoutQueue()
{
#ifdef _WIN32
    return tThreadExiting && quill::detail::FrontendThreadState::thread_context == nullptr;
#else
    return false;
#endif
}
// A thread writes its own queue until the logger thread takes the queues over, and again once that thread stopped
static constinit std::atomic<bool> gLoggerReading {false};
static constinit thread_local bool tLoggerThread = false;

// Held around a thread's queue writes outside LOG and around the logger's end, so neither passes the other
static constinit std::atomic_flag gQueuesLock;
static constinit thread_local bool tHoldsQueuesLock = false;

// Recursive, so a thread holding it can still log, as a formatter of its unread records may
struct QueuesLock
{
    const bool taken = !tHoldsQueuesLock;

    QueuesLock()
    {
        if (!taken)
            return;
        while (gQueuesLock.test_and_set(std::memory_order_acquire))
            std::this_thread::yield();
        tHoldsQueuesLock = true;
    }

    ~QueuesLock()
    {
        if (!taken)
            return;
        tHoldsQueuesLock = false;
        gQueuesLock.clear(std::memory_order_release);
    }
};

// On the heap and listed for the logger's end: readable even when a runtime skips the thread's destructors
struct ThreadQueue
{
    logdetail::Writer writer;
    ThreadQueue* next;
    uint32_t threadId;
    char threadName[kThreadNameWidth + 1];
};

static constinit ThreadQueue* gThreadQueues = nullptr; // under gQueuesLock
static constinit thread_local ThreadQueue* tThreadQueue = nullptr;

static void detachThread();

// Made right after the thread's Quill context, so it ends first
struct ThreadExit
{
    ~ThreadExit()
    {
        detachThread();
    }
};

static Queue& queueOf(quill::detail::ThreadContext* context)
{
    return context->get_spsc_queue<QueueOptions::queue_type>();
}

// The thread's last record ends where its next one starts (one as big as the ring wraps to 0)
static size_t recordSize(const logdetail::Writer& writer, const unsigned char* record)
{
    const size_t size = ((writer.position & writer.mask) - static_cast<size_t>(record - writer.storage)) & writer.mask;
    return size != 0 ? size : writer.mask + 1;
}

// Quill's producer state is used only between handOver and takeOver: for room in a new node, or for a pooled context
static void handOver(Queue& queue)
{
    queue.producer_writer().writer_pos = logdetail::tWriter->position;
}

// Under gQueuesLock, which the logger's end holds to clear safeEnd: next with room after it for the largest record of
// numbers, and safeEnd before the room's end and before the ring wraps; both null without that room
static void setFastRoom(logdetail::Writer& writer)
{
    const size_t room = writer.limit.load(std::memory_order_relaxed) - writer.position;
    if (static_cast<ptrdiff_t>(room) < static_cast<ptrdiff_t>(logdetail::kFastRecordMax))
    {
        writer.next = nullptr;
        writer.safeEnd.store(nullptr, std::memory_order_relaxed);
        return;
    }
    unsigned char* next = writer.storage + (writer.position & writer.mask);
    unsigned char* roomEnd = next + (room - logdetail::kFastRecordMax);
    unsigned char* wrap = writer.storage + writer.mask;
    writer.next = next;
    writer.safeEnd.store(roomEnd < wrap ? roomEnd : wrap, std::memory_order_relaxed);
}

static void takeOver(Queue& queue)
{
    logdetail::Writer& writer = *logdetail::tWriter;
    writer.storage = reinterpret_cast<unsigned char*>(queue.producer_storage());
    writer.mask = queue.producer_mask();
    const quill::detail::BoundedSPSCQueue::Writer& producer = queue.producer_writer();
    writer.position = producer.writer_pos;
    // At most reserve's largest record: Quill keeps the last record read, so a larger one could leave the next no room
    const size_t room = producer.reader_pos_cache_plus_capacity - writer.position;
    writer.limit.store(writer.position + (room < gQueueMaxCapacity / 2 ? room : gQueueMaxCapacity / 2),
                       std::memory_order_relaxed);
    writer.published = &queue.producer_atomic_writer_pos();
    setFastRoom(writer);
}

// Under gQueuesLock: a name or end record in the calling thread's queue; false when the queue has no room for it now
FIRST_LOG_CODE static bool queueThreadRecord(const logdetail::Site& site, std::string_view text)
{
    const size_t size = logdetail::kRecordHeader + logdetail::fieldSize(text);
    logdetail::Writer& writer = *logdetail::tWriter;
    unsigned char* at = nullptr;
    if (logdetail::fits(writer, size))
        at = writer.storage + (writer.position & writer.mask);
    else
    {
        auto& queue = quill::detail::FrontendThreadState::thread_context->get_spsc_queue<QueueOptions::queue_type>();
        handOver(queue);
        at = reinterpret_cast<unsigned char*>(queue.prepare_write(size));
        takeOver(queue);
    }
    if (at == nullptr)
        return false;
    logdetail::writeRecord(at, logdetail::timestamp(), logdetail::recordTag(site), text);
    writer.last.store(at, std::memory_order_relaxed);
    logdetail::publish(writer, size);
    setFastRoom(writer);
    return true;
}

// Under gQueuesLock, for the logger's end: from here on every LOG is written synchronously, by its own thread
static void closeQueues()
{
    // Each thread's next LOG, a repeat too, finds no room; the logger thread writes the counts left as it stops
    for (ThreadQueue* thread = gThreadQueues; thread != nullptr; thread = thread->next)
    {
        // The room first: a LOG finding no last record to repeat finds no room either
        thread->writer.limit.store(thread->writer.published->load(), std::memory_order_relaxed);
        thread->writer.safeEnd.store(nullptr, std::memory_order_relaxed);
        thread->writer.last.store(logdetail::kNoRecord, std::memory_order_release);
    }
    gLoggerEnded.store(true, std::memory_order_release);
}

// Under gQueuesLock as the logger ends: a thread that logs after the end gives up its queue and leaves this list
static std::string threadsHoldingQueues()
{
    std::string threads;
    for (ThreadQueue* thread = gThreadQueues; thread != nullptr; thread = thread->next)
    {
        if (!threads.empty())
            threads += ", ";
        fmtStrAppend(threads, "%u", thread->threadId);
        if (thread->threadName[0] != '\0')
            fmtStrAppend(threads, " %s", thread->threadName);
    }
    return threads;
}

// The threads still holding a queue at the logger's end should have ended before it
static void reportThreadsHoldingQueues(const std::string& threads)
{
    if (threads.empty())
        return;
    std::string line(kLogPrefixSize, ' ');
    line += "threads still holding a log queue at the logger's end: " + threads + '\n';
    char name[kThreadNameWidth + 1];
    readThreadName(name);
    writeLogLine(line, timeMicro(), LogThreadText(currentThreadId(), name), false);
}

static long long recordMicro(const unsigned char* record)
{
    uint64_t recorded;
    memcpy(&recorded, record, sizeof(recorded));
    return toEpochMicro(recorded);
}

static void writeUnreadLine(std::string_view text, long long time, std::string_view name)
{
    std::string line(kLogPrefixSize, ' ');
    line += text;
    if (line.back() != '\n')
        line += '\n';
    writeLogLine(line, time, LogThreadText(currentThreadId(), name), false);
}

// On the thread itself, before the logger thread reads: unread records and their counts; the next LOG repeats none
static void writeUnread(quill::detail::ThreadContext* context)
{
    // Ahead of the formatting, as the logger thread's first poll does: a crash in a formatter must find the file open
    openLogFileAhead();
    auto& queue = context->get_spsc_queue<QueueOptions::queue_type>();
    char threadName[kThreadNameWidth + 1];
    readThreadName(threadName);
    std::string name = threadName;
    std::string text;
    // A record's count is written before the next record's line, but formatted before the next read, which may free it
    std::string repeats;
    uint64_t repeatedAt = 0;
    bool counted = false; // a count of one is the line itself, which may be empty
    for (auto read = queue.prepare_read(); read.read_pos != nullptr; read = queue.prepare_read())
    {
        const auto* record = reinterpret_cast<const unsigned char*>(read.read_pos);
        const long long time = recordMicro(record);
        if (counted)
            writeUnreadLine(repeats, toEpochMicro(repeatedAt), name);
        uint64_t tag;
        memcpy(&tag, record + sizeof(uint64_t), sizeof(tag));
        queue.finish_read(static_cast<size_t>(formatRecord(record, text) - record));
        if (&siteOf(tag) == &kThreadNameSite)
            name = text;
        else if (&siteOf(tag) != &kThreadEndSite)
            writeUnreadLine(text, time, name);
        const uint64_t count = logdetail::repeatCount(record);
        counted = count != 0;
        if (counted)
        {
            formatRepeatCount(repeats, count, record);
            repeatedAt = logdetail::repeatTime(record);
        }
    }
    if (counted)
        writeUnreadLine(repeats, toEpochMicro(repeatedAt), name);
    queue.commit_read();
    logdetail::tWriter->last.store(logdetail::kNoRecord, std::memory_order_relaxed);
}

// Under gQueuesLock: later LOGs write synchronously; until the logger thread reads, the queue's records go first
static void endQueue()
{
    if (tQueueEnded)
        return;
    tQueueEnded = true;
    for (ThreadQueue** link = &gThreadQueues; *link != nullptr; link = &(*link)->next)
    {
        if (*link == tThreadQueue)
        {
            *link = tThreadQueue->next;
            break;
        }
    }
    if (tThreadQueue == nullptr)
        return;
    if (quill::detail::ThreadContext* context = quill::detail::FrontendThreadState::thread_context)
    {
        // Also before writeUnread: the context may be pooled for a new thread, which takes over Quill's producer state
        handOver(queueOf(context));
        const bool readLater = gLoggerEnded.load(std::memory_order_relaxed) && !noLoggerThread();
        if (!readLater && !gLoggerReading.load(std::memory_order_relaxed))
            writeUnread(context);
    }
    logdetail::tWriter = &logdetail::kNoWriter;
    delete tThreadQueue;
    tThreadQueue = nullptr;
}

// Under gQueuesLock, so a full queue keeps the name: waiting for room would hold the lock the logger's first read takes
static void sendThreadEnd()
{
    if (quill::detail::FrontendThreadState::thread_context == nullptr || tThreadQueue == nullptr ||
        !gLoggerStarted.load(std::memory_order_relaxed) || gLoggerEnded.load(std::memory_order_relaxed))
    {
        return;
    }
    static_cast<void>(queueThreadRecord(kThreadEndSite, {}));
}

// After the logger's end its thread still writes the queued lines; a thread's later line waits until it stopped
static void waitForLoggerThreadStop()
{
    if (tLoggerThread)
        return;
    while (gLoggerEnded.load(std::memory_order_acquire) && !noLoggerThread() && !processExiting())
        std::this_thread::yield();
}

static void detachThread()
{
    // ExitProcess ended the other threads, maybe one holding gQueuesLock, and nothing reads the queues any more
    if (tQueueEnded || processExiting())
        return;
    waitForLoggerThreadStop();
    QueuesLock lock;
    sendThreadEnd();
    endQueue();
}

// Made by the thread's first call, with the queue's sizes as set then
FIRST_LOG_CODE INLINE_ALL_CALLS static quill::detail::ThreadContext* localThreadContext()
{
    // For the logger, made later on the logger thread: a queue made first would claim its own sizes as the options
    INLINE_CALLS quill::detail::check_frontend_options(quill::detail::FrontendOptionsValues::of<QueueOptions>());
    quill::detail::FrontendOptionsValues options = quill::detail::FrontendOptionsValues::of<QueueOptions>();
    options.initial_queue_capacity = gQueueCapacity;
    options.unbounded_queue_max_capacity = gQueueMaxCapacity;
    options.prefault_queue = false; // the thread's first LOG touches only the pages it writes
    // The logger thread faults the rest of the queue in, so the queue is placed in this thread's node by name
    static_assert(kNoNumaNode == quill::detail::no_numa_node);
    options.numa_node = gNumaNodeCount > 1 ? currentNumaNode() : kNoNumaNode;
    INLINE_CALLS return quill::detail::get_scoped_thread_context_impl(options);
}

// Under gQueuesLock, at a thread's first LOG: makes its Quill context and queues the thread's name ahead of its line
FIRST_LOG_CODE static quill::detail::ThreadContext* attachThread()
{
    // A count of the thread's synchronous LLOGs goes before its first queued line
    writeSyncRepeats(true);
    quill::detail::ThreadContext* context = localThreadContext();
    quill::detail::FrontendThreadState::thread_context = context;
    thread_local ThreadExit threadExit;
    static_cast<void>(threadExit);
    ThreadQueue* thread = new ThreadQueue {{}, gThreadQueues, currentThreadId(), {}};
    gThreadQueues = thread;
    tThreadQueue = thread;
    logdetail::tWriter = &thread->writer;
    readThreadName(thread->threadName);
    takeOver(queueOf(context));
    // A new queue has room for it
    static_cast<void>(queueThreadRecord(kThreadNameSite, thread->threadName));
    return context;
}

// Before gQueuesLock, so threads making their first LOG together allocate their queues in parallel
FIRST_LOG_CODE static void makeThreadContext()
{
    if (const QuillUse use; use)
        static_cast<void>(localThreadContext());
}

// setThreadName calls it; a thread that has not logged yet sends its name with its first LOG instead
static bool writeOwnQueuedLines();

static void sendRenamedThreadName(const char* name)
{
    if (quill::detail::FrontendThreadState::thread_context == nullptr || tQueueEnded)
        return;
    // The part of the name a line shows
    const std::string_view shown(name, strnlen(name, kThreadNameWidth));
    while (true)
    {
        {
            QueuesLock lock;
            if (gLoggerEnded.load(std::memory_order_relaxed) || tQueueEnded)
                return;
            if (queueThreadRecord(kThreadNameSite, shown))
            {
                snprintf(tThreadQueue->threadName, sizeof(tThreadQueue->threadName), "%.*s",
                         static_cast<int>(shown.size()), shown.data());
                return;
            }
        }
        // A full queue waits for the logger thread; until that thread reads, this one empties its own queue
        if (!gLoggerReading.load(std::memory_order_acquire))
            static_cast<void>(writeOwnQueuedLines());
        else
            std::this_thread::yield();
    }
}

static void reportQuillError(const std::string& message)
{
    // Quill reports each growth of a thread's queue through the same call; that is no error
    if (message.find(" Quill INFO: Allocated a new SPSC queue ") != std::string::npos)
        return;
    logSync(timeTicks(), message);
}

// At its first poll: Quill names no thread when thread names are off, and MSVC keeps a terminate handler per thread
static void setUpLoggerThread()
{
    static constinit thread_local bool done = false;
    if (done)
        return;
    done = true;
    setThreadName("AsyncLog");
    setLoggerThreadCrashHooks();
    openLogFileAhead();
}

// How a run of equal LOGs is counted, so that no LOG of the run, nor the different one after it, calls into this file:
// - A LOG equal to its thread's last record writes its time into that record's header, in the queue, then adds one to
//   the count there, and writes nothing else (LogRecord.h, recordFields). Only the thread writes them, the count with a
//   plain load and a release store; the logger thread only reads them, the count first. The count line has the time.
// - The count can grow after the logger thread has read the record and written its line. So Quill keeps the last
//   record it read from each queue until it reads the next one (keep_last_record), also across a new node of the
//   queue: the thread never writes over a record whose count it may still add to.
// - The logger thread writes the count in three places: before the thread's next line, as it decodes the next record
//   (storeRecord); by itself, the quiet delay after the last repeat or every maximum delay (writeIdleRepeats); and
//   as Quill ends the queue, when the thread ended or the logger stops (endQueueReader). QueueReader keeps how much
//   of the count is written, and each place writes only the rest, so every repeat is counted exactly once.
// - The thread's queue starts with its name record, and its last record with kNoRecord, which no LOG equals.

// The last record read from the queue, which Quill keeps until it reads the next; null if none, or not a bte record
static const unsigned char* lastRead(quill::detail::ThreadContext& context)
{
    const std::byte* read = context.get_spsc_queue<QueueOptions::queue_type>().last_record();
    const auto* record = reinterpret_cast<const unsigned char*>(read);
    if (record == nullptr)
        return nullptr;
    uint64_t tag;
    memcpy(&tag, record + sizeof(uint64_t), sizeof(tag));
    return (tag & 1) != 0 ? record : nullptr;
}

static uint64_t repeatsOfLastRead(quill::detail::ThreadContext& context)
{
    const unsigned char* record = lastRead(context);
    return record != nullptr ? logdetail::repeatCount(record) : 0;
}

static constinit QueueReader* gQueueReaders = nullptr; // the logger thread's

// A record read before, by the thread itself or for a thread that had this context before, had its count written
static QueueReader& readerOf(quill::detail::ThreadContext& context)
{
    void*& state = context.compact_queue_state();
    if (state == nullptr)
    {
        const uint64_t written = repeatsOfLastRead(context);
        const LogThreadText thread(threadIdOf(context.thread_id()), "");
        gQueueReaders = new QueueReader {&context, gQueueReaders, thread, written, 0};
        state = gQueueReaders;
    }
    return *static_cast<QueueReader*>(state);
}

static constexpr long long kRepeatCheckMs = 100;

// The count the logger thread writes itself, once the line it repeats is written; the thread may repeat it further
static void writeRepeats(QueueReader& reader, uint64_t repeats)
{
    const unsigned char* record = lastRead(*reader.context);
    std::string line(kLogPrefixSize, ' ');
    std::string text;
    formatRepeatCount(text, repeats - reader.writtenRepeats, record);
    line += text;
    if (line.back() != '\n')
        line += '\n';
    reader.writtenRepeats = repeats;
    reader.pendingSince = 0;
    // The real time of the last repeat, so up to the quiet delay older than other threads' lines written before it
    const long long time = toEpochMicro(logdetail::repeatTime(record));
    writeLogLine(line, time, reader.thread, true);
}

// Quill calls it as it removes the context, or stops, with every line of the queue written
static void endQueueReader(quill::detail::ThreadContext& context)
{
    auto* reader = static_cast<QueueReader*>(context.compact_queue_state());
    if (const uint64_t repeats = repeatsOfLastRead(context); repeats > reader->writtenRepeats)
        writeRepeats(*reader, repeats);
    for (QueueReader** link = &gQueueReaders; *link != nullptr; link = &(*link)->next)
    {
        if (*link == reader)
        {
            *link = reader->next;
            break;
        }
    }
    delete reader;
}

// A count no next line writes: after the quiet delay since its last repeat, or the maximum delay since it was seen
static void writeIdleRepeats()
{
    static long long lastCheck = 0;
    const long long now = timeTicks();
    // A crash flush wants every count now, as long as its line is written
    const uint64_t countsWanted = gCountsWanted.load(std::memory_order_acquire);
    const bool forced = countsWanted != gCountsWritten.load(std::memory_order_relaxed);
    if (!forced && ticksToMs(now - lastCheck) < kRepeatCheckMs)
        return;
    lastCheck = now;
    bool skipped = false;
    for (QueueReader* reader = gQueueReaders; reader != nullptr; reader = reader->next)
    {
        const uint64_t repeats = repeatsOfLastRead(*reader->context);
        if (repeats <= reader->writtenRepeats)
        {
            reader->pendingSince = 0;
            continue;
        }
        if (reader->pendingSince == 0)
            reader->pendingSince = now;
        // The repeated line itself goes out first: its record left the queue and its event the transit buffer
        quill::detail::ThreadContext* context = reader->context;
        const bool lineWritten =
            context->get_spsc_queue<QueueOptions::queue_type>().empty() && !context->has_transit_events();
        const bool quiet = msSince(logdetail::repeatTime(lastRead(*context))) >= repeatCountQuietMs();
        const bool overdue = ticksToMs(now - reader->pendingSince) >= repeatCountMaxMs();
        if (lineWritten && (quiet || overdue || forced))
            writeRepeats(*reader, repeats);
        else if (forced)
            skipped = true; // the request stays open until the line is written
    }
    if (forced && !skipped)
        gCountsWritten.store(countsWanted, std::memory_order_release);
}

// Before Quill's backend lists the queues, which sets their reader's state: from here on no thread reads its own queue
static void startReading()
{
    logTransition(LogTransition::AsyncFirstRead);
    QueuesLock lock;
    gLoggerReading.store(true, std::memory_order_relaxed);
}

// Quill's backend stopped, with every queued line written: each thread reads its own queue again, for what is left
static void stopReading()
{
    QueuesLock lock;
    gLoggerReading.store(false, std::memory_order_relaxed);
    gStartStage.store(StartStage::NoThread, std::memory_order_release);
}

static void onLoggerPoll()
{
    setUpLoggerThread();
    writeIdleRepeats();
}

// Under a QuillUse, so the backend runs until the request is served; one request, so later lines cannot hold it
static void waitForQueuedLines()
{
    const uint64_t request = quill::Backend::request_flush_all();
    if (request == 0)
        return;
    while (!quill::Backend::wait_flush_all(request, std::chrono::seconds(1)))
        continue;
}

// From the start's claim on; false after a second, as when this thread holds the loader lock the logger thread needs
static bool waitForFirstRead()
{
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (!gLoggerReading.load(std::memory_order_acquire))
    {
        const StartStage stage = gStartStage.load(std::memory_order_acquire);
        if (stage == StartStage::None || stage == StartStage::NoThread || processExiting() ||
            std::chrono::steady_clock::now() >= until)
        {
            return false;
        }
        std::this_thread::yield();
    }
    return true;
}

// The logger thread writes every pending count once its line is written, as its idle check does; a second at most
static void waitForPendingCounts()
{
    if (quill::Backend::get_thread_id() == currentThreadId())
        return;
    const uint64_t wanted = gCountsWanted.fetch_add(1, std::memory_order_acq_rel) + 1;
    quill::Backend::notify();
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (gCountsWritten.load(std::memory_order_acquire) < wanted && std::chrono::steady_clock::now() < until)
        std::this_thread::yield();
}

// A crash right after the first LOG waits for the logger thread; false if it never ran, so Quill's state may not exist
static bool waitForLoggerThread()
{
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(crashWaitMs());
    StartStage stage = gStartStage.load(std::memory_order_acquire);
    while ((stage == StartStage::Claimed || stage == StartStage::ThreadMade) &&
           std::chrono::steady_clock::now() < until)
    {
        std::this_thread::yield();
        stage = gStartStage.load(std::memory_order_acquire);
    }
    return stage == StartStage::Running;
}

// One request: the lines queued now, not those other threads keep logging meanwhile; crashWaitMs without a line ends it
static void waitWhileLinesWritten()
{
    const uint64_t request = quill::Backend::request_flush_all();
    uint64_t written = gLinesWritten.load(std::memory_order_relaxed);
    while (!quill::Backend::wait_flush_all(request, std::chrono::milliseconds(crashWaitMs())))
    {
        const uint64_t now = gLinesWritten.load(std::memory_order_relaxed);
        if (now == written)
            break;
        written = now;
    }
}

// Until the logger thread reads, the thread writes its own queued lines; false once it reads
static bool writeOwnQueuedLines()
{
    QueuesLock lock;
    // Past the logger's end the queue is the logger thread's until it stopped; then the thread ends it itself
    if (gLoggerEnded.load(std::memory_order_relaxed))
    {
        if (noLoggerThread())
            endQueue();
        return true;
    }
    if (gLoggerReading.load(std::memory_order_relaxed))
        return false;
    quill::detail::ThreadContext* context = quill::detail::FrontendThreadState::thread_context;
    // A context and no ended queue mean the thread's queue is listed
    if (context != nullptr && !tQueueEnded)
    {
        writeUnread(context);
        // writeUnread took the name record too, and the logger thread names the thread's later lines only from one
        static_cast<void>(queueThreadRecord(kThreadNameSite, tThreadQueue->threadName));
    }
    return true;
}

// The thread's queued lines and their counts go first, also those queued before the logger is published
static void writeQueuedLinesFirst()
{
    waitForLoggerThreadStop();
    if (!gLoggerReading.load(std::memory_order_acquire) && writeOwnQueuedLines())
        return;
    if (const QuillUse use; use && quill::Backend::get_thread_id() != currentThreadId())
    {
        waitForQueuedLines();
        waitForPendingCounts();
    }
}

// The timestamp and the count aside, an equal record repeats the last one; the tag first, as kNoRecord has no more
static bool repeatsLast(const logdetail::Writer& writer, const unsigned char* last, const unsigned char* record,
                        size_t size)
{
    constexpr size_t kTag = sizeof(uint64_t);
    constexpr size_t kArgs = logdetail::kRecordHeader;
    return memcmp(last + kTag, record + kTag, sizeof(uint64_t)) == 0 &&
           recordSize(writer, last) == logdetail::ringSize(size) &&
           memcmp(last + kArgs, record + kArgs, size - kArgs) == 0;
}

// Room in the thread's queue; reserve gives a thread's first record its queue, and with it its own Writer
FIRST_LOG_CODE static unsigned char* roomFor(size_t size)
{
    logdetail::Writer& writer = *logdetail::tWriter;
    return logdetail::fits(writer, size) ? writer.storage + (writer.position & writer.mask) : logdetail::reserve(size);
}

FIRST_LOG_CODE void logdetail::placeBuilt(unsigned char* at, size_t size)
{
    Writer& writer = *tWriter;
    writer.last.store(at, std::memory_order_relaxed);
    unsigned char* const end = at + ringSize(size);
    const bool inFastRoom = at == writer.next && end <= writer.safeEnd.load(std::memory_order_relaxed);
    publish(writer, size);
    // As LOG's own records: the queues' lock only when the record leaves the fast room
    if (inFastRoom)
        writer.next = end;
    else
        refreshFastRoom();
}

// Timed again as it is placed: Quill orders the queues' records by time, and making a queue takes up to 200 us
FIRST_LOG_CODE static void placeRecord(unsigned char* at, const unsigned char* record, size_t size)
{
    memcpy(at, record, size);
    const uint64_t time = logdetail::timestamp();
    memcpy(at, &time, sizeof(time));
    logdetail::placeBuilt(at, size);
}

void logdetail::submitBuiltRecord(const unsigned char* record, size_t size)
{
    countLogCppCall();
    Writer& writer = *tWriter;
    unsigned char* last = lastRecord(writer);
    if (kLogRepeatCheck && repeatsLast(writer, last, record, size))
    {
        addRepeat(last, timestamp());
        return;
    }
    unsigned char* at = roomFor(size);
    if (at == nullptr)
    {
        writeSync(record);
        return;
    }
    placeRecord(at, record, size);
}

// Its caller wrote it at the writer's next, as LOG writes its own records
void logdetail::placeAtNext(unsigned char* at, size_t size)
{
    countLogCppCall();
    Writer& writer = *tWriter;
    unsigned char* last = lastRecord(writer);
    if (kLogRepeatCheck && repeatsLast(writer, last, at, size))
    {
        addRepeat(last, timestamp());
        return;
    }
    unsigned char* const end = at + ringSize(size);
    if (end > writer.safeEnd.load(std::memory_order_relaxed))
    {
        afterFastWrite(at, size);
        return;
    }
    writer.next = end;
    if constexpr (kLogRepeatCheck)
        writer.last.store(at, std::memory_order_relaxed);
    publish(writer, size);
}

// LLOG's record, built on its caller's stack, goes into the thread's queue as LOG's record would
static void queueLlogRecord(const unsigned char* record, size_t size)
{
    // No LOG claimed the start, or no logger thread is left and the thread's queue ended: no queued line to come after
    const StartStage stage = gStartStage.load(std::memory_order_acquire);
    if (stage == StartStage::None || (stage == StartStage::NoThread && tQueueEnded))
    {
        writeLlogSync(record, size);
        return;
    }
    writeSyncRepeats(true);
    logdetail::Writer& current = *logdetail::tWriter;
    unsigned char* last = logdetail::lastRecord(current);
    if (kLogRepeatCheck && repeatsLast(current, last, record, size))
    {
        logdetail::addRepeat(last, logdetail::timestamp());
        return;
    }
    unsigned char* at = roomFor(size);
    if (at == nullptr)
    {
        logdetail::writeSync(record);
        return;
    }
    placeRecord(at, record, size);
}

static void decodeRecord(std::byte*& data, quill::DynamicFormatArgStore& store, quill::detail::ThreadContext& context,
                         const quill::MacroMetadata*& metadata);

// Registered at DestructionManager level 10 before main, started by the first LOG
class AsyncLog
{
public:
    // From before main: a thread's LLOGs and renames keep their order with its queued LOGs, past the end for the LLOGs
    AsyncLog()
    {
        setLlogRedirect(queueLlogRecord, flushAsyncLog);
        setThreadNameListener(sendRenamedThreadName);
    }

    // On the LOG that claimed the start: only what the next LOGs need, and the thread, which does the rest
    FIRST_LOG_CODE void start();

    // The later LOGs write synchronously, and the logger's end removes the hooks the start installed
    static void failedStart(const std::system_error& error)
    {
        {
            QueuesLock lock;
            // Every queue made meanwhile is closed, so its thread's next LOG writes its queued lines itself
            for (ThreadQueue* thread = gThreadQueues; thread != nullptr; thread = thread->next)
            {
                thread->writer.limit.store(thread->writer.published->load(), std::memory_order_relaxed);
                thread->writer.safeEnd.store(nullptr, std::memory_order_relaxed);
                thread->writer.last.store(logdetail::kNoRecord, std::memory_order_release);
            }
            gStartStage.store(StartStage::NoThread, std::memory_order_release);
            gLoggerEnded.store(true, std::memory_order_release);
        }
        logSync(timeTicks(), std::string("the async logger did not start: ") + error.what());
    }

    // The logger thread: makes Quill's state and runs its backend here until the logger's end stops it
    void runLoggerThread()
    {
        tLoggerThread = true;
        // The claiming LOG first keeps this thread's std::thread, which the end joins
        while (gStartStage.load(std::memory_order_acquire) != StartStage::ThreadMade)
            std::this_thread::yield();
        globalState = std::make_unique<quill::GlobalState>(); // must exist before Quill starts
        quill::BackendOptions options;
        options.backend_worker_on_start = [this](quill::BackendOptions& started) { startOnLoggerThread(started); };
        options.check_backend_singleton_instance = false; // no second copy of Quill is looked for
        options.check_printable_char = {};                // a line keeps its tabs and newlines
        options.raw_rdtsc_timestamps = true; // the sink converts a record's counter value with the tsc clock
        // No wait for records a few us late, nor a warning line about them: each line carries its own time
        options.log_timestamp_ordering_grace_period = std::chrono::microseconds {0};
        // Its sleep while no queue holds a record; a flush, a crash, the end and prepareWrite wake it at once
        options.sleep_duration = std::chrono::milliseconds {10};
        options.error_notifier = reportQuillError;
        options.backend_worker_on_poll_begin = onLoggerPoll;
        options.compact_decoder = decodeRecord;
        options.compact_queue_end = endQueueReader;
        options.compact_metadata = &kLineMetadata;
        quill::Backend::run(options);
        stopReading();
    }

    // Quill's backend calls it on the logger thread before it runs
    void startOnLoggerThread(quill::BackendOptions& options)
    {
        std::shared_ptr<quill::Sink> sink = Frontend::create_or_get_sink<LogSink>("log");
        options.compact_logger =
            Frontend::create_or_get_logger("log", sink, quill::PatternFormatterOptions {"%(message)"});
        logTransition(LogTransition::AsyncRunning);
        startReading();
        gStartStage.store(StartStage::Running, std::memory_order_release);
    }

    AsyncLog(const AsyncLog&) = delete;
    AsyncLog& operator=(const AsyncLog&) = delete;

    ~AsyncLog()
    {
        logTransition(LogTransition::AsyncEnd);
        // A start in progress finishes first, with Quill's backend running for the end to stop; none begins after this
        StartStage stage = StartStage::None;
        if (!gStartStage.compare_exchange_strong(stage, StartStage::NoThread))
        {
            while (stage == StartStage::Claimed || stage == StartStage::ThreadMade)
            {
                std::this_thread::yield();
                stage = gStartStage.load(std::memory_order_acquire);
            }
        }
        detachThread();
        logTransition(LogTransition::AsyncDetached);
        std::string holding;
        {
            QueuesLock lock;
            closeQueues();
            holding = threadsHoldingQueues();
            setThreadNameListener(nullptr);
            // False when no LOG started the logger, and then nothing installed the crash hooks
            if (gLoggerStarted.exchange(false))
                unsetCrashHooks();
        }
        // Unlocked: a Windows thread ending meanwhile holds the loader lock, which the logger thread needs to end
        if (stage == StartStage::Running)
        {
            while (gQuillUsers.load() != 0)
                std::this_thread::yield();
            // Stops the logger thread once it wrote every queued line and the counts left
            globalState.reset();
            loggerThread.join();
        }
        logTransition(LogTransition::AsyncEnded);
        reportThreadsHoldingQueues(holding);
        flushSyncLog();
    }

    // The last record read, still in the queue, has its count written first: this record ends the run of its repeats
    void storeRecord(std::byte*& data, quill::DynamicFormatArgStore& store, quill::detail::ThreadContext& context,
                     const quill::MacroMetadata*& metadata)
    {
        const auto* record = reinterpret_cast<const unsigned char*>(data) - sizeof(uint64_t);
        QueueReader& reader = readerOf(context);
        startMessage(loggerThreadLine, &reader);
        const unsigned char* last = lastRead(context);
        const uint64_t repeats = last != nullptr ? logdetail::repeatCount(last) : 0;
        const bool counted = repeats > reader.writtenRepeats;
        uint64_t repeatedAt = 0;
        if (counted)
        {
            formatRepeatCount(loggerThreadText, repeats - reader.writtenRepeats, last);
            loggerThreadLine += loggerThreadText;
            repeatedAt = logdetail::repeatTime(last);
        }
        endCountLine(loggerThreadLine, counted, repeatedAt);
        uint64_t tag;
        memcpy(&tag, record + sizeof(uint64_t), sizeof(tag));
        if (&siteOf(tag) == &kThreadNameSite)
            metadata = &kThreadNameMetadata;
        else if (&siteOf(tag) == &kThreadEndSite)
            metadata = &kThreadEndMetadata;
        data = reinterpret_cast<std::byte*>(const_cast<unsigned char*>(formatRecord(record, loggerThreadText)));
        loggerThreadLine += loggerThreadText;
        // Quill keeps this record as the last one read once the call returns
        reader.writtenRepeats = 0;
        reader.pendingSince = 0;
        store.push_back(fmtquill::string_view {loggerThreadLine.data(), loggerThreadLine.size()});
    }

private:
    std::thread loggerThread;                       // made by the LOG that claimed the start
    std::unique_ptr<quill::GlobalState> globalState; // made by the logger thread
    // The logger thread's buffers; the destructor stops that thread before members go
    std::string loggerThreadLine;
    std::string loggerThreadText;
};

FIRST_LOG_CODE void AsyncLog::start()
{
    logTransition(LogTransition::AsyncStart);
    gLoggerStarted.store(true, std::memory_order_release);
    logTransition(LogTransition::AsyncPublished);
    setCrashHooks();
    // Tried again 5 times, after 10 ms and twice as long each time: a thread fails to start mostly for want of memory
    constexpr int kRetries = 5;
    auto wait = std::chrono::milliseconds(10);
    for (int retry = 0;; ++retry)
    {
        try
        {
            loggerThread = std::thread(&AsyncLog::runLoggerThread, this);
            break;
        }
        catch (const std::system_error& error)
        {
            if (retry == kRetries)
                return failedStart(error);
            std::this_thread::sleep_for(wait);
            wait *= 2;
        }
    }
    gStartStage.store(StartStage::ThreadMade, std::memory_order_release);
}

FIRST_LOG_CODE static AsyncLog* registeredAsyncLog()
{
    static AsyncLog* const asyncLog = DestructionManager::make_shared<AsyncLog>(10).get();
    return asyncLog;
}

// Quill's logger thread calls it for each record of a thread's queue
static void decodeRecord(std::byte*& data, quill::DynamicFormatArgStore& store, quill::detail::ThreadContext& context,
                         const quill::MacroMetadata*& metadata)
{
    registeredAsyncLog()->storeRecord(data, store, context, metadata);
}

// Even if nothing logs until teardown, a LOG from a dtor below level 10 must find the logger ended
[[maybe_unused]] static const bool gAsyncLogRegistered = (registeredAsyncLog(), true);

// One LOG claims the start; the others go on at once to their own queue, which the logger thread reads once it runs
FIRST_LOG_CODE static NOINLINE void startAsyncLog()
{
    StartStage none = StartStage::None;
    if (gStartStage.compare_exchange_strong(none, StartStage::Claimed))
        registeredAsyncLog()->start();
}

// Locked, so the logger cannot end between the check and the write
FIRST_LOG_CODE static std::byte* prepareWrite(size_t size)
{
    QueuesLock lock;
    if (gLoggerEnded.load(std::memory_order_relaxed))
    {
        // Until the logger thread stopped the queue is its to read: the line then waits for the stop in writeSync
        if (noLoggerThread())
            endQueue();
        return nullptr;
    }
    quill::detail::ThreadContext* context = quill::detail::FrontendThreadState::thread_context;
    const bool firstRecord = context == nullptr;
    if (firstRecord)
        context = attachThread();
    auto& queue = context->get_spsc_queue<QueueOptions::queue_type>();
    handOver(queue);
    const size_t capacity = queue.producer_capacity();
    std::byte* at = queue.prepare_write(size);
    takeOver(queue);
    // The logger thread may sleep: a thread's new queue, a queue that grew and one that has no room wake it
    const bool behind = firstRecord || at == nullptr || queue.producer_capacity() != capacity;
    if (behind && gLoggerReading.load(std::memory_order_relaxed))
        quill::Backend::notify();
    return at;
}


void setLogQueueCapacity(size_t initial, size_t max)
{
    gQueueCapacity = initial;
    gQueueMaxCapacity = max;
    logdetail::gLongRecordMin = std::min(logdetail::kLongRecordMin, max / 2);
}

// False when no logger thread reads the queues: the caller then writes its own thread's queued lines
static bool flushThroughLoggerThread()
{
    const bool reading = waitForFirstRead();
    const QuillUse use;
    if (!use || !reading)
        return false;
    waitForQueuedLines();
    waitForPendingCounts();
    return true;
}

void flushAsyncLog()
{
    if (logdetail::syncLinesDropped())
        return;
    writeSyncRepeats(false);
    // Outside a QuillUse: the wait for the logger thread's stop would hold up the end, which waits for every use
    if (!flushThroughLoggerThread())
        writeQueuedLinesFirst();
    flushSyncLog();
}

void flushAsyncLogForCrash()
{
    writeSyncRepeatsForCrash();
    if (const QuillUse use; use && waitForLoggerThread())
    {
        waitWhileLinesWritten();
        waitForPendingCounts();
        // A thread logging a different line meanwhile has its count written with that line, past the first wait
        waitWhileLinesWritten();
    }
    flushSyncLog();
}

FIRST_LOG_CODE unsigned char* logdetail::reserve(size_t size)
{
    // The queue keeps the last record read, so a record more than half its maximum may never find room
    if (tQueueEnded || gLoggerEnded.load() || size > gQueueMaxCapacity / 2 || processExiting() || exitingWithoutQueue())
        return nullptr;
    if (!gLoggerStarted.load(std::memory_order_acquire))
        startAsyncLog();
    if (quill::detail::FrontendThreadState::released)
        return nullptr;
    if (quill::detail::FrontendThreadState::thread_context == nullptr)
        makeThreadContext();
    std::byte* at = prepareWrite(size);
    while (at == nullptr && !tQueueEnded && !gLoggerEnded.load(std::memory_order_acquire))
    {
        // Until the logger thread reads, which the loader lock this thread may hold can delay, nothing else empties it
        if (!gLoggerReading.load(std::memory_order_acquire))
            static_cast<void>(writeOwnQueuedLines());
        else
            std::this_thread::yield();
        at = prepareWrite(size);
    }
    return reinterpret_cast<unsigned char*>(at);
}

FIRST_LOG_CODE void logdetail::submitRecord(const unsigned char* record, size_t size)
{
    countLogCppCall();
    alignas(uint64_t) unsigned char copy[kStackRecordMax];
    if (record == tSlowRecord)
    {
        memcpy(copy, record, size);
        record = copy;
    }
    unsigned char* at = roomFor(size);
    if (at == nullptr)
    {
        writeSync(record);
        return;
    }
    placeRecord(at, record, size);
}

FIRST_LOG_CODE unsigned char* logdetail::reserveRecord(size_t size)
{
    countLogCppCall();
    return roomFor(size);
}

// Pages of the system's, not the heap's: the ring is kept until the process exits, which a heap check reports as a leak
static unsigned char* mapPages(size_t size)
{
#ifdef _WIN32
    void* pages = VirtualAlloc(nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (pages == nullptr)
        throw std::bad_alloc();
#else
    void* pages = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (pages == MAP_FAILED)
        throw std::bad_alloc();
#endif
    return static_cast<unsigned char*>(pages);
}

static LongBlock* longBlockAt(size_t position)
{
    unsigned char* storage = gLongRing.storage.load(std::memory_order_relaxed);
    return reinterpret_cast<LongBlock*>(storage + (position & (kLongRingSize - 1)));
}

// Under the ring's lock: `need` bytes once the blocks given back in a row from the oldest are taken off, or null
static unsigned char* takeLongBlock(size_t need)
{
    if (gLongRing.storage.load(std::memory_order_relaxed) == nullptr)
        gLongRing.storage.store(mapPages(kLongRingSize), std::memory_order_release);
    while (gLongRing.read != gLongRing.write && longBlockAt(gLongRing.read)->written.load(std::memory_order_acquire))
        gLongRing.read += longBlockAt(gLongRing.read)->size;
    // An empty ring takes its next block at its start, so that a block as large as the ring fits
    if (gLongRing.read == gLongRing.write)
        gLongRing.read = gLongRing.write = (gLongRing.write + kLongRingSize - 1) & ~(kLongRingSize - 1);
    // A block does not wrap: the room left before the ring's end becomes a block given back at once
    const size_t toEnd = kLongRingSize - (gLongRing.write & (kLongRingSize - 1));
    const size_t skip = need > toEnd ? toEnd : 0;
    if (gLongRing.write + skip + need - gLongRing.read > kLongRingSize)
        return nullptr;
    if (skip != 0)
    {
        new (longBlockAt(gLongRing.write)) LongBlock {skip, true};
        gLongRing.write += skip;
    }
    auto* block = new (longBlockAt(gLongRing.write)) LongBlock {need, false};
    gLongRing.write += need;
    return reinterpret_cast<unsigned char*>(block) + kLongBlockHeader;
}

// Only the logger thread gives long records' room back while it reads, so only then is room waited for
static bool mayWaitForLongRoom()
{
    return !tLoggerThread && gLoggerReading.load(std::memory_order_acquire);
}

// A block in the ring, or null for a record that cannot wait; waiting LOGs take room in turn: none passes a large one
static unsigned char* takeLongRoom(size_t need)
{
    LongRingLock lock;
    if (gLongRing.serving == gLongRing.nextTicket)
    {
        if (unsigned char* record = takeLongBlock(need))
            return record;
    }
    if (!mayWaitForLongRoom())
        return nullptr;
    const size_t ticket = gLongRing.nextTicket++;
    while (true)
    {
        if (ticket == gLongRing.serving)
        {
            // At the logger's end nothing gives room back any more: the record then goes on the heap
            unsigned char* record = takeLongBlock(need);
            if (record != nullptr || !mayWaitForLongRoom())
            {
                ++gLongRing.serving;
                return record;
            }
        }
        lock.pause();
    }
}

unsigned char* logdetail::allocateLongRecord(size_t size)
{
    countLogCppCall();
    const size_t need = (kLongBlockHeader + size + kLongBlockHeader - 1) & ~(kLongBlockHeader - 1);
    if (need <= kLongRingSize)
    {
        if (unsigned char* record = takeLongRoom(need))
            return record;
    }
    // On the heap: one larger than the ring once no other is left, and one whose room in the ring cannot be waited for
    size_t used = gHeapRecordBytes.load(std::memory_order_relaxed);
    while (true)
    {
        if (used == 0 || !mayWaitForLongRoom())
        {
            if (gHeapRecordBytes.compare_exchange_weak(used, used + size, std::memory_order_relaxed))
                return new unsigned char[size];
        }
        else
        {
            std::this_thread::yield();
            used = gHeapRecordBytes.load(std::memory_order_relaxed);
        }
    }
}

FIRST_LOG_CODE void logdetail::afterFastWrite(unsigned char* at, size_t size)
{
    Writer& writer = *tWriter;
    // No ring or no room, or the logger's end cleared safeEnd: as a record that missed the ring
    if (at == tSlowRecord || writer.safeEnd.load(std::memory_order_relaxed) == nullptr)
    {
        submitRecord(at, size);
        return;
    }
    // In the ring, which had room for it: only the room kept after it is short, or the ring wraps
    if constexpr (kLogRepeatCheck)
        writer.last.store(at, std::memory_order_relaxed);
    publish(writer, size);
    refreshFastRoom();
}

void logdetail::refreshFastRoom()
{
    if (tWriter == &kNoWriter)
        return;
    // Cleared first: next is where the record just written starts, and ExitProcess may have left gQueuesLock taken
    tWriter->next = nullptr;
    tWriter->safeEnd.store(nullptr, std::memory_order_relaxed);
    if (processExiting() || exitingWithoutQueue())
        return;
    QueuesLock lock;
    setFastRoom(*tWriter);
    // Room at once for the next record of numbers, so that the LOGs after this one do not come here one by one
    if (tWriter->next == nullptr && !gLoggerEnded.load(std::memory_order_relaxed))
        static_cast<void>(prepareWrite(kFastRecordMax));
}

void logdetail::writeSync(const unsigned char* record)
{
    if (syncLinesDropped())
        return;
    const long long logTime = timeTicks(); // not the end of the wait below
    writeSyncRepeats(true);
    // The thread's next record comes after this line, so it is no repeat of a record queued before it
    if (tWriter->last.load(std::memory_order_relaxed) != kNoRecord)
        tWriter->last.store(kNoRecord, std::memory_order_relaxed);
    writeQueuedLinesFirst();
    uint64_t tag;
    memcpy(&tag, record + sizeof(uint64_t), sizeof(tag));
    std::string text;
    siteOf(tag).format(record + kRecordHeader, text);
    logSync(logTime, text);
}

void logdetail::submitText(std::string_view text)
{
    recordFields<false>(kTextSite, text);
}

void logdetail::flushLog()
{
    countLogCppCall();
    flushAsyncLog();
}

#ifdef _WIN32
// In the TLS directory's callbacks, which nothing references, so the linker is told to keep it
#ifdef _MSC_VER
#ifdef _M_IX86
#pragma comment(linker, "/INCLUDE:__tls_used")
#pragma comment(linker, "/INCLUDE:_gLogThreadExitCallback")
#else
#pragma comment(linker, "/INCLUDE:_tls_used")
#pragma comment(linker, "/INCLUDE:gLogThreadExitCallback")
#endif
#pragma const_seg(".CRT$XLB")
extern "C" const PIMAGE_TLS_CALLBACK gLogThreadExitCallback = markThreadExiting;
#pragma const_seg()
#else
extern "C" const PIMAGE_TLS_CALLBACK gLogThreadExitCallback __attribute__((section(".CRT$XLB"), used)) =
    markThreadExiting;
#endif
#endif
