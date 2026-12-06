#include "log.h"
#include "AsyncLog.h"
#include "FmtArgs.h"
#include "SyncLog.h"
#include "sysutil.h"
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <chrono>
#include <exception>
#include <format>
#include <iterator>
#include <string>
#include <signal.h>
#ifdef _WIN32
#include <windows.h>
#include <crtdbg.h>
#endif

#undef LOG

static void flushForCrash()
{
    // A crash inside the line writer keeps the log's lock, so nothing can be written any more
    if (holdsLogLock())
        return;
    setCrashFlushing(true);
    static constinit std::atomic_flag flushing;
    if (!flushing.test_and_set(std::memory_order_acquire))
    {
        flushAsyncLogForCrash();
        flushing.clear(std::memory_order_release);
    }
    setCrashFlushing(false);
}

#if defined(_WIN32) && defined(_MSC_VER)
[[maybe_unused]] static int crtDbgHook(int nReportType, char* szMsg, int* pnRet)
{
    UNUSED(nReportType); UNUSED(szMsg); UNUSED(pnRet);
    flushForCrash();
    return FALSE; // error is unhandled. Continue with other handlers
}
#endif
#if defined(_DEBUG) && defined(_MSC_VER)
static bool crtHookInstalled = false;
#endif

static std::terminate_handler oldTerminate = nullptr;

#ifdef _WIN32
static LPTOP_LEVEL_EXCEPTION_FILTER oldSeh = nullptr;
static void (*oldAbort)(int) = nullptr;

// After the flush, a handler installed before ours decides, as it would have without us: it may mend the crash
static LONG WINAPI WindowsSehHandler(EXCEPTION_POINTERS* exception)
{
    flushForCrash();
    return oldSeh != nullptr ? oldSeh(exception) : EXCEPTION_CONTINUE_SEARCH;
}

static void SignalWrapper(int sig)
{
    flushForCrash();
    if (oldAbort == SIG_IGN)
        return;
    if (oldAbort != SIG_DFL && oldAbort != nullptr)
    {
        oldAbort(sig);
        return;
    }
    // Ends as abort does with no handler: after a handler abort calls _exit, which frees stdio under the logger thread
#ifdef _MSC_VER
    if ((_set_abort_behavior(0, 0) & _CALL_REPORTFAULT) != 0)
        __fastfail(FAST_FAIL_FATAL_APP_EXIT);
#endif
    TerminateProcess(GetCurrentProcess(), 3);
}
#else
static constexpr int kCrashSignals[] = {SIGSEGV, SIGABRT, SIGFPE, SIGILL, SIGBUS, SIGTRAP};
static struct sigaction oldActions[std::size(kCrashSignals)];

// By name, the codes differ between systems; macOS gives kill and raise 0, not its positive SI_USER
static bool sentBySoftware(const siginfo_t& info)
{
#ifdef SI_TKILL
    if (info.si_code == SI_TKILL)
        return true;
#endif
    return info.si_code == 0 || info.si_code == SI_USER || info.si_code == SI_QUEUE;
}

static void PosixSignalHandler(int sig, siginfo_t* info, void* context)
{
    flushForCrash();
    for (size_t i = 0; i < std::size(kCrashSignals); ++i)
    {
        if (kCrashSignals[i] != sig)
            continue;
        const struct sigaction& old = oldActions[i];
        if ((old.sa_flags & SA_SIGINFO) != 0 && old.sa_sigaction != nullptr)
        {
            old.sa_sigaction(sig, info, context);
            return;
        }
        if ((old.sa_flags & SA_SIGINFO) == 0 && old.sa_handler != SIG_DFL && old.sa_handler != SIG_IGN)
        {
            old.sa_handler(sig);
            return;
        }
        // Ignored before ours: a signal from raise or kill stays ignored; a fault can't be, it would only come back
        if ((old.sa_flags & SA_SIGINFO) == 0 && old.sa_handler == SIG_IGN && sentBySoftware(*info))
            return;
    }
    // None: the default action, a core dump or the debugger
    struct sigaction sa = {};
    sa.sa_handler = SIG_DFL;
    sigaction(sig, &sa, nullptr);
    raise(sig);
}
#endif

static void TerminateHandler()
{
    flushForCrash();
    auto handler = oldTerminate;
    oldTerminate = nullptr;
    if (handler)
        handler();
    else
        std::abort();
}

FIRST_LOG_CODE void setCrashHooks()
{
    oldTerminate = std::set_terminate(TerminateHandler); // C++ Standard
#ifdef _WIN32
    oldSeh = SetUnhandledExceptionFilter(WindowsSehHandler); // Windows SEH (Access Violations, Stack Overflow)
    oldAbort = signal(SIGABRT, SignalWrapper); // Windows Signal (abort() calls)
#if defined(_DEBUG) && defined(_MSC_VER)
    // Its install allocates, which can fail, and removing a hook not installed asserts
    crtHookInstalled = _CrtSetReportHook2(_CRT_RPTHOOK_INSTALL, crtDbgHook) != -1;
#endif
#else
    // POSIX sigaction
    struct sigaction sa = {};
    sa.sa_sigaction = PosixSignalHandler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    for (int i = 0; i < std::ssize(kCrashSignals); ++i)
        sigaction(kCrashSignals[i], &sa, &oldActions[i]);
#endif
}

void setLoggerThreadCrashHooks()
{
#ifdef _MSC_VER
    std::set_terminate(TerminateHandler);
#endif
}

// Each handler is restored only while it is still ours: one the program set after the logger's start stays
void unsetCrashHooks()
{
    if (std::get_terminate() == TerminateHandler)
        std::set_terminate(oldTerminate);
    oldTerminate = nullptr;
#ifdef _WIN32
    if (const LPTOP_LEVEL_EXCEPTION_FILTER current = SetUnhandledExceptionFilter(oldSeh); current != WindowsSehHandler)
        SetUnhandledExceptionFilter(current);
    oldSeh = nullptr;
    if (void (*const current)(int) = signal(SIGABRT, oldAbort); current != SignalWrapper)
        signal(SIGABRT, current);
    oldAbort = nullptr;
#if defined(_DEBUG) && defined(_MSC_VER)
    if (crtHookInstalled)
        _CrtSetReportHook2(_CRT_RPTHOOK_REMOVE, crtDbgHook); // Remove Debug Hook
    crtHookInstalled = false;
#endif
#else
    for (int i = 0; i < std::ssize(kCrashSignals); ++i)
    {
        struct sigaction current = {};
        sigaction(kCrashSignals[i], nullptr, &current);
        if (current.sa_sigaction == PosixSignalHandler)
            sigaction(kCrashSignals[i], &oldActions[i], nullptr);
    }
#endif
}

void logdetail::logFormatted(std::string_view format, std::format_args args)
{
    countLogCppCall();
    // Dropped, so not formatted: at exit the CRT's heap can be gone before a detached thread's last LOG
    if (syncLinesDropped())
        return;
    std::string text;
    formatFmt(text, format, args);
    submitText(text);
}

void LOG(std::string_view text)
{
    countLogCppCall();
    logdetail::submitText(text);
}

void vLOG(const FmtArgs& args)
{
    args.queue(fmtdetail::kNoLevel);
}

void vLOG(LogLevel level, const FmtArgs& args)
{
    args.queue(static_cast<uint8_t>(level));
}
