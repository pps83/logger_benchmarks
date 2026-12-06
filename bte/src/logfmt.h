#pragma once
// LOG and LLOG with std::format's {} formats too; log.h alone takes printf formats and compiles faster
#include "log.h"
#include "LogRecordFmt.h"

#undef _LOGF
#define _LOGF(format, ...) _IMPL_LOG_CALL(logAny, format, #__VA_ARGS__, __VA_ARGS__)
#undef _LLOGF
#define _LLOGF(format, ...) _IMPL_LOG_CALL(llogAny, format, #__VA_ARGS__, __VA_ARGS__)

#define LOG_ARGS(...) _IMPL_LOG_STATEMENT(_LOGF(_IMPL_PP_LOG_FORMAT(__VA_ARGS__), __VA_ARGS__))
