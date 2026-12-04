// One log call of an int and an unsigned 64-bit number, compiled on its own so that CallSiteSize.cmake can measure it
#include "g3log/g3log.hpp"
#include <stdint.h>

extern "C" void callSite(int a, uint64_t b)
{
    LOG(INFO) << "int: " << a << ", uint64: " << b;
}
