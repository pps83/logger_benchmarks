// The benchmarks' three log lines, each compiled on its own so that CallSiteSize.cmake can measure it
#include "spdlog/spdlog.h"
#include <memory>
#include <stdint.h>
#include <string>

std::shared_ptr<spdlog::logger> gLogger;

extern "C" void callSiteIntIntDouble(uint64_t i, uint64_t j, double d)
{
    SPDLOG_LOGGER_INFO(gLogger, "Logging int: {}, int: {}, double: {}", i, j, d);
}

extern "C" void callSiteIntIntString(uint64_t i, uint64_t j, std::string const& s)
{
    SPDLOG_LOGGER_INFO(gLogger, "Logging int: {}, int: {}, string: {}", i, j, s);
}

extern "C" void callSiteIntIntLiteral(uint64_t i, uint64_t j)
{
    SPDLOG_LOGGER_INFO(gLogger, "Logging int: {}, int: {}, literal: {}", i, j,
                       "Lorem ipsum dolor sit amet, consectetur adipiscing elit");
}
