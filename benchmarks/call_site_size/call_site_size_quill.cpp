// The benchmarks' three log lines, each compiled on its own so that CallSiteSize.cmake can measure it
#include "../call_site_latency/benchmark_quill_frontend_options.h"
#include "quill/LogMacros.h"
#include "quill/Logger.h"
#include <stdint.h>
#include <string>

quill::LoggerImpl<CustomFrontendOptions>* gLogger;

extern "C" void callSiteIntIntDouble(uint64_t i, uint64_t j, double d)
{
    LOG_INFO(gLogger, "Logging int: {}, int: {}, double: {}", i, j, d);
}

extern "C" void callSiteIntIntString(uint64_t i, uint64_t j, std::string const& s)
{
    LOG_INFO(gLogger, "Logging int: {}, int: {}, string: {}", i, j, s);
}

extern "C" void callSiteIntIntLiteral(uint64_t i, uint64_t j)
{
    LOG_INFO(gLogger, "Logging int: {}, int: {}, literal: {}", i, j,
             "Lorem ipsum dolor sit amet, consectetur adipiscing elit");
}
