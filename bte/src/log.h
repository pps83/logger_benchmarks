#pragma once
// LOG("%d fills", n): checked at compile time, formatted on the logger thread; LOG() flushes; logfmt.h adds {} formats
#include "LogRecord.h"

#define LOG(...) _IMPL_LOG_STATEMENT(_IMPL_PP_CONCAT(_LOG, _IMPL_PP_VA_ARGS_01F(__VA_ARGS__))(__VA_ARGS__))
#define _LOGS(...) ::logdetail::logOne<::logdetail::isLiteralSpelling(#__VA_ARGS__)>(__VA_ARGS__)
#define _LOGF(format, ...) _IMPL_LOG_CALL(log, format, #__VA_ARGS__, __VA_ARGS__)
