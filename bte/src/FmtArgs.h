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

enum class TextKind : uint8_t { None, String, View, CString };

struct ArgInfo
{
    FmtType type;
    uint8_t size;
    TextKind text;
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

template <typename D>
consteval ArgInfo argInfoOf()
{
    if constexpr (std::is_same_v<D, bool>)
        return {FmtType::Bool, sizeof(D), TextKind::None};
    else if constexpr (std::is_same_v<D, char>)
        return {FmtType::Char, sizeof(D), TextKind::None};
    else if constexpr (std::is_enum_v<D>)
    {
        const FmtType type = std::is_signed_v<std::underlying_type_t<D>> ? FmtType::Int : FmtType::UInt;
        return {type, sizeof(D), TextKind::None};
    }
    else if constexpr (std::is_integral_v<D>)
        return {std::is_signed_v<D> ? FmtType::Int : FmtType::UInt, sizeof(D), TextKind::None};
    else if constexpr (std::is_floating_point_v<D>)
        return {FmtType::Float, sizeof(D), TextKind::None};
    else if constexpr (std::is_same_v<D, std::string>)
        return {FmtType::Text, 0, TextKind::String};
    else if constexpr (std::is_same_v<D, std::string_view>)
        return {FmtType::Text, 0, TextKind::View};
    else if constexpr (isCString<D>)
        return {FmtType::Text, 0, TextKind::CString};
    else if constexpr (byValue<D>)
        return {FmtType::Pointer, sizeof(D), TextKind::None};
    else
        return {FmtType::Other, 0, TextKind::None};
}

// What depends only on the argument types: one static Ops serves every call with the same types
struct Ops
{
    const ArgInfo* infos;
    size_t count;
    void (*queue)(const FmtArgs& args, uint8_t level);
    void (*format)(const FmtArgs& args, std::string& out);
};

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
    FmtArg(const fmtdetail::ArgInfo& info, const void* value) : info(info), value(value) {}

    FmtType type() const
    {
        return info.type;
    }

    // Bool, Char, Int and UInt
    int64_t asInt() const
    {
        if (info.type == FmtType::UInt)
            return static_cast<int64_t>(asUInt());
        switch (info.size)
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
        if (info.type != FmtType::UInt)
            return static_cast<uint64_t>(asInt());
        switch (info.size)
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
        if (info.size == sizeof(float))
            return read<float>();
        if (info.size == sizeof(double))
            return read<double>();
        return static_cast<double>(read<long double>());
    }

    std::string_view asText() const
    {
        if (info.text == fmtdetail::TextKind::String)
            return *static_cast<const std::string*>(value);
        if (info.text == fmtdetail::TextKind::View)
            return *static_cast<const std::string_view*>(value);
        return read<const char*>();
    }

    const void* asPointer() const
    {
        return read<const void*>();
    }

private:
    template <typename T>
    T read() const
    {
        T result;
        memcpy(&result, value, sizeof(result));
        return result;
    }

    const fmtdetail::ArgInfo& info;
    const void* value;
};

class FmtArgs
{
public:
    FmtArgs(const char* format, logdetail::Kind kind, const void* const* values, const fmtdetail::Ops& ops)
        : formatText(format), formatKind(kind), values(values), ops(ops)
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
        return ops.count;
    }

    FmtArg operator[](size_t i) const
    {
        return FmtArg(ops.infos[i], values[i]);
    }

    // The argument's own object, in the caller's frame
    const void* value(size_t i) const
    {
        return values[i];
    }

    std::string format() const
    {
        std::string out;
        ops.format(*this, out);
        return out;
    }

    // vLOG's part: written into the calling thread's queue as LOG writes it, text copied
    void queue(uint8_t level) const
    {
        ops.queue(*this, level);
    }

private:
    const char* formatText;
    logdetail::Kind formatKind;
    const void* const* values;
    const fmtdetail::Ops& ops;
};

// LOG's line for the arguments: numbers and text copied into the record now, formatted on the logger thread
void vLOG(const FmtArgs& args);
// The same line with its level's name in front: "[WARN] order 7 rejected"
void vLOG(LogLevel level, const FmtArgs& args);

namespace fmtdetail
{

// How a record stores an argument: text copied, pointers as const void*, anything else as it is
template <typename D>
using Stored = std::conditional_t<isText<D>, std::string_view,
                                  std::conditional_t<std::is_pointer_v<D> || std::is_same_v<D, std::nullptr_t>,
                                                     const void*, D>>;

template <typename T>
T readStored(logdetail::Reader& reader)
{
    if constexpr (std::is_same_v<T, std::string_view>)
        return reader.string();
    else
        return reader.scalar<T>();
}

template <typename D>
Stored<D> stored(const void* value)
{
    if constexpr (std::is_same_v<D, std::string>)
        return *static_cast<const std::string*>(value);
    else if constexpr (isCString<D>)
        return *static_cast<const D*>(value);
    else
        return static_cast<Stored<D>>(*static_cast<const D*>(value));
}

// What printf takes for a value: promoted numbers, a NUL-terminated text
template <typename T>
auto printfValue(const T& value)
{
    if constexpr (std::is_same_v<T, std::string_view>)
        return value.data();
    else if constexpr (std::is_same_v<T, std::string>)
        return value.c_str();
    else if constexpr (std::is_enum_v<T>)
        return +std::to_underlying(value);
    else if constexpr (std::is_same_v<T, float>)
        return static_cast<double>(value);
    else if constexpr (std::is_integral_v<T>)
        return +value;
    else
        return value;
}

inline void prefixLevel(std::string& out, uint8_t level)
{
    if (level != kNoLevel)
        out.insert(0, std::string("[") + logLevelName(static_cast<LogLevel>(level)) + "] ");
}

template <typename... D, size_t... I>
const unsigned char* replayRecord(const unsigned char* bytes, std::string& out, std::index_sequence<I...>)
{
    logdetail::Reader reader(bytes);
    const char* format = reader.scalar<const char*>();
    const Kind kind = static_cast<Kind>(reader.scalar<uint8_t>());
    const uint8_t level = reader.scalar<uint8_t>();
    std::tuple<Stored<D>...> values {readStored<Stored<D>>(reader)...};
    if (kind == Kind::Printf)
        logdetail::formatPrintf(out, format, printfValue(std::get<I>(values))...);
    else if (kind == Kind::Text)
        out.assign(format);
    else if constexpr ((hasFormatter<Stored<D>> && ...))
        logdetail::formatFmt(out, format, std::make_format_args(std::get<I>(values)...));
    prefixLevel(out, level);
    return reader.position();
}

// Formats a record on the logger thread
template <typename... D>
const unsigned char* replay(const unsigned char* bytes, std::string& out)
{
    return replayRecord<D...>(bytes, out, std::index_sequence_for<D...> {});
}

// What std::format takes for an argument in the caller's frame: pointers as const void*, objects by reference
template <typename D>
using FmtHeld = std::conditional_t<std::is_pointer_v<D> && !isCString<D>, const void*,
                                   std::conditional_t<byValue<D>, D, const D&>>;

// What printf takes for an argument in the caller's frame; a string_view's text is copied, as printf needs a NUL
template <typename D>
using PrintfHeld = std::conditional_t<std::is_same_v<D, std::string_view>, std::string, FmtHeld<D>>;

template <typename D>
PrintfHeld<D> printfHeld(const D& value)
{
    if constexpr (std::is_same_v<D, std::string_view>)
        return std::string(value);
    else
        return value;
}

// printf takes no custom type, so such a list is never printf's
template <typename... D>
void formatNow(std::string& out, const char* format, Kind kind, const D&... args)
{
    if constexpr (!(isOther<D> || ...))
    {
        if (kind == Kind::Printf)
        {
            logdetail::formatPrintf(out, format, printfValue(printfHeld(args))...);
            return;
        }
    }
    if (kind == Kind::Text)
        out.assign(format);
    else if constexpr ((hasFormatter<FmtHeld<D>> && ...))
    {
        std::tuple<FmtHeld<D>...> held {args...};
        std::apply([&](auto&... value) { logdetail::formatFmt(out, format, std::make_format_args(value...)); }, held);
    }
}

template <typename... D>
void format(const FmtArgs& args, std::string& out)
{
    [&]<size_t... I>(std::index_sequence<I...>) {
        formatNow<D...>(out, args.formatString(), args.kind(), *static_cast<const D*>(args.value(I))...);
    }(std::index_sequence_for<D...> {});
}

// An argument's value as a %.*s precision, read as its own type: a short, a char or an enum is promoted to an int
template <typename D>
long long integerOf(const void* value)
{
    if constexpr (std::is_integral_v<D> || std::is_enum_v<D>)
        return static_cast<long long>(*static_cast<const D*>(value));
    else
        return 0;
}

// A C string under %.Ns or %.*s is read up to N chars at most, as printf reads it, so it needs no terminator
template <typename D>
Stored<D> storedBounded(const void* value, logdetail::ArgUse use, long long precision)
{
    if constexpr (isCString<D>)
        return logdetail::textView(*static_cast<const D*>(value), use.limit == -2 ? precision : use.limit);
    else
        return stored<D>(value);
}

template <typename... D, size_t... I>
void queueRecord(const FmtArgs& args, uint8_t level, std::index_sequence<I...>)
{
    static constexpr logdetail::Site site {&replay<D...>};
    if constexpr ((isCString<D> || ...))
    {
        if (args.kind() == Kind::Printf)
        {
            const auto uses = logdetail::printfArgUses<sizeof...(D)>(args.formatString());
            // The value before each argument, the precision of a %.*s
            const std::array<long long, sizeof...(D) + 1> before {0, integerOf<D>(args.value(I))...};
            logdetail::recordFields<false>(site, args.formatString(), static_cast<uint8_t>(args.kind()), level,
                                           storedBounded<D>(args.value(I), uses[I], before[I])...);
            return;
        }
    }
    logdetail::recordFields<false>(site, args.formatString(), static_cast<uint8_t>(args.kind()), level,
                                   stored<D>(args.value(I))...);
}

// A custom type can be read only now, on the caller's thread, so such a line is formatted here, as LOG does it
template <typename... D>
void queue(const FmtArgs& args, uint8_t level)
{
    if constexpr (kLogMode == 0)
        return;
    else if constexpr ((isOther<D> || ...))
    {
        std::string text = args.format();
        prefixLevel(text, level);
        (LOG)(text);
    }
    else
        queueRecord<D...>(args, level, std::index_sequence_for<D...> {});
}

template <typename... D>
inline constexpr std::array<ArgInfo, sizeof...(D)> kInfos {argInfoOf<D>()...};

template <typename... D>
inline constexpr Ops kOps {kInfos<D...>.data(), sizeof...(D), &queue<D...>, &format<D...>};

// One copy per argument-type list builds the FmtArgs, so a call site only passes its values on, as to printf
template <auto V, typename E, typename... D>
NOINLINE void forward(E extra, const char* format, Kind kind, PassOf<D>... args)
{
    const std::array<const void*, sizeof...(D)> values {static_cast<const void*>(&args)...};
    V(extra, FmtArgs(format, kind, values.data(), kOps<D...>));
}

template <auto V, typename A, typename B, typename... D>
NOINLINE void forward2(A a, B b, const char* format, Kind kind, PassOf<D>... args)
{
    const std::array<const void*, sizeof...(D)> values {static_cast<const void*>(&args)...};
    std::invoke(V, a, b, FmtArgs(format, kind, values.data(), kOps<D...>));
}

} // namespace fmtdetail

// Calls V(extra, FmtArgs) from a variadic function, as printf calls vprintf: fmtForward<&vlog>(level, format, args...)
template <auto V, typename E, typename... Args>
FORCEINLINE void fmtForward(E extra, FmtString<Args...> format, const Args&... args)
{
    fmtdetail::forward<V, E, std::decay_t<const Args&>...>(extra, format.text, format.kind, args...);
}

// The same with two leading arguments; a member function takes its object first: fmtForward<&C::vlog>(this, level, ...)
template <auto V, typename A, typename B, typename... Args>
FORCEINLINE void fmtForward(A a, B b, FmtString<Args...> format, const Args&... args)
{
    fmtdetail::forward2<V, A, B, std::decay_t<const Args&>...>(a, b, format.text, format.kind, args...);
}
