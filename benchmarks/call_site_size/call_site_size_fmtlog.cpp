// The benchmarks' three log lines, each compiled on its own so that CallSiteSize.cmake can measure it
#include "fmtlog/fmtlog.h"
#include <stdint.h>
#include <string>

extern "C" void callSiteIntIntDouble(uint64_t i, uint64_t j, double d)
{
    FMTLOG(fmtlog::INF, "Logging int: {}, int: {}, double: {}", i, j, d);
}

extern "C" void callSiteIntIntString(uint64_t i, uint64_t j, std::string const& s)
{
    FMTLOG(fmtlog::INF, "Logging int: {}, int: {}, string: {}", i, j, s);
}

extern "C" void callSiteIntIntLiteral(uint64_t i, uint64_t j)
{
    FMTLOG(fmtlog::INF, "Logging int: {}, int: {}, literal: {}", i, j,
           "Lorem ipsum dolor sit amet, consectetur adipiscing elit");
}
