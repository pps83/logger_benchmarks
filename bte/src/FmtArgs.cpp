// FmtArgs' formatting: one function for every argument list, one printf conversion or {} field at a time
#include "format.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

using fmtdetail::TextKind;
using logdetail::Kind;
using logdetail::PrintfSpec;

static void appendPrintf(std::string& out, const char* format, ...)
{
    va_list args;
    va_start(args, format);
    va_list measure;
    va_copy(measure, args);
    const int length = vsnprintf(nullptr, 0, format, measure);
    va_end(measure);
    if (length > 0)
    {
        const size_t at = out.size();
        out.resize(at + static_cast<size_t>(length) + 1);
        vsnprintf(out.data() + at, static_cast<size_t>(length) + 1, format, args);
        out.resize(at + static_cast<size_t>(length));
    }
    va_end(args);
}

template <typename T>
static void appendConversion(std::string& out, const char* conversion, const int* stars, int starCount, T value)
{
    if (starCount == 0)
        appendPrintf(out, conversion, value);
    else if (starCount == 1)
        appendPrintf(out, conversion, stars[0], value);
    else
        appendPrintf(out, conversion, stars[0], stars[1], value);
}

static long double longDoubleOf(const FmtArg& arg)
{
    long double value;
    memcpy(&value, arg.value(), sizeof(value));
    return value;
}

// The text printf reads for a %s: a C string up to `limit` chars at most, any text up to its first NUL
static std::string_view printfText(const FmtArg& arg, long long limit)
{
    std::string_view text = arg.info().text == TextKind::CString
                                ? logdetail::textView(static_cast<const char*>(arg.asPointer()), limit)
                                : arg.asText();
    if (limit >= 0 && static_cast<size_t>(limit) < text.size())
        text = text.substr(0, static_cast<size_t>(limit));
    return text.substr(0, text.find('\0'));
}

static void appendValue(std::string& out, const std::string& conversion, const PrintfSpec& spec, const int* stars,
                        const FmtArg& arg)
{
    const int starCount = spec.starArguments;
    const char* text = conversion.c_str();
    switch (spec.conversion)
    {
    case 's':
    {
        const std::string_view value = printfText(arg, spec.starPrecision ? stars[starCount - 1] : spec.precision);
        if (spec.length == 2)
            out += value;
        else
            appendConversion(out, text, stars, starCount, std::string(value).c_str());
        return;
    }
    case 'p':
    {
        // A text's %p in a record is its copy's address
        const bool copied = arg.info().text == TextKind::Field;
        appendConversion(out, text, stars, starCount, copied ? arg.asText().data() : arg.asPointer());
        return;
    }
    case 'f':
    case 'F':
    case 'e':
    case 'E':
    case 'g':
    case 'G':
    case 'a':
    case 'A':
        if (arg.info().size > sizeof(double))
            appendConversion(out, text, stars, starCount, longDoubleOf(arg));
        else
            appendConversion(out, text, stars, starCount, arg.asDouble());
        return;
    default:
        if (arg.type() == FmtType::UInt && arg.info().size == sizeof(uint64_t))
            appendConversion(out, text, stars, starCount, static_cast<unsigned long long>(arg.asUInt()));
        else if (arg.type() == FmtType::UInt)
            appendConversion(out, text, stars, starCount, static_cast<unsigned>(arg.asUInt()));
        else if (arg.info().size == sizeof(int64_t))
            appendConversion(out, text, stars, starCount, static_cast<long long>(arg.asInt()));
        else
            appendConversion(out, text, stars, starCount, static_cast<int>(arg.asInt()));
        return;
    }
}

// The next conversion of a printf format from `at`, or npos; the text before it goes to `out` with %% as %, if given
static size_t nextConversion(std::string_view format, size_t at, PrintfSpec& spec, std::string* out)
{
    while (true)
    {
        const size_t percent = format.find('%', at);
        if (out != nullptr)
            out->append(format.substr(at, percent - at));
        if (percent == std::string_view::npos)
            return percent;
        if (percent + 1 < format.size() && format[percent + 1] == '%')
        {
            if (out != nullptr)
                *out += '%';
            at = percent + 2;
            continue;
        }
        spec = logdetail::parsePrintf(format, percent);
        return percent;
    }
}

// The format's check at compile time gives every conversion its arguments
static void formatPrintfArgs(std::string& out, std::string_view format, const FmtArg* args)
{
    std::string conversion;
    PrintfSpec spec;
    size_t next = 0;
    for (size_t at = nextConversion(format, 0, spec, &out); at != std::string_view::npos;
         at = nextConversion(format, at + spec.length, spec, &out))
    {
        int stars[2] {};
        for (int i = 0; i < spec.starArguments; ++i)
            stars[i] = static_cast<int>(args[next++].asInt());
        conversion.assign(format.substr(at, spec.length));
        appendValue(out, conversion, spec, stars, args[next++]);
    }
}

template <typename T>
static void formatAs(std::string& piece, const std::string& field, T value)
{
    logdetail::formatFmt(piece, field, std::make_format_args(value));
}

// Through the std::formatter of the argument's own type, which an int8_t, a float or a bool needs to print as it does
static void formatField(std::string& piece, const std::string& field, const FmtArg& arg)
{
    const fmtdetail::ArgInfo& info = arg.info();
    if (info.formatOther != nullptr)
    {
        info.formatOther(piece, field, arg.value());
        return;
    }
    switch (info.type)
    {
    case FmtType::Bool:
        formatAs(piece, field, arg.asInt() != 0);
        break;
    case FmtType::Char:
        formatAs(piece, field, static_cast<char>(arg.asInt()));
        break;
    case FmtType::Int:
        if (info.size == 1)
            formatAs(piece, field, static_cast<signed char>(arg.asInt()));
        else if (info.size == 2)
            formatAs(piece, field, static_cast<short>(arg.asInt()));
        else if (info.size == 4)
            formatAs(piece, field, static_cast<int>(arg.asInt()));
        else
            formatAs(piece, field, static_cast<long long>(arg.asInt()));
        break;
    case FmtType::UInt:
        if (info.size == 1)
            formatAs(piece, field, static_cast<unsigned char>(arg.asUInt()));
        else if (info.size == 2)
            formatAs(piece, field, static_cast<unsigned short>(arg.asUInt()));
        else if (info.size == 4)
            formatAs(piece, field, static_cast<unsigned>(arg.asUInt()));
        else
            formatAs(piece, field, static_cast<unsigned long long>(arg.asUInt()));
        break;
    case FmtType::Float:
        if (info.size == sizeof(float))
            formatAs(piece, field, static_cast<float>(arg.asDouble()));
        else if (info.size == sizeof(double))
            formatAs(piece, field, arg.asDouble());
        else
            formatAs(piece, field, longDoubleOf(arg));
        break;
    case FmtType::Text:
        formatAs(piece, field, arg.asText());
        break;
    case FmtType::Pointer:
        formatAs(piece, field, arg.asPointer());
        break;
    case FmtType::Other:
        break;
    }
}

// A field's argument: its number if it has one, else the next
static size_t readId(std::string_view format, size_t& at, size_t& next)
{
    if (!logdetail::isDigit(format[at]))
        return next++;
    size_t id = 0;
    for (; logdetail::isDigit(format[at]); ++at)
        id = id * 10 + static_cast<size_t>(format[at] - '0');
    return id;
}

// Each field is formatted alone, as "{:spec}", with a width or precision taken from an argument written into its spec
static void formatFmtArgs(std::string& out, std::string_view format, const FmtArg* args)
{
    std::string field;
    std::string piece;
    size_t next = 0;
    size_t at = 0;
    while (at < format.size())
    {
        const size_t brace = format.find_first_of("{}", at);
        out.append(format.substr(at, brace - at));
        if (brace == std::string_view::npos)
            return;
        // The format's check leaves a } only in }}
        if (format[brace] == '}' || format[brace + 1] == '{')
        {
            out += format[brace];
            at = brace + 2;
            continue;
        }
        at = brace + 1;
        const size_t id = readId(format, at, next);
        field.assign("{");
        for (; format[at] != '}'; ++at)
        {
            if (format[at] == '{')
            {
                ++at;
                field += std::to_string(args[readId(format, at, next)].asInt());
            }
            else
                field += format[at];
        }
        field += '}';
        ++at;
        formatField(piece, field, args[id]);
        out += piece;
    }
}

void fmtdetail::formatList(std::string& out, const char* format, Kind kind, const FmtArg* args)
{
    out.clear();
    if (kind == Kind::Printf)
        formatPrintfArgs(out, format, args);
    else if (kind == Kind::Fmt)
        formatFmtArgs(out, format, args);
    else
        out.assign(format);
}

std::string_view fmtdetail::lineText(const FmtArgs& args, size_t i)
{
    const FmtArg arg = args[i];
    if (args.kind() != Kind::Printf || arg.info().text != TextKind::CString)
        return arg.asText();
    const std::string_view format(args.formatString());
    PrintfSpec spec;
    size_t next = 0;
    for (size_t at = nextConversion(format, 0, spec, nullptr);;
         at = nextConversion(format, at + spec.length, spec, nullptr))
    {
        next += static_cast<size_t>(spec.starArguments);
        if (next == i)
            return printfText(arg, spec.starPrecision ? args[i - 1].asInt() : spec.precision);
        ++next;
    }
}

std::string FmtArgs::format() const
{
    fmtdetail::ArgList list(count);
    for (size_t i = 0; i < count; ++i)
        list.data()[i] = (*this)[i];
    std::string out;
    fmtdetail::formatList(out, formatText, formatKind, list.data());
    return out;
}

void throwRuntimeError(const FmtArgs& args)
{
    throwRuntimeErrorMessage(args.format());
}
