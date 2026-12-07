#include "FmtArgs.h"

static void sink(int, const FmtArgs& args)
{
    vLOG(args);
}

int main(int argc, char** argv)
{
    fmtForward<&sink>(0, "{} {}", argc, argv[0]);
}
