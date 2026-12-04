// One log call of an int and an unsigned 64-bit number, compiled on its own so that CallSiteSize.cmake can measure it
#include "logfmt.h"
#include <stdint.h>

extern "C" void callSite(int a, uint64_t b)
{
    LOG("int: {}, uint64: {}", a, b);
}
