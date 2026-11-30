#pragma once
#include "FmtArgs.h"
#include "logfmt.h"

NORETURN void throwRuntimeErrorMessage(const std::string& message);

// Like the logger, check literal printf and {} formats at the call. The error is formatted on this thread.
template <typename... Args>
NORETURN void throw_runtime_error(FmtString<Args...> format, const Args&... args)
{
    std::string message;
    fmtdetail::formatNow<std::decay_t<const Args&>...>(message, format.text, format.kind, args...);
    throwRuntimeErrorMessage(message);
}

// A printf format supplied at runtime keeps its original printf semantics.
template <typename Format, typename... Args>
    requires (std::is_convertible_v<Format, char*> ||
              (std::is_pointer_v<std::remove_reference_t<Format>> && std::is_convertible_v<Format, const char*>))
NORETURN void throw_runtime_error(Format&& format, const Args&... args)
{
    throwRuntimeErrorMessage(fmtStr(format, args...));
}
