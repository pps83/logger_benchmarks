#include "FmtArgs.h"

static void sink(int, const FmtArgs& args)
{
    vLOG(args);
}

// LogSizeVlogOne's line and sixteen with argument types of their own
int main(int argc, char** argv)
{
    fmtForward<&sink>(0, "{} {}", argc, argv[0]);
    fmtForward<&sink>(0, "{}", static_cast<unsigned>(argc));
    fmtForward<&sink>(0, "{} {}", static_cast<short>(argc), argc * 0.5);
    fmtForward<&sink>(0, "{} {} {}", static_cast<char>(argc), argc, argc * 0.5f);
    fmtForward<&sink>(0, "{} {}", argc > 1, static_cast<long long>(argc));
    fmtForward<&sink>(0, "{} {} {}", argv[0], argc * 0.25, static_cast<unsigned char>(argc));
    fmtForward<&sink>(0, "%d %u", static_cast<signed char>(argc), static_cast<unsigned short>(argc));
    fmtForward<&sink>(0, "%zu", static_cast<size_t>(argc));
    fmtForward<&sink>(0, "%f %f %f", argc * 0.5f, argc * 0.25, argc * 2.0);
    fmtForward<&sink>(0, "{} {}", static_cast<long long>(argc), argc);
    fmtForward<&sink>(0, "{}", argc * 1.5);
    fmtForward<&sink>(0, "%u %u", static_cast<unsigned>(argc), static_cast<unsigned>(argc) * 2);
    fmtForward<&sink>(0, "%d %d %d", argc, argc * 2, argc * 3);
    fmtForward<&sink>(0, "{}", argc * 0.75f);
    fmtForward<&sink>(0, "{}", argc > 2);
    fmtForward<&sink>(0, "%hd %hd", static_cast<short>(argc), static_cast<short>(argc * 2));
    fmtForward<&sink>(0, "{} {} {}", argc * 2.5, argc, argv[0]);
}
