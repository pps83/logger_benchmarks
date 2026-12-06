#pragma once
// LOG's background thread (Quill). Without it, LOG writes synchronously.
#include "FormatBase.h"
#include <stddef.h>

// Before the first LOG: the size each thread's queue starts at and the most it grows to (tests make them small)
void setLogQueueCapacity(size_t initial, size_t max);

// Waits until every line logged before it is written; a second at most before the logger thread takes the queues over
void flushAsyncLog();

// A crash the program may outlive: writes the lines queued until now and the pending counts; the logger goes on
void flushAsyncLogForCrash();

FIRST_LOG_CODE void setCrashHooks();
void unsetCrashHooks();
void setLoggerThreadCrashHooks();
