#pragma once
// What LOG writes and the logger thread reads, without the LOG macro, which log.h adds: abseil's log.h has its own
#include "FormatBase.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#if defined(_MSC_VER) && !defined(__clang__) && (defined(_M_X64) || defined(_M_IX86))
extern "C" unsigned __int64 __rdtsc();
extern "C" void _m_prefetchw(volatile const void*);
#pragma intrinsic(__rdtsc)
#pragma intrinsic(_m_prefetchw)
#elif defined(_MSC_VER) && defined(_M_ARM64) && !defined(__aarch64__)
#include <intrin.h>
#endif

void LOG(std::string_view text);

namespace logdetail
{

// The format as a template argument
template <size_t N>
struct FixedString
{
    char data[N] {};

    consteval FixedString(const char (&text)[N])
    {
        for (size_t i = 0; i < N; ++i)
            data[i] = text[i];
    }

    constexpr std::string_view view() const
    {
        return std::string_view(data, N - 1);
    }
};

enum class Kind { Text, Printf, Fmt, Mixed };

constexpr bool isDigit(char c)
{
    return c >= '0' && c <= '9';
}

constexpr bool isPrintfFlag(char c)
{
    return c == '-' || c == '+' || c == ' ' || c == '#' || c == '0';
}

constexpr bool isLengthModifier(char c)
{
    return c == 'h' || c == 'l' || c == 'z' || c == 'j' || c == 't' || c == 'L';
}

struct PrintfSpec
{
    size_t length = 0; // 0: no conversion starts here
    char modifier[3] {};
    char conversion = 0;
    int starArguments = 0; // each '*' width or precision takes one int argument
    bool starPrecision = false;
    int precision = -1;
};

constexpr PrintfSpec parsePrintf(std::string_view text, size_t i)
{
    PrintfSpec spec;
    size_t j = i + 1;
    while (j < text.size() && isPrintfFlag(text[j]))
        ++j;
    if (j < text.size() && text[j] == '*')
    {
        ++spec.starArguments;
        ++j;
    }
    while (j < text.size() && isDigit(text[j]))
        ++j;
    if (j < text.size() && text[j] == '.')
    {
        ++j;
        if (j < text.size() && text[j] == '*')
        {
            ++spec.starArguments;
            spec.starPrecision = true;
            ++j;
        }
        else
        {
            spec.precision = 0;
            for (; j < text.size() && isDigit(text[j]); ++j)
                spec.precision = spec.precision * 10 + (text[j] - '0');
        }
    }
    size_t m = 0;
    while (j < text.size() && m < 2 && isLengthModifier(text[j]))
        spec.modifier[m++] = text[j++];
    if (j >= text.size() || std::string_view("diouxXcspfFeEgGaAn").find(text[j]) == std::string_view::npos)
        return {};
    spec.conversion = text[j];
    spec.length = j + 1 - i;
    return spec;
}

// Length of a std::format field starting at text[i], or 0 if it isn't one ({"a":1}, {min:%d})
constexpr size_t fmtFieldLength(std::string_view text, size_t i)
{
    size_t j = i + 1;
    while (j < text.size() && isDigit(text[j]))
        ++j;
    if (j < text.size() && text[j] == ':')
    {
        int depth = 0;
        for (++j; j < text.size(); ++j)
        {
            if (text[j] == '{')
            {
                ++depth;
            }
            else if (text[j] == '}')
            {
                if (depth == 0)
                    break;
                --depth;
            }
        }
    }
    if (j >= text.size() || text[j] != '}')
        return 0;
    return j + 1 - i;
}

consteval Kind detect(std::string_view text)
{
    bool hasPrintf = false;
    bool hasFmt = false;
    for (size_t i = 0; i < text.size(); ++i)
    {
        if (text[i] == '%' && i + 1 < text.size() && text[i + 1] == '%')
        {
            hasPrintf = true;
            ++i;
        }
        else if (text[i] == '%' && parsePrintf(text, i).length != 0)
        {
            hasPrintf = true;
            i += parsePrintf(text, i).length - 1;
        }
        else if ((text[i] == '{' || text[i] == '}') && i + 1 < text.size() && text[i + 1] == text[i])
        {
            hasFmt = true;
            ++i;
        }
        else if (text[i] == '{' && fmtFieldLength(text, i) != 0)
        {
            hasFmt = true;
            i += fmtFieldLength(text, i) - 1;
        }
    }
    if (hasPrintf && hasFmt)
        return Kind::Mixed;
    if (hasPrintf)
        return Kind::Printf;
    return hasFmt ? Kind::Fmt : Kind::Text;
}

template <typename T>
using Bare = std::remove_cvref_t<T>;

// Text arguments: their bytes are copied at the call
template <typename D>
constexpr bool isString = std::is_same_v<D, std::string> || std::is_same_v<D, std::string_view>
                          || std::is_same_v<D, const char*> || std::is_same_v<D, char*>
                          || (std::is_array_v<D> && std::is_same_v<std::remove_cv_t<std::remove_extent_t<D>>, char>);

template <typename D>
constexpr bool isStringPointer = std::is_same_v<D, const char*> || std::is_same_v<D, char*> || std::is_array_v<D>;

template <typename D>
constexpr bool isPointer = (std::is_pointer_v<D> && !isString<D>) || std::is_same_v<D, std::nullptr_t>;

// Copied by value and formatted later
template <typename D>
constexpr bool isScalar = std::is_arithmetic_v<D> || std::is_enum_v<D> || isPointer<D>;

template <typename D>
constexpr bool isCharArray = std::is_array_v<D> && std::is_same_v<std::remove_cv_t<std::remove_extent_t<D>>, char>;

// An argument spelled as a string literal (isLiteralSpelling), kept by its address: it lives as long as the program
struct LiteralText
{
    const char* text;
    size_t length;

    bool operator==(const LiteralText&) const = default;
};

// A C string argument as the call site has it: its length is taken in the record's one out-of-line call
struct CText
{
    const char* text;
    long long limit;
};

// A std::string argument by its address: its text is read in that one call too, so the call site has no test of its own
struct StringText
{
    const std::string* text;
    long long limit;
};

// A string literal or adjacent ones and nothing else: a leading quote can also start an expression giving a local array
consteval bool isLiteralSpelling(std::string_view text)
{
    bool literal = false;
    for (size_t i = 0;; ++i)
    {
        while (i < text.size() && text[i] == ' ')
            ++i;
        if (i == text.size())
            return literal;
        if (text[i] != '"')
            return false;
        for (++i; i < text.size() && text[i] != '"'; ++i)
        {
            if (text[i] == '\\')
                ++i;
        }
        if (i >= text.size())
            return false;
        literal = true;
    }
}

// The arguments a LOG's argument list spells as string literals: bit i for argument i, and how many the list shows
struct LiteralArgs
{
    uint32_t mask = 0;
    uint32_t count = 0;

    constexpr bool operator==(const LiteralArgs&) const = default;
};

// From the text of the argument list; a template argument of its own, so LOGs that differ only in that text share code
consteval LiteralArgs literalArgs(std::string_view text)
{
    LiteralArgs literal;
    size_t pieceBegin = 0;
    int depth = 0;
    for (size_t i = 0; i <= text.size(); ++i)
    {
        const char c = i < text.size() ? text[i] : ',';
        // A raw string's quotes and commas are its text, not the list's: every argument is then copied
        if (c == '"' && i > 0 && text[i - 1] == 'R')
            return {};
        if (c == '"' || c == '\'')
        {
            for (++i; i < text.size() && text[i] != c; ++i)
            {
                if (text[i] == '\\')
                    ++i;
            }
            if (i >= text.size())
                return {};
        }
        else if (c == '(' || c == '[' || c == '{')
            ++depth;
        else if (c == ')' || c == ']' || c == '}')
            --depth;
        else if (c == ',' && depth == 0)
        {
            if (literal.count < 32 && isLiteralSpelling(text.substr(pieceBegin, i - pieceBegin)))
                literal.mask |= uint32_t {1} << literal.count;
            ++literal.count;
            pieceBegin = i + 1;
        }
    }
    // With no literal the count says nothing: one value for every such list
    return literal.mask != 0 ? literal : LiteralArgs {};
}

// A template's commas split the list too: it then shows another count than the LOG has arguments, and none is a literal
template <LiteralArgs L, size_t N>
consteval std::array<bool, N> quotedArgs()
{
    std::array<bool, N> quoted {};
    for (size_t i = 0; i < N && L.count == N; ++i)
        quoted[i] = (L.mask >> i & 1) != 0;
    return quoted;
}

// The type printf receives through `...`, after default promotions
template <typename D>
auto printfStoredType()
{
    if constexpr (std::is_enum_v<D>)
        return decltype(+std::declval<std::underlying_type_t<D>>()) {};
    else if constexpr (std::is_same_v<D, float>)
        return double {};
    else if constexpr (std::is_floating_point_v<D>)
        return D {};
    else if constexpr (std::is_integral_v<D>)
        return decltype(+std::declval<D>()) {};
    else
        return static_cast<const void*>(nullptr);
}

template <typename D>
using PrintfStored = decltype(printfStoredType<D>());

// fmt keeps the exact type; pointers become const void*
template <typename D>
using FmtStored = std::conditional_t<isPointer<D>, const void*, D>;

template <Kind K, typename D>
using Stored = std::conditional_t<K == Kind::Printf, PrintfStored<D>, FmtStored<D>>;

// Integer type after promotion, matched exactly like GCC's check (%ld needs a long)
enum class IntType { None, Int, UInt, Long, ULong, LongLong, ULongLong };

template <typename P>
consteval IntType intType()
{
    if constexpr (std::is_same_v<P, int>)
        return IntType::Int;
    else if constexpr (std::is_same_v<P, unsigned>)
        return IntType::UInt;
    else if constexpr (std::is_same_v<P, long>)
        return IntType::Long;
    else if constexpr (std::is_same_v<P, unsigned long>)
        return IntType::ULong;
    else if constexpr (std::is_same_v<P, long long>)
        return IntType::LongLong;
    else if constexpr (std::is_same_v<P, unsigned long long>)
        return IntType::ULongLong;
    else
        return IntType::None;
}

struct ArgInfo
{
    bool integral = false;
    bool floating = false;
    bool longDouble = false;
    bool string = false;
    bool stringPointer = false;
    bool pointer = false;
    IntType intType = IntType::None;
};

template <typename T>
consteval ArgInfo argInfo()
{
    using D = Bare<T>;
    ArgInfo info;
    if constexpr (isString<D>)
    {
        info.string = true;
        info.stringPointer = isStringPointer<D>;
    }
    else if constexpr (isPointer<D>)
    {
        info.pointer = true;
    }
    else if constexpr (std::is_floating_point_v<D>)
    {
        info.floating = true;
        info.longDouble = std::is_same_v<D, long double>;
    }
    else if constexpr (std::is_integral_v<D> || std::is_enum_v<D>)
    {
        info.integral = true;
        info.intType = intType<PrintfStored<D>>();
    }
    return info;
}

consteval bool integerMatches(std::string_view modifier, IntType type)
{
    if (modifier.empty() || modifier == "h" || modifier == "hh")
        return type == IntType::Int || type == IntType::UInt;
    if (modifier == "l")
        return type == IntType::Long || type == IntType::ULong;
    if (modifier == "ll")
        return type == IntType::LongLong || type == IntType::ULongLong;
    if (modifier == "z")
        return type == intType<size_t>() || type == intType<std::make_signed_t<size_t>>();
    if (modifier == "j")
        return type == intType<intmax_t>() || type == intType<uintmax_t>();
    if (modifier == "t")
        return type == intType<ptrdiff_t>() || type == intType<std::make_unsigned_t<ptrdiff_t>>();
    return false;
}

enum class PrintfCheck
{
    Ok,
    MoreConversionsThanArguments,
    MoreArgumentsThanConversions,
    PercentN,
    Mismatch,
    LonePercent
};

consteval bool matches(const PrintfSpec& spec, const ArgInfo& arg)
{
    const std::string_view modifier(spec.modifier);
    switch (spec.conversion)
    {
    case 'd': case 'i': case 'o': case 'u': case 'x': case 'X':
        return arg.integral && integerMatches(modifier, arg.intType);
    case 'c':
        return arg.integral && modifier.empty() && integerMatches(modifier, arg.intType);
    case 's':
        return arg.string && modifier.empty();
    case 'p':
        return (arg.pointer || arg.stringPointer) && modifier.empty();
    default:
        return arg.floating && arg.longDouble == (modifier == "L");
    }
}

template <typename... Args>
consteval PrintfCheck checkPrintf(std::string_view text)
{
    constexpr std::array<ArgInfo, sizeof...(Args)> args {argInfo<Args>()...};
    size_t next = 0;
    for (size_t i = 0; i < text.size(); ++i)
    {
        if (text[i] != '%')
            continue;
        if (i + 1 < text.size() && text[i + 1] == '%')
        {
            ++i;
            continue;
        }
        const PrintfSpec spec = parsePrintf(text, i);
        // glibc's vsnprintf fails on it, and the line is written empty
        if (spec.length == 0)
            return PrintfCheck::LonePercent;
        i += spec.length - 1;
        for (int star = 0; star < spec.starArguments; ++star)
        {
            if (next >= args.size())
                return PrintfCheck::MoreConversionsThanArguments;
            if (!args[next].integral || args[next].intType != IntType::Int)
                return PrintfCheck::Mismatch;
            ++next;
        }
        if (spec.conversion == 'n')
            return PrintfCheck::PercentN;
        if (next >= args.size())
            return PrintfCheck::MoreConversionsThanArguments;
        if (!matches(spec, args[next++]))
            return PrintfCheck::Mismatch;
    }
    return next == args.size() ? PrintfCheck::Ok : PrintfCheck::MoreArgumentsThanConversions;
}

// %p with a string pointer logs the address; %.Ns and %.*s read at most N chars
struct ArgUse
{
    bool pointerValue = false;
    int limit = -1; // -1: no limit, -2: the previous int argument
};

template <size_t N>
constexpr std::array<ArgUse, N> printfArgUses(std::string_view text)
{
    std::array<ArgUse, N> uses {};
    size_t next = 0;
    for (size_t i = 0; i < text.size(); ++i)
    {
        if (text[i] != '%')
            continue;
        if (i + 1 < text.size() && text[i + 1] == '%')
        {
            ++i;
            continue;
        }
        const PrintfSpec spec = parsePrintf(text, i);
        if (spec.length == 0)
            continue;
        i += spec.length - 1;
        next += static_cast<size_t>(spec.starArguments);
        if (next >= N)
            break;
        if (spec.conversion == 'p')
            uses[next].pointerValue = true;
        else if (spec.conversion == 's')
            uses[next].limit = spec.starPrecision ? -2 : spec.precision;
        ++next;
    }
    return uses;
}

template <Kind K, size_t N>
consteval std::array<ArgUse, N> argUses(std::string_view text)
{
    if constexpr (K == Kind::Printf)
        return printfArgUses<N>(text);
    else
        return std::array<ArgUse, N> {};
}

// Format checks done at compile time
template <FixedString S, typename... Args>
consteval Kind checkedKind()
{
    constexpr Kind kind = detect(S.view());
    static_assert(kind != Kind::Mixed, "the format string mixes printf conversions and fmt replacement fields");
    static_assert(kind != Kind::Text, "arguments given to a format string with no placeholders");
    if constexpr (kind == Kind::Printf)
    {
        constexpr PrintfCheck check = checkPrintf<Args...>(S.view());
        static_assert(check != PrintfCheck::MoreConversionsThanArguments, "printf: more conversions than arguments");
        static_assert(check != PrintfCheck::MoreArgumentsThanConversions, "printf: more arguments than conversions");
        static_assert(check != PrintfCheck::PercentN, "printf: %n is not allowed");
        static_assert(check != PrintfCheck::Mismatch, "printf: an argument does not match its conversion");
        static_assert(check != PrintfCheck::LonePercent,
                      "printf: a % starts no conversion; write %% for a percent sign");
    }
    return kind;
}

class Reader
{
public:
    explicit Reader(const unsigned char* buffer) : next(buffer) {}

    template <typename T>
    T scalar()
    {
        T value;
        memcpy(&value, next, sizeof(value));
        next += sizeof(value);
        return value;
    }

    // Points into the record, where a NUL follows it
    std::string_view string()
    {
        const uint32_t length = scalar<uint32_t>();
        const std::string_view text(reinterpret_cast<const char*>(next), length);
        next += length + 1;
        return text;
    }

    const unsigned char* position() const
    {
        return next;
    }

private:
    const unsigned char* next;
};

template <typename D>
const char* textPointer(const D& value)
{
    if constexpr (std::is_array_v<D>)
        return value;
    else if constexpr (std::is_pointer_v<D>)
        return value;
    else
        return value.data();
}

// Reads at most `limit` chars, so the buffer needs no terminator
template <typename D>
std::string_view textView(const D& value, long long limit)
{
    if constexpr (std::is_array_v<D>)
    {
        const size_t extent = std::extent_v<D>;
        const size_t bound = limit >= 0 && static_cast<size_t>(limit) < extent ? static_cast<size_t>(limit) : extent;
        return std::string_view(value, strnlen(value, bound));
    }
    else if constexpr (std::is_pointer_v<D>)
    {
        if (limit >= 0)
            return std::string_view(value, strnlen(value, static_cast<size_t>(limit)));
        return std::string_view(value);
    }
    else
    {
        const std::string_view text(value);
        return limit >= 0 ? text.substr(0, static_cast<size_t>(limit)) : text;
    }
}

// A char array is read up to its end at most, so it needs no terminator
template <typename D>
constexpr long long textBound(long long limit)
{
    constexpr long long extent = static_cast<long long>(std::extent_v<D>);
    return limit >= 0 && limit < extent ? limit : extent;
}

inline std::string_view textOf(CText value)
{
    return textView(value.text, value.limit);
}

inline std::string_view textOf(StringText value)
{
    return textView(*value.text, value.limit);
}

template <typename F>
FORCEINLINE F textOf(F value)
{
    return value;
}

// A field whose text is copied: its record is written in one out-of-line call
template <typename F>
constexpr bool isText =
    std::is_same_v<F, std::string_view> || std::is_same_v<F, CText> || std::is_same_v<F, StringText>;

// What a record stores for an argument: a scalar, a literal's address, or a string's text
template <Kind K, ArgUse U, bool Quoted, typename T>
FORCEINLINE auto field(const T& value, long long precision)
{
    using D = Bare<T>;
    if constexpr (isString<D> && U.pointerValue)
        return static_cast<const void*>(textPointer(value));
    else if constexpr (Quoted && isCharArray<D>)
        return LiteralText {value, std::extent_v<D> - 1};
    else if constexpr (isCharArray<D>)
        return CText {value, textBound<D>(U.limit == -2 ? precision : U.limit)};
    else if constexpr (isString<D> && std::is_pointer_v<D>)
        return CText {value, U.limit == -2 ? precision : U.limit};
    else if constexpr (std::is_same_v<D, std::string>)
        return StringText {&value, U.limit == -2 ? precision : U.limit};
    else if constexpr (isString<D>)
        return textView(value, U.limit == -2 ? precision : U.limit);
    else
        return static_cast<Stored<K, D>>(value);
}

// %.*s takes its precision from the int argument before the string
template <size_t I, typename... Args>
FORCEINLINE long long previousInteger(const Args&... args)
{
    if constexpr (I == 0)
        return -1;
    else if constexpr (std::is_integral_v<Bare<std::tuple_element_t<I - 1, std::tuple<Args...>>>> ||
                       std::is_enum_v<Bare<std::tuple_element_t<I - 1, std::tuple<Args...>>>>)
        return static_cast<long long>(std::get<I - 1>(std::tie(args...)));
    else
        return -1;
}

template <Kind K, ArgUse U, bool Quoted, typename D>
auto unpack(Reader& reader)
{
    if constexpr (isString<D> && U.pointerValue)
        return reader.scalar<const void*>();
    else if constexpr (Quoted && isCharArray<D> && K == Kind::Printf)
        return reader.scalar<LiteralText>().text;
    else if constexpr (Quoted && isCharArray<D>)
        return std::string_view(reader.scalar<LiteralText>().text); // a C string, as a copied char array formats
    else if constexpr (isString<D> && K == Kind::Printf)
        return reader.string().data();
    else if constexpr (isString<D>)
        return reader.string();
    else
        return reader.scalar<Stored<K, D>>();
}

// Text in the caller's buffer, so a crash handler builds a line without the allocator; what does not fit is dropped
struct BoundedText
{
    char* data;
    size_t capacity;
    size_t size = 0;
    bool cut = false;

    BoundedText& operator+=(std::string_view text)
    {
        const size_t count = (std::min)(text.size(), capacity - size);
        memcpy(data + size, text.data(), count);
        size += count;
        cut = cut || count < text.size();
        return *this;
    }

    BoundedText& operator+=(char c)
    {
        if (size < capacity)
            data[size++] = c;
        else
            cut = true;
        return *this;
    }

    // A cut text ends in "...", so a reader knows it is not whole
    void markCut()
    {
        if (!cut || capacity < 3)
            return;
        size = capacity;
        memcpy(data + size - 3, "...", 3);
    }

    std::string_view view() const
    {
        return {data, size};
    }
};

void formatPrintf(std::string& out, const char* format, ...);
void appendQuoted(std::string& out, std::string_view text);
void appendQuoted(BoundedText& out, std::string_view text);

// Formats a record's arguments on the logger thread and returns where they end
using FormatFn = const unsigned char* (*)(const unsigned char* bytes, std::string& out);

// One static Site per format, literal arguments, argument types and LOG or LLOG; its address identifies them
struct Site
{
    FormatFn format;
    const char* text = nullptr; // the format, which a crash writes for a pending repeat count without formatting it
};

// The record's arguments as the formatting takes them; braced init evaluates left to right
template <Kind K, FixedString S, LiteralArgs L, typename... D, size_t... I>
auto unpackAll(Reader& reader, std::index_sequence<I...>)
{
    constexpr std::array<ArgUse, sizeof...(D)> uses = argUses<K, sizeof...(D)>(S.view());
    constexpr std::array<bool, sizeof...(D)> quoted = quotedArgs<L, sizeof...(D)>();
    return std::tuple<decltype(unpack<K, uses[I], quoted[I], D>(reader))...> {
        unpack<K, uses[I], quoted[I], D>(reader)...};
}

template <FixedString S, LiteralArgs L, typename... D>
const unsigned char* replayPrintf(const unsigned char* bytes, std::string& out)
{
    Reader reader(bytes);
    auto values = unpackAll<Kind::Printf, S, L, D...>(reader, std::index_sequence_for<D...> {});
    std::apply([&](auto... value) {
        formatPrintf(out, S.data, value...);
    }, values);
    return reader.position();
}

// A record: the timestamp, its Site's address with low bit set, if counted its repeats and the last one's time, args
constexpr size_t kRecordHeader = (kLogRepeatCheck ? 4 : 2) * sizeof(uint64_t);

// The last record of a thread that has none, or whose queue the logger's end closed: its tag 0 is no record's tag
alignas(uint64_t) inline constinit unsigned char kNoRecord[kRecordHeader] {};

// The calling thread's queue as LOG writes it; AsyncLog.cpp keeps Quill's view of the queue in step with it
struct Writer
{
    // Where the next record goes, with room after it for the largest record of numbers; null: no such room
    unsigned char* next {nullptr};
    // A record of numbers ending past it calls into AsyncLog.cpp; null with next null, and set from the logger's end
    std::atomic<unsigned char*> safeEnd {nullptr};
    unsigned char* storage;
    size_t mask;
    size_t position;
    std::atomic<size_t> limit; // the logger's end sets it from another thread
    std::atomic<size_t>* published;
    std::atomic<unsigned char*> last {kNoRecord}; // for the repeat check; the logger's end sets it to kNoRecord
    size_t builtSize {0}; // the ring size of the last record that was built before its place was known, as vLOG's are
};

// What a thread's tWriter points at until its first LOG; it never has room
inline constinit Writer kNoWriter {};

// Defined in the header: MSVC checks an extern thread_local's initialization on every use
inline constinit thread_local Writer* tWriter = &kNoWriter;

// The count's thread adds to it with a plain load and store, as only it writes it; AsyncLog.cpp says how it is written
FORCEINLINE uint64_t* repeatCountOf(const unsigned char* record)
{
    return reinterpret_cast<uint64_t*>(const_cast<unsigned char*>(record) + 2 * sizeof(uint64_t));
}

// Written by a repeat only: read it only after a count other than 0
FORCEINLINE uint64_t* repeatTimeOf(const unsigned char* record)
{
    return reinterpret_cast<uint64_t*>(const_cast<unsigned char*>(record) + 3 * sizeof(uint64_t));
}

// The count and the time are read and written only by the two functions below once the record is queued: its thread and
// the logger thread both use them. MSVC makes atomic_ref's store three instructions. On x64 it documents a volatile
// read as acquire and a volatile write as release, unless /volatile:iso is given, and makes each one instruction.
#if defined(_MSC_VER) && !defined(__clang__) && defined(_M_X64) && !defined(_ISO_VOLATILE)
#define LOG_VOLATILE_IS_ATOMIC 1
#else
#define LOG_VOLATILE_IS_ATOMIC 0
#endif

FORCEINLINE uint64_t loadShared(uint64_t* value, [[maybe_unused]] std::memory_order order)
{
#if LOG_VOLATILE_IS_ATOMIC
    return *static_cast<volatile uint64_t*>(value);
#elif defined(__cpp_lib_atomic_ref)
    return std::atomic_ref<uint64_t>(*value).load(order);
#else
    return __atomic_load_n(value, static_cast<int>(order));
#endif
}

FORCEINLINE void storeShared(uint64_t* value, uint64_t stored, [[maybe_unused]] std::memory_order order)
{
#if LOG_VOLATILE_IS_ATOMIC
    *static_cast<volatile uint64_t*>(value) = stored;
#elif defined(__cpp_lib_atomic_ref)
    std::atomic_ref<uint64_t>(*value).store(stored, order);
#else
    __atomic_store_n(value, stored, static_cast<int>(order));
#endif
}

// Acquired: a count read covers the time its last repeat stored
FORCEINLINE uint64_t repeatCount(const unsigned char* record)
{
    // Without the repeat check nothing writes the count
    if constexpr (!kLogRepeatCheck)
        return 0;
    return loadShared(repeatCountOf(record), std::memory_order_acquire);
}

// The counter's value at the last repeat counted when repeatCount read the count, or at a later one
FORCEINLINE uint64_t repeatTime(const unsigned char* record)
{
    return loadShared(repeatTimeOf(record), std::memory_order_relaxed);
}

// The time first, then the count with a release store, so that a reader of the count finds the time of its repeat
FORCEINLINE void addRepeat(unsigned char* record, uint64_t time)
{
    storeShared(repeatTimeOf(record), time, std::memory_order_relaxed);
    const uint64_t count = loadShared(repeatCountOf(record), std::memory_order_relaxed);
    storeShared(repeatCountOf(record), count + 1, std::memory_order_release);
}

// Quill rounds each record's room in its ring up to a multiple of this; AsyncLog.cpp fails the build if it does not
constexpr size_t kRecordAlign = 8;

// The room a record takes in Quill's ring; a constant for a record without text
constexpr size_t ringSize(size_t size)
{
    return (size + kRecordAlign - 1) & ~(kRecordAlign - 1);
}

FORCEINLINE uint64_t recordTag(const Site& site)
{
    // + rather than |, the same for a Site's even address: MSVC then folds it into the address's own lea
    return reinterpret_cast<uintptr_t>(&site) + 1;
}

FORCEINLINE const Site& siteOf(uint64_t tag)
{
    return *reinterpret_cast<const Site*>(static_cast<uintptr_t>(tag - 1));
}

// The CPU's counter, which the tsc clock of time_tsc.cpp reads too and converts to a time
FORCEINLINE uint64_t timestamp()
{
#if defined(_MSC_VER) && !defined(__clang__) && (defined(_M_X64) || defined(_M_IX86))
    return __rdtsc();
#elif defined(__x86_64__) || defined(__i386__)
    return __builtin_ia32_rdtsc();
#elif defined(__aarch64__)
    uint64_t value;
    __asm__ volatile("mrs %0, cntvct_el0" : "=r"(value));
    return value;
#elif defined(_MSC_VER) && defined(_M_ARM64)
    // CNTVCT_EL0, as above: MSVC has no GCC-style asm
    return static_cast<uint64_t>(_ReadStatusReg(ARM64_SYSREG(3, 3, 14, 0, 2)));
#else
#error LOG needs the CPU counter that the tsc clock reads: time_tsc.cpp reads one on x86 and ARM64 only
#endif
}

FORCEINLINE void prefetchForWrite(const unsigned char* at)
{
#if defined(_MSC_VER) && !defined(__clang__) && (defined(_M_X64) || defined(_M_IX86))
    _m_prefetchw(at);
#elif defined(_MSC_VER) && !defined(__clang__) && defined(_M_ARM64)
    __prefetch2(at, 0x10); // 0x10: prefetch for writing, as __builtin_prefetch(at, 1)
#else
    __builtin_prefetch(at, 1);
#endif
}

FORCEINLINE size_t fieldSize(std::string_view text)
{
    return sizeof(uint32_t) + text.size() + 1;
}

template <typename T>
constexpr size_t fieldSize(T)
{
    return sizeof(T);
}

FORCEINLINE unsigned char* put(unsigned char* at, std::string_view text)
{
    const uint32_t length = static_cast<uint32_t>(text.size());
    memcpy(at, &length, sizeof(length));
    // Not memcpy: an empty std::string_view's data() may be null, which memcpy may not be given even for 0 bytes
    std::copy_n(text.data(), text.size(), at + sizeof(length));
    at[sizeof(length) + text.size()] = 0;
    return at + fieldSize(text);
}

template <typename T>
FORCEINLINE unsigned char* put(unsigned char* at, T value)
{
    memcpy(at, &value, sizeof(value));
    return at + sizeof(value);
}

// Floating values compare by their bits, as they print: -0.0 is not 0.0, a NaN repeats
template <typename T>
FORCEINLINE auto comparable(T value)
{
    if constexpr (std::is_floating_point_v<T> && (sizeof(T) == sizeof(uint32_t) || sizeof(T) == sizeof(uint64_t)))
    {
        std::conditional_t<sizeof(T) == sizeof(uint32_t), uint32_t, uint64_t> bits;
        memcpy(&bits, &value, sizeof(bits));
        return bits;
    }
    else
        return value;
}

FORCEINLINE bool same(const unsigned char*& at, std::string_view text)
{
    uint32_t length;
    memcpy(&length, at, sizeof(length));
    const bool equal = length == text.size() && memcmp(at + sizeof(length), text.data(), text.size()) == 0;
    at += fieldSize(text);
    return equal;
}

template <typename T>
FORCEINLINE bool same(const unsigned char*& at, T value)
{
    T previous;
    memcpy(&previous, at, sizeof(previous));
    at += sizeof(previous);
    return comparable(previous) == comparable(value);
}

template <typename... F>
FORCEINLINE void writeRecord(unsigned char* at, uint64_t time, uint64_t tag, F... fields)
{
    const uint64_t repeats = 0;
    memcpy(at, &time, sizeof(time));
    memcpy(at + sizeof(time), &tag, sizeof(tag));
    if constexpr (kLogRepeatCheck)
        memcpy(at + 2 * sizeof(uint64_t), &repeats, sizeof(repeats));
    at += kRecordHeader;
    ((at = put(at, fields)), ...);
}

template <typename... F>
FORCEINLINE bool sameRecord(const unsigned char* record, uint64_t tag, F... fields)
{
    uint64_t previousTag;
    memcpy(&previousTag, record + sizeof(uint64_t), sizeof(previousTag));
    const unsigned char* at = record + kRecordHeader;
    return previousTag == tag && (same(at, fields) && ...);
}

// Acquired: the logger's end takes the room, then clears the last record, so a LOG finding it cleared finds no room
FORCEINLINE unsigned char* lastRecord(const Writer& writer)
{
    return writer.last.load(std::memory_order_acquire);
}

// Signed: a LOG that raced the logger's end leaves position past limit, and then nothing fits
FORCEINLINE bool fits(const Writer& writer, size_t size)
{
    const size_t room = writer.limit.load(std::memory_order_relaxed) - writer.position;
    return static_cast<ptrdiff_t>(room) >= static_cast<ptrdiff_t>(ringSize(size));
}

FORCEINLINE void publish(Writer& writer, size_t size)
{
    const size_t position = writer.position + ringSize(size);
    writer.position = position;
    writer.published->store(position, std::memory_order_release);
    // Prefetches for writing the cache line a page ahead, so the LOGs after a pause do not stall on their cache lines
    prefetchForWrite(writer.storage + ((position + 4096) & writer.mask));
}

FIRST_LOG_CODE unsigned char* reserve(size_t size); // asks Quill for room; null: the record is written synchronously
void writeSync(const unsigned char* record);
FIRST_LOG_CODE unsigned char* reserveRecord(size_t size); // room in the ring, waited for; null: written synchronously
FIRST_LOG_CODE void placeBuilt(unsigned char* at, size_t size); // a record written in the room reserveRecord gave
void submitText(std::string_view text);
void flushLog();

// A LOG record built on the stack: a thread's first, or one the ring had no room for
FIRST_LOG_CODE void submitRecord(const unsigned char* record, size_t size);
// A record built whole before its room is asked for, as vLOG builds one: a repeat of the last record is counted
void submitBuiltRecord(const unsigned char* record, size_t size);
// A record of up to kFastRecordMax bytes its caller wrote at the writer's next: a repeat is counted
void placeAtNext(unsigned char* at, size_t size);
// An LLOG record goes to the async logger while it runs, else it is written synchronously
void submitLlog(const unsigned char* record, size_t size);
void llogText(std::string_view text);
void llogFlush();
bool syncLinesDropped(); // the log file closed, or ExitProcess runs

template <bool Llog>
FORCEINLINE void submitBuilt(const unsigned char* record, size_t size)
{
    if constexpr (Llog)
        submitLlog(record, size);
    else
        submitRecord(record, size);
}

// A text record built outside the ring is at most this long
constexpr size_t kStackRecordMax = 512;

// A record that missed the ring, per thread so a LOG needs no stack frame
alignas(uint64_t) inline constinit thread_local unsigned char tSlowRecord[kStackRecordMax] {};

// Set while the logger runs the program's own code, a std::formatter or the line hook, which must not log
inline constinit thread_local bool tInCallback = false;

struct CallbackRun
{
    CallbackRun()
    {
        tInCallback = true;
    }
    ~CallbackRun()
    {
        tInCallback = false;
    }
};

// A LOG from such code, which a debug build stops at
NORETURN void logFromCallback();

template <typename... F>
constexpr bool hasText = (std::is_same_v<F, std::string_view> || ...);

// The room a writer keeps at next: a record of numbers up to this size is written there first and checked after
constexpr size_t kFastRecordMax = kStackRecordMax;

template <typename... F>
constexpr bool fastRecord = !hasText<F...> && (kRecordHeader + ... + sizeof(F)) <= kFastRecordMax;

// A text record from this size is built outside its thread's ring, which gets only its address and size
#ifndef LOG_LONG_RECORD_MIN
#define LOG_LONG_RECORD_MIN (64 * 1024)
#endif
constexpr size_t kLongRecordMin = LOG_LONG_RECORD_MIN;
// At most half the largest queue, as a larger record may never find room there; tests lower it with the queue
inline constinit size_t gLongRecordMin = kLongRecordMin;

// Room for a long record in the ring of long records, waited for, or on the heap when larger than that ring
unsigned char* allocateLongRecord(size_t size);
// Formats the long record whose address and size the queued record holds, and gives its room back
const unsigned char* formatLongRecord(const unsigned char* bytes, std::string& out);
inline constexpr Site kLongSite {&formatLongRecord};

template <typename... F>
NOINLINE void queueLongRecord(uint64_t tag, size_t size, F... fields);

// A record of numbers written at next or, with next null, in tSlowRecord, that ended past safeEnd
FIRST_LOG_CODE void afterFastWrite(unsigned char* at, size_t size);
// After a record that ended past safeEnd went into the ring: next and safeEnd again, or null
void refreshFastRoom();

// A record longer than tSlowRecord that missed the ring: one of numbers, or one of text that no ring takes
template <bool Llog, typename... F>
NOINLINE void submitHeapRecord(uint64_t tag, size_t size, F... fields)
{
    // Dropped, so not built: at exit the CRT's heap can be gone before a detached thread's last LOG
    if (syncLinesDropped())
        return;
    std::vector<unsigned char> record(size);
    writeRecord(record.data(), timestamp(), tag, fields...);
    submitBuilt<Llog>(record.data(), size);
}

// LOG's and LLOG's one writer: into the ring when it fits, else onto the stack for one call to take
// it; LLOG always takes the stack, so it never starts or links the async logger
template <bool Llog, typename... F>
FORCEINLINE void recordFields(const Site& site, F... fields)
{
#ifndef NDEBUG
    if (tInCallback)
        logFromCallback();
#endif
    const uint64_t tag = recordTag(site);
    Writer& writer = *tWriter;
    if constexpr (!Llog && kLogRepeatCheck)
    {
        // Compared first, while the values are still in registers: a repeat costs no room check and writes only a time
        unsigned char* last = lastRecord(writer);
        if (sameRecord(last, tag, fields...))
        {
            addRepeat(last, timestamp());
            return;
        }
    }
    if constexpr (!Llog && fastRecord<F...>)
    {
        // Written first, checked after: the writer keeps room at next for the largest record of numbers
        constexpr size_t size = (kRecordHeader + ... + sizeof(F));
        const auto next = reinterpret_cast<uintptr_t>(writer.next);
        // tSlowRecord where next is null, picked by arithmetic: MSVC would otherwise branch
        const uintptr_t none = uintptr_t {0} - static_cast<uintptr_t>(next == 0);
        auto* at = reinterpret_cast<unsigned char*>(next | (reinterpret_cast<uintptr_t>(tSlowRecord) & none));
        // Taken last, with the fewest values held in registers, so that the compilers save none of their own around it
        const uint64_t time = timestamp();
        writeRecord(at, time, tag, fields...);
        unsigned char* const end = at + ringSize(size);
        if (end > writer.safeEnd.load(std::memory_order_relaxed)) [[unlikely]]
        {
            afterFastWrite(at, size);
            return;
        }
        writer.next = end;
        if constexpr (kLogRepeatCheck)
            writer.last.store(at, std::memory_order_relaxed);
        const size_t position = writer.position + ringSize(size);
        writer.position = position;
        writer.published->store(position, std::memory_order_release);
        // Prefetched for writing a page ahead, so the LOGs after a pause do not stall on their cache lines
        prefetchForWrite(end + 4096);
    }
    else
    {
        const size_t size = (kRecordHeader + ... + fieldSize(fields));
        if constexpr (!Llog && hasText<F...>)
        {
            if (size >= gLongRecordMin) [[unlikely]]
            {
                queueLongRecord(tag, size, fields...);
                return;
            }
        }
        // All ones when the record does not go into the ring; LLOG's never does, and reads nothing of the writer
        uintptr_t missed = ~uintptr_t {0};
        unsigned char* next = nullptr;
        uintptr_t safeEnd = 0;
        if constexpr (!Llog)
        {
            // In the ring when it ends within the room at next: up to safeEnd and the room kept after it
            next = writer.next;
            safeEnd = reinterpret_cast<uintptr_t>(writer.safeEnd.load(std::memory_order_relaxed));
            const auto end = reinterpret_cast<uintptr_t>(next) + ringSize(size);
            missed = uintptr_t {0} - static_cast<uintptr_t>(next == nullptr || end > safeEnd + kFastRecordMax);
        }
        const bool inRing = missed == 0;
        if constexpr (!Llog && hasText<F...>)
        {
            // Its thread waits for room anyway, so the record is written once, where it stays
            if (!inRing)
            {
                if (unsigned char* room = reserveRecord(size))
                {
                    writeRecord(room, timestamp(), tag, fields...);
                    placeBuilt(room, size);
                    return;
                }
            }
        }
        // A record of numbers only has its size known here, and FmtArgs can pass on more numbers than tSlowRecord holds
        if constexpr (hasText<F...> || (kRecordHeader + ... + sizeof(F)) > kStackRecordMax)
        {
            if (!inRing && size > kStackRecordMax) [[unlikely]]
            {
                submitHeapRecord<Llog>(tag, size, fields...);
                return;
            }
        }
        // Picked by arithmetic, not a branch: the compilers would otherwise write the record with a copy per place
        const auto ring = reinterpret_cast<uintptr_t>(next);
        const auto slow = reinterpret_cast<uintptr_t>(tSlowRecord);
        auto* at = reinterpret_cast<unsigned char*>(ring ^ ((ring ^ slow) & missed));
        const uint64_t time = timestamp();
        writeRecord(at, time, tag, fields...);
        if (!inRing) [[unlikely]]
        {
            submitBuilt<Llog>(at, size);
            return;
        }
        if constexpr (kLogRepeatCheck)
            writer.last.store(at, std::memory_order_relaxed);
        unsigned char* const end = at + ringSize(size);
        const size_t position = writer.position + ringSize(size);
        writer.position = position;
        writer.published->store(position, std::memory_order_release);
        prefetchForWrite(end + 4096);
        // Past safeEnd the room kept for a record of numbers is short, or the ring wraps
        if (reinterpret_cast<uintptr_t>(end) <= safeEnd)
            writer.next = end;
        else
            refreshFastRoom();
    }
}

template <typename... F>
NOINLINE void queueLongRecord(uint64_t tag, size_t size, F... fields)
{
    // Dropped, so not built: at exit the CRT's heap can be gone before a detached thread's last LOG
    if (syncLinesDropped())
        return;
    unsigned char* record = allocateLongRecord(size);
    writeRecord(record, 0, tag, fields...);
    recordFields<false>(kLongSite, reinterpret_cast<uintptr_t>(record), size);
    // Once given back, the address can come again in the thread's next long record, which must not count as a repeat
    tWriter->last.store(kNoRecord, std::memory_order_relaxed);
}

// The one call a record with text costs its call site: the lengths, the repeat check and the copies happen in here
template <bool Llog, typename... F>
NOINLINE void recordTextFields(const Site& site, F... fields)
{
    recordFields<Llog>(site, textOf(fields)...);
}

// A record of numbers and literals is written inline and calls nothing
template <bool Llog, typename... F>
FORCEINLINE void recordArgs(const Site& site, F... fields)
{
    if constexpr ((isText<F> || ...))
        recordTextFields<Llog>(site, fields...);
    else
        recordFields<Llog>(site, fields...);
}

template <Kind K, FixedString S, LiteralArgs L, bool Llog, typename... Args, size_t... I>
FORCEINLINE void logArgs(const Site& site, std::index_sequence<I...>, const Args&... args)
{
    // Static: MSVC writes a non-static constexpr array to the stack at every LOG
    static constexpr std::array<ArgUse, sizeof...(Args)> uses = argUses<K, sizeof...(Args)>(S.view());
    static constexpr std::array<bool, sizeof...(Args)> quoted = quotedArgs<L, sizeof...(Args)>();
    recordArgs<Llog>(site, field<K, uses[I], quoted[I]>(args, previousInteger<I>(args...))...);
}

// LOG with a printf format, all that log.h takes: <format> is costly to compile, and logfmt.h adds the {} formats
template <FixedString S, LiteralArgs L, bool Llog = false, typename... Args>
FORCEINLINE void log(const Args&... args)
{
    constexpr Kind kind = checkedKind<S, Args...>();
    static_assert(kind != Kind::Fmt, "a LOG with a {} format needs logfmt.h: log.h alone takes printf formats");
    static constexpr Site site {&replayPrintf<S, L, Bare<Args>...>, S.data};
    logArgs<kind, S, L, Llog>(site, std::index_sequence_for<Args...> {}, args...);
}

template <FixedString S, LiteralArgs L, typename... Args>
FORCEINLINE void llog(const Args&... args)
{
    log<S, L, true>(args...);
}

// A literal LOG's record holds the literal's address and length
inline const unsigned char* formatLiteral(const unsigned char* bytes, std::string& out)
{
    Reader reader(bytes);
    const char* text = reader.scalar<const char*>();
    static_cast<void>(reader.scalar<uint32_t>()); // the length serves the repeat check; the text ends at its first NUL
    out.assign(text);
    return reader.position();
}

inline constexpr Site kLiteralSite {&formatLiteral};

template <bool Llog>
FORCEINLINE void recordText(std::string_view text)
{
    if constexpr (Llog)
        llogText(text);
    else
        (LOG)(text);
}

// A C string alone: its length is taken in here, so the call site makes this one call
template <bool Llog>
NOINLINE void recordCText(CText text)
{
    recordText<Llog>(textOf(text));
}

// Quoted: the argument is spelled as a string literal, which lives as long as the program; any other text is copied
template <bool Quoted, bool Llog = false, size_t N>
FORCEINLINE void logOne(const char (&text)[N])
{
    if constexpr (Quoted)
        recordFields<Llog>(kLiteralSite, static_cast<const char*>(text), static_cast<uint32_t>(N - 1));
    else
        recordCText<Llog>(CText {text, static_cast<long long>(N)});
}

// A std::string alone: its text is read in here, so the call site makes this one call
template <bool Llog>
NOINLINE void recordStringText(const std::string& text)
{
    recordText<Llog>(std::string_view(text));
}

template <bool Quoted, bool Llog = false, typename T>
FORCEINLINE void logOne(const T& text)
{
    if constexpr (std::is_pointer_v<T>)
        recordCText<Llog>(CText {text, -1});
    else if constexpr (std::is_same_v<T, std::string>)
        recordStringText<Llog>(text);
    else
        recordText<Llog>(std::string_view(text));
}

// LOG() and LLOG() with no argument, the only flush: an empty text is an empty line
template <bool Quoted, bool Llog = false>
FORCEINLINE void logOne()
{
    if constexpr (Llog)
        llogFlush();
    else
        flushLog();
}

// LLOG's own name, as llog is
template <bool Quoted, typename... T>
FORCEINLINE void llogOne(const T&... text)
{
    logOne<Quoted, true>(text...);
}

// A text record holds the finished line
inline const unsigned char* formatText(const unsigned char* bytes, std::string& out)
{
    Reader reader(bytes);
    out.assign(reader.string());
    return reader.position();
}

inline constexpr Site kTextSite {&formatText};

} // namespace logdetail
