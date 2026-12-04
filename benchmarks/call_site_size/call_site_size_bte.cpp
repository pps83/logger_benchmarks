// The benchmarks' three log lines, each compiled on its own so that CallSiteSize.cmake can measure it
#include "logfmt.h"
#include <stdint.h>
#include <string>

extern "C" void callSiteIntIntDouble(uint64_t i, uint64_t j, double d)
{
    LOG("Logging int: {}, int: {}, double: {}", i, j, d);
}

extern "C" void callSiteIntIntString(uint64_t i, uint64_t j, std::string const& s)
{
    LOG("Logging int: {}, int: {}, string: {}", i, j, s);
}

extern "C" void callSiteIntIntLiteral(uint64_t i, uint64_t j)
{
    LOG("Logging int: {}, int: {}, literal: {}", i, j, "Lorem ipsum dolor sit amet, consectetur adipiscing elit");
}
