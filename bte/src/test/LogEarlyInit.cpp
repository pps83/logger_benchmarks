#include "format.h"
#include "sysutil.h"
#include <stdlib.h>
#include <string.h>

// Runs before most static initializers, sysutil.cpp's naming of the main thread among them; only when LogTest asks
struct EarlyLog
{
    EarlyLog()
    {
        const char* what = getenv("LOG_EARLY_INIT_TEST");
        if (what == nullptr)
            return;
        if (strcmp(what, "rename") == 0)
            setThreadName("early name");
        else
            LOG("logged from an early initializer");
    }
};

#ifdef __GNUC__
static EarlyLog gEarlyLog __attribute__((init_priority(101)));
#else
#ifdef _MSC_VER
#pragma warning(disable : 4073) // initializers put in lib initialization area
#pragma init_seg(lib)
#endif
static EarlyLog gEarlyLog;
#endif
