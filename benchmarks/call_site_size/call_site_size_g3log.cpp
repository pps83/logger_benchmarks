// The benchmarks' three log lines, each compiled on its own so that CallSiteSize.cmake can measure it
#include "g3log/g3log.hpp"
#include <stdint.h>
#include <string>

extern "C" void callSiteIntIntDouble(uint64_t i, uint64_t j, double d)
{
    LOG(INFO) << "Logging int: " << i << ", int: " << j << ", double: " << d;
}

extern "C" void callSiteIntIntString(uint64_t i, uint64_t j, std::string const& s)
{
    LOG(INFO) << "Logging int: " << i << ", int: " << j << ", string: " << s;
}

extern "C" void callSiteIntIntLiteral(uint64_t i, uint64_t j)
{
    LOG(INFO) << "Logging int: " << i << ", int: " << j << ", literal: "
              << "Lorem ipsum dolor sit amet, consectetur adipiscing elit";
}
