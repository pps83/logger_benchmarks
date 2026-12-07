# cmake -DPRINTF=<program> -DLLOG=<program> -DLOG=<program> -P <this file>
# The programs print one line with printf, LLOG and LOG. Fails when LLOG adds more than a quarter of what LOG adds to
# the program with printf: LLOG then links code that only LOG needs, such as the async logger or std::format
cmake_minimum_required(VERSION 3.28)

file(SIZE "${PRINTF}" printfSize)
file(SIZE "${LLOG}" llogSize)
file(SIZE "${LOG}" logSize)
math(EXPR llogAdds "${llogSize} - ${printfSize}")
math(EXPR logAdds "${logSize} - ${printfSize}")
math(EXPR llogAddsTimesFour "${llogAdds} * 4")
if (llogAddsTimesFour GREATER logAdds)
  message(FATAL_ERROR "LogSizeCheck: LLOG adds ${llogAdds} bytes to a program with printf, and LOG ${logAdds}")
endif()
message("LogSizeCheck: LLOG adds ${llogAdds} bytes to a program with printf, and LOG ${logAdds}")
