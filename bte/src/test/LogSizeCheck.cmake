# cmake -DPRINTF=<program> -DLLOG=<program> -DLOG=<program> -DLLOG_FMT=<program> -DLOG_FMT=<program>
#       -DVLOG_ONE=<program> -DVLOG_MANY=<program> -P <this file>
# The programs print one line: with printf, with LLOG and LOG and a printf format, with LLOG and LOG and a {} format.
# VLOG_MANY makes sixteen vLOG calls more than VLOG_ONE, each with argument types of its own.
# Fails when LLOG links code that only LOG needs, such as the async logger, when a printf format links std::format,
# or when vLOG makes code for each list of argument types
cmake_minimum_required(VERSION 3.28)
if (CONFIG STREQUAL "Debug")
  return()
endif()

foreach (program PRINTF LLOG LOG LLOG_FMT LOG_FMT VLOG_ONE VLOG_MANY)
  file(SIZE "${${program}}" ${program}_SIZE)
endforeach()
math(EXPR llogAdds "${LLOG_SIZE} - ${PRINTF_SIZE}")
math(EXPR logAdds "${LOG_SIZE} - ${PRINTF_SIZE}")
math(EXPR fmtLlogAdds "${LLOG_FMT_SIZE} - ${PRINTF_SIZE}")
math(EXPR fmtLogAdds "${LOG_FMT_SIZE} - ${PRINTF_SIZE}")
math(EXPR vlogCallsAdd "${VLOG_MANY_SIZE} - ${VLOG_ONE_SIZE}")
set(sizes "LLOG adds ${llogAdds} bytes to a program with printf, LOG ${logAdds}; with a {} format ${fmtLlogAdds} and \
${fmtLogAdds}; sixteen more vLOG calls ${vlogCallsAdd}")
# The async logger is about what LOG adds over LLOG; std::format can share library code with it, as libstdc++ does
math(EXPR llogAddsTimesTwo "${llogAdds} * 2")
math(EXPR asyncLogger "${LOG_SIZE} - ${LLOG_SIZE}")
math(EXPR fmtAsyncLoggerTimesFour "(${LOG_FMT_SIZE} - ${LLOG_FMT_SIZE}) * 4")
# std::format is far larger than 32 KB with every compiler
math(EXPR llogFormatter "${LLOG_FMT_SIZE} - ${LLOG_SIZE}")
math(EXPR logFormatter "${LOG_FMT_SIZE} - ${LOG_SIZE}")
if (llogAddsTimesTwo GREATER logAdds OR fmtAsyncLoggerTimesFour LESS asyncLogger OR llogFormatter LESS 32768 OR
    logFormatter LESS 32768 OR vlogCallsAdd GREATER 16384)
  message(FATAL_ERROR "LogSizeCheck: ${sizes}")
endif()
message("LogSizeCheck: ${sizes}")
