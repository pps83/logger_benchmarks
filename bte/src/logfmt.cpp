#include "logfmt.h"
#include "SyncLog.h"
#include <format>
#include <iterator>

// The one catch of a formatter's exception, on any thread: the log names the format, and the exception goes on
void logdetail::formatFmt(std::string& out, std::string_view format, std::format_args args)
{
    out.clear();
    try
    {
        std::vformat_to(std::back_inserter(out), format, args);
    }
    catch (const std::exception& error)
    {
        writeFormatException(format, error.what());
        throw;
    }
    catch (...)
    {
        writeFormatException(format, nullptr);
        throw;
    }
}

void logdetail::logFormatted(std::string_view format, std::format_args args)
{
    countLogCppCall();
    // Dropped, so not formatted: at exit the CRT's heap can be gone before a detached thread's last LOG
    if (syncLinesDropped())
        return;
    std::string text;
    formatFmt(text, format, args);
    submitText(text);
}

void logdetail::llogFormatted(std::string_view format, std::format_args args)
{
    countLogCppCall();
    // Dropped, so not formatted: at exit the CRT's heap can be gone before a detached thread's last LLOG
    if (syncLinesDropped())
        return;
    std::string text;
    formatFmt(text, format, args);
    recordFields<true>(kTextSite, std::string_view(text));
}
