// LogCallSiteCheck.cmake fails the Release build if a LOG here makes a call, or a logCallSiteOne LOG not exactly one
#include "logfmt.h"
#include "FmtArgs.h"
#include <format>
#include <string>

struct CallSitePoint
{
    int x;
};

template <>
struct std::formatter<CallSitePoint> : std::formatter<int>
{
    auto format(CallSitePoint point, std::format_context& context) const
    {
        return std::formatter<int>::format(point.x, context);
    }
};

extern "C" void logCallSiteLiteral()
{
    LOG("call site literal");
}

extern "C" void logCallSiteNumbers(int a, int b, double c)
{
    LOG("call site numbers {} {} {}", a, b, c);
}

extern "C" void logCallSiteQuotedArg(int a)
{
    LOG("call site quoted arg %s %d", "a literal", a);
}

extern "C" void logCallSitePointer(const void* pointer, int a)
{
    LOG("call site pointer %p %d", pointer, a);
}

extern "C" void logCallSiteArgs(int x, int y)
{
    LOG_ARGS(x, y);
}

extern "C" void logCallSiteOneText(const char* text, int a)
{
    LOG("call site text %s %d", text, a);
}

extern "C" void logCallSiteOneString(const std::string& text, const char* other)
{
    LOG("call site string {} {} {}", text, other, "literal");
}

extern "C" void logCallSiteOneLone(const char* text)
{
    LOG(text);
}

extern "C" void logCallSiteOneStdString(const std::string& text)
{
    LOG("call site std string {}", text);
}

extern "C" void logCallSiteOneWholeString(const std::string& text)
{
    LOG(text);
}

extern "C" void logCallSiteOneCStr(const std::string& text)
{
    LOG("call site c string %s", text.c_str());
}

extern "C" void logCallSiteOneCustom(int x)
{
    LOG("call site custom {}", CallSitePoint {x});
}

extern "C" void logCallSiteOneLlog(const char* text)
{
    LLOG("call site llog %s", text);
}

static void callSiteSink(int level, const FmtArgs& args)
{
    if (level >= 0)
        vLOG(args);
}

// A printf-like log that passes an FmtArgs on: its call site passes the values on, as a call to printf does
template <typename... Args>
static void callSiteLog(int level, FmtString<Args...> format, const Args&... args)
{
    fmtForward<&callSiteSink>(level, format, args...);
}

extern "C" void logCallSiteOneFmtNumbers(int a, double b)
{
    callSiteLog(1, "fmt numbers {} {}", a, b);
}

extern "C" void logCallSiteOneFmtText(const std::string& text, const char* other)
{
    callSiteLog(1, "fmt text %s %s", text.c_str(), other);
}

extern "C" void logCallSiteOneFmtString(const std::string& text, int a)
{
    callSiteLog(1, "fmt string {} {}", text, a);
}
