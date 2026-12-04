// One log call of an int and an unsigned 64-bit number, compiled on its own so that CallSiteSize.cmake can measure it
#include "spdlog/spdlog.h"
#include <memory>
#include <stdint.h>

std::shared_ptr<spdlog::logger> gLogger;

extern "C" void callSite(int a, uint64_t b)
{
    SPDLOG_LOGGER_INFO(gLogger, "int: {}, uint64: {}", a, b);
}
