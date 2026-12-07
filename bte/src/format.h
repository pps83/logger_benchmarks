#pragma once
#include "FmtArgs.h"
#include "logfmt.h"

NORETURN void throwRuntimeErrorMessage(const std::string& message);
NORETURN void throwRuntimeError(const FmtArgs& args);

// Like the logger, check literal printf and {} formats at the call. The error is formatted on this thread.
template <typename... Args>
NORETURN FORCEINLINE void throw_runtime_error(FmtString<Args...> format, const Args&... args)
{
    const fmtdetail::Held<std::decay_t<const Args&>...> held(args...);
    throwRuntimeError(held.args(format.text, format.kind));
}

// A printf format supplied at runtime keeps its original printf semantics.
template <typename Format, typename... Args>
    requires (std::is_convertible_v<Format, char*> ||
              (std::is_pointer_v<std::remove_reference_t<Format>> && std::is_convertible_v<Format, const char*>))
NORETURN void throw_runtime_error(Format&& format, const Args&... args)
{
    throwRuntimeErrorMessage(fmtStr(format, args...));
}
