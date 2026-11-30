// The sink takes thread names from bte's own name records, so Quill doesn't read them on each thread's first log
#define QUILL_NO_THREAD_NAME_SUPPORT
#include "AsyncLog.h"
#include "SyncLog.h"
#include "DestructionManager.h"
#include "sysutil.h"
#include "quill/Backend.h"
#include "quill/backend/BackendWorkerLock.h"
#include "quill/Frontend.h"
#include "quill/GlobalState.h"
#include "quill/sinks/Sink.h"
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <charconv>
#include <chrono>
#include <exception>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>
#ifdef _WIN32
#include <windows.h>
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
using Producer = quill::detail::QueueProducer<size_t>;

static constexpr bool quillRoundsAsRingSize()
{
    for (size_t size = 0; size <= 4 * logdetail::kRecordAlign; ++size)
    {
        if (quill::detail::align_queue_record_size(size) != logdetail::ringSize(size))
            return false;
    }
    return true;
}
static_assert(quillRoundsAsRingSize(), "Quill rounds a record's room differently: set logdetail::kRecordAlign to match");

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
    return siteOf(tag).format(record + logdetail::kRecordHeader, out);
}

// "repeated N times: " and the repeated record's line; one repeat is the line itself again
static void formatRepeatCount(std::string& out, uint64_t count, const unsigned char* record)
{
    formatRecord(record, out);
    if (count > 1)
        out.insert(0, "repeated " + std::to_string(count) + " times: ");
}

// The name and end records of a thread's queue, as text records
static constexpr logdetail::Site kThreadNameSite {&logdetail::formatText, "thread name"};
static constexpr logdetail::Site kThreadEndSite {&logdetail::formatText, "thread end"};

// Quill and bte's tsc clock read the same counter here, so the sink converts Quill's raw value with bte's code
#if (defined(_WIN32) || defined(__CYGWIN__) || defined(__linux__)) \
    && (defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__))
static constexpr bool kRawTimestamps = true;
#else
static constexpr bool kRawTimestamps = false;
#endif

static double epochSeconds(uint64_t timestamp)
{
    if constexpr (kRawTimestamps)
        return tsc::ticksToTime(tsc::rawToTicks(static_cast<long long>(timestamp)));
    else
        return static_cast<double>(timestamp) / 1e9;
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

// A decoded record's message: the length of the count line it writes first, that line, then the record's own text
static void startMessage(std::string& message)
{
    message.assign(sizeof(uint32_t), '\0');
}

static void endCountLine(std::string& message)
{
    const auto size = static_cast<uint32_t>(message.size() - sizeof(uint32_t));
    memcpy(message.data(), &size, sizeof(size));
}

// Writes lines to the log file, stdout and the debugger
class LogSink : public quill::Sink
{
public:
    void write_log(const quill::LogRecord& record) override
    {
        const quill::MacroMetadata* metadata = record.log_metadata;
        uint32_t countSize;
        memcpy(&countSize, record.log_message.data(), sizeof(countSize));
        const std::string_view countLine = record.log_message.substr(sizeof(countSize), countSize);
        const std::string_view message = record.log_message.substr(sizeof(countSize) + countSize);
        const uint32_t id = threadIdOf(record.thread_id);
        const double time = epochSeconds(record.log_timestamp);
        if (!countLine.empty())
            writeLine(countLine, time, id);
        if (metadata == &kThreadNameMetadata)
        {
            threadNames[id] = message;
            return;
        }
        if (metadata == &kThreadEndMetadata)
        {
            threadNames.erase(id);
            return;
        }
        writeLine(message, time, id);
    }

    void flush_sink(quill::SinkFlushReason reason) override
    {
        if (reason == quill::SinkFlushReason::Periodic)
            flushSyncLogIfWritten();
        else
            flushSyncLog();
    }

    // The thread's name for its lines written so far
    std::string_view threadName(uint32_t id) const
    {
        const auto name = threadNames.find(id);
        return name != threadNames.end() ? std::string_view(name->second) : "";
    }

private:
    void writeLine(std::string_view text, double time, uint32_t id)
    {
        line.resize(kLogPrefixSize);
        line.append(text);
        line += '\n';
        writeLogLine(line, time, id, threadName(id), false);
        gLinesWritten.fetch_add(1, std::memory_order_relaxed);
    }

    std::string line;
    std::unordered_map<uint32_t, std::string> threadNames; // from each thread's queue, ahead of its lines
};

// Set and used only by the logger thread
static constinit LogSink* gSink = nullptr;

static constinit std::atomic<bool> gLoggerStarted {false};

// The logger thread's start: claimed by one first LOG, which makes the thread, and the thread runs Quill's backend
enum class StartStage
{
    None,
    Claimed,    // the claiming LOG makes the thread
    ThreadMade, // the logger thread makes Quill's state and backend
    Running,    // Quill's backend runs on the logger thread until the end stops it
    NotStarted, // the thread failed to start, or the logger ended before any LOG
};
static constinit std::atomic<StartStage> gStartStage {StartStage::None};
static constinit std::atomic<bool> gLoggerEnded {false};
static constinit std::atomic<int> gQuillUsers {0};

// No logger thread reads the queues: each thread writes the lines it queued itself
static bool noLoggerThread()
{
    return gStartStage.load(std::memory_order_acquire) == StartStage::NotStarted;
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
// A thread writes its own queue until the logger thread first reads: Windows' loader lock can delay that thread's start
static constinit std::atomic<bool> gLoggerReading {false};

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

static Producer& producerOf(quill::detail::ThreadContext* context)
{
    return context->get_spsc_queue<QueueOptions::queue_type>().producer();
}

// The thread's last record ends where its next one starts (one as big as the ring wraps to 0)
static size_t recordSize(const logdetail::Writer& writer, const unsigned char* record)
{
    const size_t size = ((writer.position & writer.mask) - static_cast<size_t>(record - writer.storage)) & writer.mask;
    return size != 0 ? size : writer.mask + 1;
}

// Quill's producer state is used only between handOver and takeOver: to find room in a new node, or for a pooled context
static void handOver(Producer& producer)
{
    producer.writer_pos = logdetail::tWriter->position;
}

static void takeOver(Producer& producer)
{
    logdetail::Writer& writer = *logdetail::tWriter;
    writer.storage = reinterpret_cast<unsigned char*>(producer.storage);
    writer.mask = producer.mask;
    writer.position = producer.writer_pos;
    writer.limit.store(producer.reader_pos_cache_plus_capacity, std::memory_order_relaxed);
    writer.published = &producer.atomic_writer_pos;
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
        handOver(queue.producer());
        at = reinterpret_cast<unsigned char*>(queue.prepare_write(size));
        takeOver(queue.producer());
    }
    if (at == nullptr)
        return false;
    logdetail::writeRecord(at, logdetail::timestamp(), logdetail::recordTag(site), text);
    writer.last.store(at, std::memory_order_relaxed);
    logdetail::publish(writer, size);
    return true;
}

// Under gQueuesLock, for the logger's end: from here on only the calling thread logs, synchronously
static void closeQueues()
{
    // Each thread's next LOG, a repeat too, does nothing; the logger thread writes the counts left as it stops
    for (ThreadQueue* thread = gThreadQueues; thread != nullptr; thread = thread->next)
    {
        // The room first: a LOG finding no last record to repeat finds no room either
        thread->writer.limit.store(thread->writer.published->load(), std::memory_order_relaxed);
        thread->writer.last.store(logdetail::kNoRecord, std::memory_order_release);
    }
    // After the queues are closed: a thread whose synchronous line is dropped from here on can queue no later line
    stopSyncLog();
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
    writeLogLine(line, ticksToTime(timeTicks()), logThreadId(), name, false);
}

// The record's own time: where its counter is not bte's clock, now less the record's age at Quill's rate
static double recordTime(const unsigned char* record)
{
    uint64_t recorded;
    memcpy(&recorded, record, sizeof(recorded));
    if constexpr (kRawTimestamps)
        return epochSeconds(recorded);
    else
    {
        // The rate first: Quill measures it at its first use, which takes 30 to 150 ms on an Intel Mac
        const double nsPerTick = quill::detail::RdtscClock::RdtscTicks::instance().ns_per_tick();
        const auto age = static_cast<int64_t>(logdetail::timestamp() - recorded);
        return ticksToTime(timeTicks()) - static_cast<double>(age) * nsPerTick / 1e9;
    }
}

static void writeUnreadLine(std::string_view text, double time, std::string_view name)
{
    std::string line(kLogPrefixSize, ' ');
    line += text;
    line += '\n';
    writeLogLine(line, time, logThreadId(), name, false);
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
    // A record's count is written with the next record's time, but formatted before the next read, which may free it
    std::string repeats;
    for (auto read = queue.prepare_read(); read.read_pos != nullptr; read = queue.prepare_read())
    {
        const auto* record = reinterpret_cast<const unsigned char*>(read.read_pos);
        const double time = recordTime(record);
        if (!repeats.empty())
            writeUnreadLine(repeats, time, name);
        repeats.clear();
        uint64_t tag;
        memcpy(&tag, record + sizeof(uint64_t), sizeof(tag));
        queue.finish_read(static_cast<size_t>(formatRecord(record, text) - record));
        if (&siteOf(tag) == &kThreadNameSite)
            name = text;
        else if (&siteOf(tag) != &kThreadEndSite)
            writeUnreadLine(text, time, name);
        if (const uint64_t count = logdetail::repeatCount(record); count != 0)
            formatRepeatCount(repeats, count, record);
    }
    if (!repeats.empty())
        writeUnreadLine(repeats, ticksToTime(timeTicks()), name);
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
        handOver(producerOf(context));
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

static void detachThread()
{
    // ExitProcess ended the other threads, maybe one holding gQueuesLock, and nothing reads the queues any more
    if (tQueueEnded || processExiting())
        return;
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
    ThreadQueue* thread = new ThreadQueue {{}, gThreadQueues, logThreadId(), {}};
    gThreadQueues = thread;
    tThreadQueue = thread;
    logdetail::tWriter = &thread->writer;
    readThreadName(thread->threadName);
    takeOver(producerOf(context));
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
static void sendRenamedThreadName(const char* name)
{
    if (quill::detail::FrontendThreadState::thread_context == nullptr || tQueueEnded)
        return;
    while (true)
    {
        {
            QueuesLock lock;
            if (gLoggerEnded.load(std::memory_order_relaxed) || tQueueEnded)
                return;
            if (queueThreadRecord(kThreadNameSite, name))
            {
                snprintf(tThreadQueue->threadName, sizeof(tThreadQueue->threadName), "%s", name);
                return;
            }
        }
        // A full queue waits for the logger thread, whose first read waits for this lock
        std::this_thread::yield();
    }
}

static void reportQuillError(const std::string& message)
{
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
// - A LOG equal to its thread's last record adds one to the count in that record's header, in the queue, and writes
//   nothing else (LogRecord.h, recordFields). Only the thread writes its count, with a plain load and store; the
//   logger thread only reads it.
// - The count can grow after the logger thread has read the record and written its line. So Quill keeps the last
//   record it read from each queue until it reads the next one (keep_last_record), also across a new node of the
//   queue: the thread never writes over a record whose count it may still add to.
// - The logger thread writes the count in three places: before the thread's next line, as it decodes the next record
//   (storeRecord); by itself, once the repeats stop for the quiet delay or every maximum delay (writeIdleRepeats); and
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

// The logger thread's state for one queue: how much of the count of its last record read is written
struct QueueReader
{
    quill::detail::ThreadContext* context;
    QueueReader* next;
    uint32_t threadId;
    uint64_t writtenRepeats;
    uint64_t seenRepeats;   // the count as the idle check last saw it
    long long pendingSince; // when the idle check first saw a count to write, in timeTicks (0: none)
    long long changedAt;    // when the idle check last saw the count change, in timeTicks
};

static constinit QueueReader* gQueueReaders = nullptr; // the logger thread's

// A record read before, by the thread itself or for a thread that had this context before, had its count written
static QueueReader& readerOf(quill::detail::ThreadContext& context)
{
    void*& state = context.compact_queue_state();
    if (state == nullptr)
    {
        const uint64_t written = repeatsOfLastRead(context);
        gQueueReaders = new QueueReader {&context, gQueueReaders, threadIdOf(context.thread_id()), written, 0, 0, 0};
        state = gQueueReaders;
    }
    return *static_cast<QueueReader*>(state);
}

static constexpr long long kRepeatCheckMs = 100;

// The count the logger thread writes itself, once the line it repeats is written; the thread may repeat it further
static void writeRepeats(QueueReader& reader, uint64_t repeats, long long now)
{
    const uint64_t count = repeats - reader.writtenRepeats;
    std::string line(kLogPrefixSize, ' ');
    std::string text;
    formatRepeatCount(text, count, lastRead(*reader.context));
    line += text;
    // A count written more than two checks past its quiet delay says how long ago its last repeat was; a line does not
    const bool late =
        reader.changedAt != 0 && ticksToMs(now - reader.changedAt) > repeatCountQuietMs() + 2 * kRepeatCheckMs;
    if (count > 1 && late)
        fmtStrAppend(line, " (the last %.3f s earlier)", ticksToTime(now - reader.changedAt));
    line += '\n';
    reader.writtenRepeats = repeats;
    reader.pendingSince = 0;
    writeLogLine(line, ticksToTime(now), reader.threadId, gSink->threadName(reader.threadId), true);
}

// Quill calls it as it removes the context, or stops, with every line of the queue written
static void endQueueReader(quill::detail::ThreadContext& context)
{
    auto* reader = static_cast<QueueReader*>(context.compact_queue_state());
    if (const uint64_t repeats = repeatsOfLastRead(context); repeats > reader->writtenRepeats)
        writeRepeats(*reader, repeats, timeTicks());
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

// Repeats carry no timestamp, so the logger thread times a count itself and writes it after the quiet or maximum delay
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
        const bool changed = reader->pendingSince == 0 || repeats != reader->seenRepeats;
        if (reader->pendingSince == 0)
            reader->pendingSince = now;
        if (changed)
        {
            reader->seenRepeats = repeats;
            reader->changedAt = now;
        }
        // The repeated line itself goes out first: its record left the queue and its event the transit buffer
        quill::detail::ThreadContext* context = reader->context;
        const bool lineWritten =
            context->get_spsc_queue<QueueOptions::queue_type>().empty() && !context->has_transit_events();
        const bool quiet = ticksToMs(now - reader->changedAt) >= repeatCountQuietMs();
        const bool overdue = ticksToMs(now - reader->pendingSince) >= repeatCountMaxMs();
        if (lineWritten && (quiet || overdue || forced))
            writeRepeats(*reader, repeats, now);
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

// False after a second without the first read, as when this thread's exit destructors hold Windows' loader lock
static bool waitForFirstRead()
{
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (!gLoggerReading.load(std::memory_order_acquire))
    {
        if (noLoggerThread() || std::chrono::steady_clock::now() >= until)
            return false;
        std::this_thread::yield();
    }
    return true;
}

// The logger thread writes every pending count once its line is written, as its idle check does; a second at most
static void waitForPendingCounts()
{
    if (quill::Backend::get_thread_id() == logThreadId())
        return;
    const uint64_t wanted = gCountsWanted.fetch_add(1, std::memory_order_acq_rel) + 1;
    quill::Backend::notify();
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (gCountsWritten.load(std::memory_order_acquire) < wanted && std::chrono::steady_clock::now() < until)
        std::this_thread::yield();
}

// Quill's backend serves no request until the logger thread runs it, which a crash right after the first LOG waits for
static void waitForLoggerThread()
{
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(crashWaitMs());
    StartStage stage = gStartStage.load(std::memory_order_acquire);
    while ((stage == StartStage::Claimed || stage == StartStage::ThreadMade) && std::chrono::steady_clock::now() < until)
    {
        std::this_thread::yield();
        stage = gStartStage.load(std::memory_order_acquire);
    }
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
    // Past the logger's end the logger thread may read the queues unlocked, and this thread's line is dropped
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
    if (!gLoggerReading.load(std::memory_order_acquire) && writeOwnQueuedLines())
        return;
    if (const QuillUse use; use && quill::Backend::get_thread_id() != logThreadId())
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

// Timed again as it is placed: Quill orders the queues' records by time, and making a queue takes up to 200 us
FIRST_LOG_CODE static void placeRecord(unsigned char* at, const unsigned char* record, size_t size)
{
    logdetail::Writer& writer = *logdetail::tWriter;
    memcpy(at, record, size);
    const uint64_t time = logdetail::timestamp();
    memcpy(at, &time, sizeof(time));
    writer.last.store(at, std::memory_order_relaxed);
    logdetail::publish(writer, size);
}

// LLOG's record, built on its caller's stack, goes into the thread's queue as LOG's record would
static void queueLlogRecord(const unsigned char* record, size_t size)
{
    // No LOG claimed the start, so the thread has no queue, and LLOG never starts the logger
    if (gStartStage.load(std::memory_order_acquire) == StartStage::None)
    {
        writeLlogSync(record, size);
        return;
    }
    writeSyncRepeats(true);
    logdetail::Writer& current = *logdetail::tWriter;
    unsigned char* last = logdetail::lastRecord(current);
    if (kLogRepeatCheck && repeatsLast(current, last, record, size))
    {
        logdetail::addRepeat(last);
        return;
    }
    unsigned char* at = logdetail::fits(current, size) ? current.storage + (current.position & current.mask)
                                                        : logdetail::reserve(size);
    if (at == nullptr)
    {
        logdetail::writeSync(record);
        return;
    }
    // reserve gives a thread's first record its queue, and with it its own Writer
    placeRecord(at, record, size);
}

static void decodeRecord(std::byte*& data, quill::DynamicFormatArgStore& store, quill::detail::ThreadContext& context,
                         const quill::MacroMetadata*& metadata);

// Registered at DestructionManager level 10 before main, started by the first LOG
class AsyncLog
{
public:
    // From before main: a thread that queued LOGs while the logger starts queues its LLOGs and renames too, in order
    AsyncLog()
    {
        setLlogRedirect(queueLlogRecord, flushAsyncLog);
        setThreadNameListener(sendRenamedThreadName);
    }

    // On the LOG that claimed the start: only what the next LOGs need, and the thread, which does the rest
    FIRST_LOG_CODE void start()
    {
#ifdef __MINGW32__
        // MinGW's first float format calls atexit, which on the logger thread waits for a running exit()'s lock
        static_cast<void>(fmtStr("%f", 0.0));
#endif
        logTransition(LogTransition::AsyncStart);
        gLoggerStarted.store(true, std::memory_order_release);
        logTransition(LogTransition::AsyncPublished);
        setCrashHooks();
        // Tried for a second: a thread fails to start mostly for want of memory, which comes back
        constexpr int kAttempts = 100;
        for (int attempt = 1;; ++attempt)
        {
            try
            {
                loggerThread = std::thread(&AsyncLog::runLoggerThread, this);
                break;
            }
            catch (const std::system_error& error)
            {
                if (attempt == kAttempts)
                    return failedStart(error);
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        }
        gStartStage.store(StartStage::ThreadMade, std::memory_order_release);
    }

    // The later LOGs write synchronously, and the logger's end removes the hooks the start installed
    static void failedStart(const std::system_error& error)
    {
        {
            QueuesLock lock;
            // Every queue made meanwhile is closed, so its thread's next LOG writes its queued lines itself
            for (ThreadQueue* thread = gThreadQueues; thread != nullptr; thread = thread->next)
            {
                thread->writer.limit.store(thread->writer.published->load(), std::memory_order_relaxed);
                thread->writer.last.store(logdetail::kNoRecord, std::memory_order_release);
            }
            gStartStage.store(StartStage::NotStarted, std::memory_order_release);
            gLoggerEnded.store(true, std::memory_order_release);
        }
        logSync(timeTicks(), std::string("the async logger did not start: ") + error.what());
    }

    // The logger thread: makes Quill's state and runs its backend here until the logger's end stops it
    void runLoggerThread()
    {
        // The claiming LOG first keeps this thread's std::thread, which the end joins
        while (gStartStage.load(std::memory_order_acquire) != StartStage::ThreadMade)
            std::this_thread::yield();
        globalState = std::make_unique<quill::GlobalState>(); // must exist before Quill starts
        quill::BackendOptions options;
        options.backend_worker_on_start = [this](quill::BackendOptions& started) { startOnLoggerThread(started); };
        options.check_backend_singleton_instance = false; // checked by startOnLoggerThread
        options.check_printable_char = {};                // a line keeps its tabs and newlines
        options.raw_rdtsc_timestamps = kRawTimestamps;
        // No wait for records a few us late, nor a warning line about them: each line carries its own time
        options.log_timestamp_ordering_grace_period = std::chrono::microseconds {0};
        options.error_notifier = reportQuillError;
        options.backend_worker_on_poll_begin = onLoggerPoll;
        options.compact_decoder = decodeRecord;
        options.compact_queue_end = endQueueReader;
        options.compact_metadata = &kLineMetadata;
        quill::Backend::run(options);
    }

    // Quill's backend calls it on the logger thread before it runs
    void startOnLoggerThread(quill::BackendOptions& options)
    {
        // Quill's check that no other copy of it runs a logger thread in the process; a second one is only reported
        try
        {
            backendLock = std::make_unique<quill::detail::BackendWorkerLock>(
                std::to_string(quill::detail::get_process_id()));
        }
        catch (const quill::QuillError& error)
        {
            reportQuillError(error.what());
        }
        std::shared_ptr<quill::Sink> sink = Frontend::create_or_get_sink<LogSink>("log");
        gSink = static_cast<LogSink*>(sink.get());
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
        if (!gStartStage.compare_exchange_strong(stage, StartStage::NotStarted))
        {
            // ExitProcess may have ended the thread that started it, or the logger thread
            while ((stage == StartStage::Claimed || stage == StartStage::ThreadMade) && !processExiting())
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
            setLlogRedirect(nullptr, nullptr);
            setThreadNameListener(nullptr);
            // False after a failed start, which installed no crash hooks
            if (gLoggerStarted.exchange(false))
                unsetCrashHooks();
        }
        // Unlocked: a Windows thread ending meanwhile holds the loader lock, which the logger thread needs to end
        if (stage == StartStage::Running && !processExiting())
        {
            while (gQuillUsers.load() != 0)
                std::this_thread::yield();
            // Stops the logger thread once it wrote every queued line and the counts left
            globalState.reset();
            loggerThread.join();
        }
        else if (loggerThread.joinable())
            loggerThread.detach(); // ExitProcess ended it where it stood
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
        startMessage(loggerThreadLine);
        if (const uint64_t repeats = repeatsOfLastRead(context); repeats > reader.writtenRepeats)
        {
            formatRepeatCount(loggerThreadText, repeats - reader.writtenRepeats, lastRead(context));
            loggerThreadLine += loggerThreadText;
        }
        endCountLine(loggerThreadLine);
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
        reader.changedAt = 0;
        store.push_back(fmtquill::string_view {loggerThreadLine.data(), loggerThreadLine.size()});
    }

private:
    std::thread loggerThread;                       // made by the LOG that claimed the start
    std::unique_ptr<quill::GlobalState> globalState; // made by the logger thread
    std::unique_ptr<quill::detail::BackendWorkerLock> backendLock; // the logger thread's, held until it stopped
    // The logger thread's buffers; the destructor stops that thread before members go
    std::string loggerThreadLine;
    std::string loggerThreadText;
};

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
        endQueue();
        return nullptr;
    }
    quill::detail::ThreadContext* context = quill::detail::FrontendThreadState::thread_context;
    if (context == nullptr)
        context = attachThread();
    auto& queue = context->get_spsc_queue<QueueOptions::queue_type>();
    handOver(queue.producer());
    std::byte* at = queue.prepare_write(size);
    takeOver(queue.producer());
    return at;
}


void setLogQueueCapacity(size_t initial, size_t max)
{
    gQueueCapacity = initial;
    gQueueMaxCapacity = max;
}

void flushAsyncLog()
{
    if (syncLogStopped() || processExiting())
        return;
    writeSyncRepeats(false);
    if (const QuillUse use; use && waitForFirstRead())
    {
        waitForQueuedLines();
        waitForPendingCounts();
    }
    else
        writeQueuedLinesFirst();
    flushSyncLog();
}

void flushAsyncLogForCrash()
{
    writeSyncRepeatsForCrash();
    if (const QuillUse use; use)
    {
        waitForLoggerThread();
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
    while (at == nullptr && !tQueueEnded)
    {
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
    unsigned char* at = fits(*tWriter, size) ? tWriter->storage + (tWriter->position & tWriter->mask) : reserve(size);
    if (at == nullptr)
    {
        writeSync(record);
        return;
    }
    // reserve gives a thread's first record its queue, and with it its own Writer
    placeRecord(at, record, size);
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
