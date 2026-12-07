// LOG's {} formats, apart from logfmt.cpp: LLOG's {} formats link that file, and must not link the async logger
#include "logfmt.h"
#include "SyncLog.h"
#include <string>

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
