// vLOG: an FmtArgs line queued as LOG queues one; apart from log.cpp, so that LOG alone links no FmtArgs formatting
#include "FmtArgs.h"
#include <string.h>
#include <string>
#include <vector>

static void prefixLevel(std::string& out, uint8_t level)
{
    if (level != fmtdetail::kNoLevel)
        out.insert(0, std::string("[") + logLevelName(static_cast<LogLevel>(level)) + "] ");
}

// vLOG's record: format, kind, level, the argument types and their count, then each number as it is, each text copied
static const unsigned char* replayArgs(const unsigned char* bytes, std::string& out)
{
    logdetail::Reader reader(bytes);
    const char* format = reader.scalar<const char*>();
    const auto kind = static_cast<logdetail::Kind>(reader.scalar<uint8_t>());
    const uint8_t level = reader.scalar<uint8_t>();
    const auto* infos = reader.scalar<const fmtdetail::ArgInfo*>();
    const uint32_t count = reader.scalar<uint32_t>();
    fmtdetail::ArgList list(count);
    const unsigned char* at = reader.position();
    for (uint32_t i = 0; i < count; ++i)
    {
        fmtdetail::ArgInfo info = infos[i];
        if (info.type == FmtType::Text)
            info.text = fmtdetail::TextKind::Field;
        list.data()[i] = FmtArg(info, at);
        at += info.type == FmtType::Text ? logdetail::fieldSize(list.data()[i].asText()) : info.size;
    }
    fmtdetail::formatList(out, format, kind, list.data());
    prefixLevel(out, level);
    return at;
}

static constexpr logdetail::Site kArgsSite {&replayArgs};
static constexpr size_t kArgsHeader = logdetail::kRecordHeader + sizeof(const char*) + 2 * sizeof(uint8_t) +
                                      sizeof(const fmtdetail::ArgInfo*) + sizeof(uint32_t);

static void writeArgs(unsigned char* at, uint64_t time, const FmtArgs& args, const fmtdetail::ArgInfo* infos,
                      uint8_t level)
{
    logdetail::writeRecord(at, time, logdetail::recordTag(kArgsSite), args.formatString(),
                           static_cast<uint8_t>(args.kind()), level, infos, static_cast<uint32_t>(args.size()));
    at += kArgsHeader;
    for (size_t i = 0; i < args.size(); ++i)
    {
        if (infos[i].type == FmtType::Text)
            at = logdetail::put(at, fmtdetail::lineText(args, i));
        else
        {
            memcpy(at, args.value(i), infos[i].size);
            at += infos[i].size;
        }
    }
}

void FmtArgs::queue(uint8_t level) const
{
    for (size_t i = 0; i < count; ++i)
    {
        // A custom type can be read only now, on the caller's thread, so such a line is formatted here, as LOG does it
        if (infos[i].type == FmtType::Other)
        {
            std::string text = format();
            prefixLevel(text, level);
            (LOG)(text);
            return;
        }
    }
    size_t size = kArgsHeader;
    for (size_t i = 0; i < count; ++i)
        size += infos[i].type == FmtType::Text ? logdetail::fieldSize(fmtdetail::lineText(*this, i)) : infos[i].size;
    if (size >= logdetail::gLongRecordMin)
    {
        if (logdetail::syncLinesDropped())
            return;
        unsigned char* record = logdetail::allocateLongRecord(size);
        writeArgs(record, 0, *this, infos, level);
        logdetail::recordFields<false>(logdetail::kLongSite, reinterpret_cast<uintptr_t>(record), size);
        // Once given back, the address can come again in the next long record, which must not count as a repeat
        logdetail::tWriter->last.store(logdetail::kNoRecord, std::memory_order_relaxed);
        return;
    }
    if (size <= logdetail::kStackRecordMax)
    {
        alignas(uint64_t) unsigned char record[logdetail::kStackRecordMax];
        writeArgs(record, logdetail::timestamp(), *this, infos, level);
        logdetail::submitBuiltRecord(record, size);
        return;
    }
    // Dropped, so not built: at exit the CRT's heap can be gone before a detached thread's last LOG
    if (logdetail::syncLinesDropped())
        return;
    std::vector<unsigned char> record(size);
    writeArgs(record.data(), logdetail::timestamp(), *this, infos, level);
    logdetail::submitBuiltRecord(record.data(), size);
}

void vLOG(const FmtArgs& args)
{
    if constexpr (kLogMode != 0)
        args.queue(fmtdetail::kNoLevel);
}

void vLOG(LogLevel level, const FmtArgs& args)
{
    if constexpr (kLogMode != 0)
        args.queue(static_cast<uint8_t>(level));
}
