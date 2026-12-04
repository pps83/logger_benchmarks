// One log call of an int and an unsigned 64-bit number, compiled on its own so that CallSiteSize.cmake can measure it
#include "../call_site_latency/benchmark_quill_frontend_options.h"
#include "quill/LogMacros.h"
#include "quill/Logger.h"
#include <stdint.h>

quill::LoggerImpl<CustomFrontendOptions>* gLogger;

extern "C" void callSite(int a, uint64_t b)
{
    LOG_INFO(gLogger, "int: {}, uint64: {}", a, b);
}
