#pragma once
// FmtArgs: a printf or {} format with pointers to its arguments, passed down a chain of calls as a va_list is
#include "LogRecordFmt.h"
#include <functional>

enum class FmtType : uint8_t
{
    Bool,
    Char,
    Int, // signed integers, and enums whose underlying type is signed
    UInt,
    Float,
    Text, // std::string, std::string_view, C strings
    Pointer,
    Other, // a type with a std::formatter: format() and vLOG format it, iterating gives only its type
};

class FmtArgs;

namespace fmtdetail
{

using logdetail::Kind;
// Field: a record's copy, its length first
enum class TextKind : uint8_t { None, String, View, CString, Field };

// Formats a type that std::format knows only through its own std::formatter, as `field` ("{:>8}") asks
using FormatOther = void (*)(std::string& out, std::string_view field, const void* value);

struct ArgInfo
{
    FmtType type;
    uint8_t size;
    TextKind text;
    FormatOther formatOther; // an enum's or a custom type's std::formatter, if it has one
};

// Numbers, enums, pointers and C strings are passed on by value, anything else by reference
template <typename D>
constexpr bool byValue = std::is_arithmetic_v<D> || std::is_enum_v<D> || std::is_pointer_v<D>
                         || std::is_same_v<D, std::nullptr_t>;

template <typename D>
using PassOf = std::conditional_t<byValue<D>, D, const D&>;

template <typename D>
constexpr bool isCString = std::is_same_v<D, const char*> || std::is_same_v<D, char*>;

template <typename D>
constexpr bool isText = std::is_same_v<D, std::string> || std::is_same_v<D, std::string_view> || isCString<D>;

template <typename D>
constexpr bool isOther = !byValue<D> && !isText<D>;

// An enum without a formatter can be printf's argument, not std::format's
template <typename T>
constexpr bool hasFormatter = std::is_default_constructible_v<std::formatter<std::remove_cvref_t<T>, char>>;

// An enum is read from a record, where it may be unaligned
template <typename D>
void formatOther(std::string& out, std::string_view field, const void* value)
{
    if constexpr (std::is_enum_v<D>)
    {
        D copy;
        memcpy(&copy, value, sizeof(copy));
        logdetail::formatFmt(out, field, std::make_format_args(copy));
    }
    else
        logdetail::formatFmt(out, field, std::make_format_args(*static_cast<const D*>(value)));
}

template <typename D>
consteval ArgInfo argInfoOf()
{
    ArgInfo info {FmtType::Other, 0, TextKind::None, nullptr};
    if constexpr (std::is_same_v<D, bool>)
        info.type = FmtType::Bool;
    else if constexpr (std::is_same_v<D, char>)
        info.type = FmtType::Char;
    else if constexpr (std::is_enum_v<D>)
        info.type = std::is_signed_v<std::underlying_type_t<D>> ? FmtType::Int : FmtType::UInt;
    else if constexpr (std::is_integral_v<D>)
        info.type = std::is_signed_v<D> ? FmtType::Int : FmtType::UInt;
    else if constexpr (std::is_floating_point_v<D>)
        info.type = FmtType::Float;
    else if constexpr (isText<D>)
    {
        info.type = FmtType::Text;
        info.text = std::is_same_v<D, std::string> ? TextKind::String
                    : std::is_same_v<D, std::string_view> ? TextKind::View : TextKind::CString;
    }
    else if constexpr (byValue<D>)
        info.type = FmtType::Pointer;
    if constexpr (byValue<D> && !isText<D>)
        info.size = sizeof(D);
    if constexpr ((std::is_enum_v<D> || isOther<D>) && hasFormatter<D>)
        info.formatOther = &formatOther<D>;
    return info;
}

// A record's level byte for a line vLOG wrote without one
constexpr uint8_t kNoLevel = 0xff;


// Compile-time errors of FmtString: calling one ends the constant evaluation, and the compiler names it
void formatMixesPrintfConversionsAndFmtFields();
void formatHasArgumentsButNoPlaceholders();
void fmtArgumentHasNoFormatter();
void printfMoreConversionsThanArguments();
void printfMoreArgumentsThanConversions();
void printfPercentNIsNotAllowed();
void printfArgumentDoesNotMatchItsConversion();
void printfPercentStartsNoConversionWritePercentPercent();
void printfPercentPOfAStringIsNotSupported();

// The format's kind, checked as LOG checks its format
template <typename... Args>
consteval Kind checkedKind(std::string_view text)
{
    const Kind kind = logdetail::detect(text);
    if (kind == Kind::Mixed)
        formatMixesPrintfConversionsAndFmtFields();
    if (kind == Kind::Text && sizeof...(Args) != 0)
        formatHasArgumentsButNoPlaceholders();
    if constexpr ((hasFormatter<Args> && ...))
    {
        if (kind == Kind::Fmt)
            static_cast<void>(std::format_string<const Args&...>(text));
    }
    else if (kind == Kind::Fmt)
        fmtArgumentHasNoFormatter();
    if (kind != Kind::Printf)
        return kind;
    switch (logdetail::checkPrintf<Args...>(text))
    {
    case logdetail::PrintfCheck::Ok:
        break;
    case logdetail::PrintfCheck::MoreConversionsThanArguments:
        printfMoreConversionsThanArguments();
        break;
    case logdetail::PrintfCheck::MoreArgumentsThanConversions:
        printfMoreArgumentsThanConversions();
        break;
    case logdetail::PrintfCheck::PercentN:
        printfPercentNIsNotAllowed();
        break;
    case logdetail::PrintfCheck::Mismatch:
        printfArgumentDoesNotMatchItsConversion();
        break;
    case logdetail::PrintfCheck::LonePercent:
        printfPercentStartsNoConversionWritePercentPercent();
        break;
    }
    // A string's text is copied, so %p would print the copy's address
    const std::array<logdetail::ArgUse, sizeof...(Args)> uses = logdetail::printfArgUses<sizeof...(Args)>(text);
    const std::array<bool, sizeof...(Args)> strings {logdetail::isString<logdetail::Bare<Args>>...};
    for (size_t i = 0; i < uses.size(); ++i)
    {
        if (uses[i].pointerValue && strings[i])
            printfPercentPOfAStringIsNotSupported();
    }
    return kind;
}

} // namespace fmtdetail

// The format of an FmtArgs, checked at compile time against the argument types, as std::format_string is
template <typename... Args>
struct BasicFmtString
{
    const char* text;
    logdetail::Kind kind;

    template <size_t N>
    consteval BasicFmtString(const char (&format)[N])
        : text(format), kind(fmtdetail::checkedKind<Args...>(std::string_view(format, N - 1)))
    {
    }
};

template <typename... Args>
using FmtString = BasicFmtString<std::type_identity_t<Args>...>;


// One argument of an FmtArgs, read through its type
class FmtArg
{
public:
    FmtArg() = default;
    FmtArg(const fmtdetail::ArgInfo& info, const void* value) : argInfo(info), address(value) {}

    FmtType type() const
    {
        return argInfo.type;
    }

    // Bool, Char, Int and UInt
    int64_t asInt() const
    {
        if (argInfo.type == FmtType::UInt)
            return static_cast<int64_t>(asUInt());
        switch (argInfo.size)
        {
        case 1:
            return read<int8_t>();
        case 2:
            return read<int16_t>();
        case 4:
            return read<int32_t>();
        default:
            return read<int64_t>();
        }
    }

    uint64_t asUInt() const
    {
        if (argInfo.type != FmtType::UInt)
            return static_cast<uint64_t>(asInt());
        switch (argInfo.size)
        {
        case 1:
            return read<uint8_t>();
        case 2:
            return read<uint16_t>();
        case 4:
            return read<uint32_t>();
        default:
            return read<uint64_t>();
        }
    }

    double asDouble() const
    {
        if (argInfo.size == sizeof(float))
            return read<float>();
        if (argInfo.size == sizeof(double))
            return read<double>();
        return static_cast<double>(read<long double>());
    }

    std::string_view asText() const
    {
        if (argInfo.text == fmtdetail::TextKind::String)
            return *static_cast<const std::string*>(address);
        if (argInfo.text == fmtdetail::TextKind::View)
            return *static_cast<const std::string_view*>(address);
        if (argInfo.text == fmtdetail::TextKind::Field)
            return {static_cast<const char*>(address) + sizeof(uint32_t), read<uint32_t>()};
        return read<const char*>();
    }

    const void* asPointer() const
    {
        return read<const void*>();
    }

    const fmtdetail::ArgInfo& info() const
    {
        return argInfo;
    }

    // The argument's own object, or its copy in a record
    const void* value() const
    {
        return address;
    }

private:
    template <typename T>
    T read() const
    {
        T result;
        memcpy(&result, address, sizeof(result));
        return result;
    }

    fmtdetail::ArgInfo argInfo {};
    const void* address = nullptr;
};

class FmtArgs
{
public:
    FmtArgs(const char* format, logdetail::Kind kind, const void* const* values, const fmtdetail::ArgInfo* infos,
            size_t count)
        : formatText(format), formatKind(kind), values(values), infos(infos), count(count)
    {
    }

    const char* formatString() const
    {
        return formatText;
    }

    logdetail::Kind kind() const
    {
        return formatKind;
    }

    size_t size() const
    {
        return count;
    }

    FmtArg operator[](size_t i) const
    {
        return FmtArg(infos[i], values[i]);
    }

    // The argument's own object, in the caller's frame
    const void* value(size_t i) const
    {
        return values[i];
    }

    std::string format() const;

    // vLOG's part: written into the calling thread's queue as LOG writes it, text copied
    void queue(uint8_t level) const;

private:
    const char* formatText;
    logdetail::Kind formatKind;
    const void* const* values;
    const fmtdetail::ArgInfo* infos;
    size_t count;
};

// LOG's line for the arguments: numbers and text copied into the record now, formatted on the logger thread
void vLOG(const FmtArgs& args);
// The same line with its level's name in front: "[WARN] order 7 rejected"
void vLOG(LogLevel level, const FmtArgs& args);

namespace fmtdetail
{

// One function formats every line, whatever its argument types, one printf conversion or {} field at a time
void formatList(std::string& out, const char* format, Kind kind, const FmtArg* args);

// The text an argument gives its line: under printf's %.Ns or %.*s a C string is read up to N chars at most
std::string_view lineText(const FmtArgs& args, size_t i);

// The arguments of one line as formatList reads them: on the stack when there are a few
class ArgList
{
public:
    explicit ArgList(size_t count) : onHeap(count > kOnStack ? count : 0) {}

    FmtArg* data()
    {
        return onHeap.empty() ? onStack : onHeap.data();
    }

private:
    static constexpr size_t kOnStack = 16;
    FmtArg onStack[kOnStack];
    std::vector<FmtArg> onHeap;
};

template <typename... D>
inline constexpr std::array<ArgInfo, sizeof...(D)> kInfos {argInfoOf<D>()...};

// One call's arguments in its caller's frame, as printf's are: numbers copied, anything else by reference
template <typename... D>
class Held
{
public:
    FORCEINLINE explicit Held(PassOf<D>... args) : held(args...)
    {
        std::apply([this](const auto&... value) {
            values = {static_cast<const void*>(&value)...};
        }, held);
    }

    FORCEINLINE FmtArgs args(const char* format, Kind kind) const
    {
        return FmtArgs(format, kind, values.data(), kInfos<D...>.data(), sizeof...(D));
    }

private:
    std::tuple<PassOf<D>...> held;
    std::array<const void*, sizeof...(D)> values {};
};

} // namespace fmtdetail

// Calls V(extra, FmtArgs) from a variadic function, as printf calls vprintf: fmtForward<&vlog>(level, format, args...)
template <auto V, typename E, typename... Args>
FORCEINLINE void fmtForward(E extra, FmtString<Args...> format, const Args&... args)
{
    const fmtdetail::Held<std::decay_t<const Args&>...> held(args...);
    V(extra, held.args(format.text, format.kind));
}

// The same with two leading arguments; a member function takes its object first: fmtForward<&C::vlog>(this, level, ...)
template <auto V, typename A, typename B, typename... Args>
FORCEINLINE void fmtForward(A a, B b, FmtString<Args...> format, const Args&... args)
{
    const fmtdetail::Held<std::decay_t<const Args&>...> held(args...);
    std::invoke(V, a, b, held.args(format.text, format.kind));
}
