# cmake -DPRINTF=<program> -DLLOG=<program> -DLOG=<program> -DLLOG_FMT=<program> -DLOG_FMT=<program> -P <this file>
# The programs print one line: with printf, with LLOG and LOG and a printf format, with LLOG and LOG and a {} format.
# Fails when LLOG links code that only LOG needs, such as the async logger or std::format
cmake_minimum_required(VERSION 3.28)

foreach (program PRINTF LLOG LOG LLOG_FMT LOG_FMT)
  file(SIZE "${${program}}" ${program}_SIZE)
endforeach()
math(EXPR llogAdds "${LLOG_SIZE} - ${PRINTF_SIZE}")
math(EXPR logAdds "${LOG_SIZE} - ${PRINTF_SIZE}")
math(EXPR fmtLlogAdds "${LLOG_FMT_SIZE} - ${PRINTF_SIZE}")
math(EXPR fmtLogAdds "${LOG_FMT_SIZE} - ${PRINTF_SIZE}")
set(sizes "LLOG adds ${llogAdds} bytes to a program with printf, LOG ${logAdds}; with a {} format ${fmtLlogAdds} and \
${fmtLogAdds}")
# The async logger is about what LOG adds over LLOG; std::format can share library code with it, as libstdc++ does
math(EXPR llogAddsTimesFour "${llogAdds} * 4")
math(EXPR asyncLogger "${LOG_SIZE} - ${LLOG_SIZE}")
math(EXPR fmtAsyncLoggerTimesFour "(${LOG_FMT_SIZE} - ${LLOG_FMT_SIZE}) * 4")
if (llogAddsTimesFour GREATER logAdds OR fmtAsyncLoggerTimesFour LESS asyncLogger)
  message(FATAL_ERROR "LogSizeCheck: ${sizes}")
endif()
message("LogSizeCheck: ${sizes}")
