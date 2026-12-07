#pragma once
// LOG's {} formats, which need <format>; without the LOG macro, which logfmt.h adds
#include "LogRecord.h"
#include <format>

namespace logdetail
{

void formatFmt(std::string& out, std::string_view format, std::format_args args);
void logFormatted(std::string_view format, std::format_args args);
void llogFormatted(std::string_view format, std::format_args args);

template <FixedString S, LiteralArgs L, typename... D>
const unsigned char* replayFmt(const unsigned char* bytes, std::string& out)
{
    Reader reader(bytes);
    auto values = unpackAll<Kind::Fmt, S, L, D...>(reader, std::index_sequence_for<D...> {});
    std::apply([&](auto&... value) {
        formatFmt(out, S.view(), std::make_format_args(value...));
    }, values);
    return reader.position();
}

// LOG with a {} format, or with a printf format as log takes it
template <FixedString S, LiteralArgs L, bool Llog = false, typename... Args>
FORCEINLINE void logAny(const Args&... args)
{
    constexpr Kind kind = checkedKind<S, Args...>();
    if constexpr (kind != Kind::Fmt)
        log<S, L, Llog>(args...);
    else
    {
        static_assert((std::format_string<const Args&...>(S.view()), true));
        constexpr bool copyable = ((isString<Bare<Args>> || isScalar<Bare<Args>>) && ...);
        if constexpr (copyable)
        {
            static constexpr Site site {&replayFmt<S, L, Bare<Args>...>, S.data};
            logArgs<kind, S, L, Llog>(site, std::index_sequence_for<Args...> {}, args...);
        }
        else if constexpr (Llog)
            llogFormatted(S.view(), std::make_format_args(args...));
        else
        {
            // Custom types are formatted at the call: only the caller can safely read them
            logFormatted(S.view(), std::make_format_args(args...));
        }
    }
}

template <FixedString S, LiteralArgs L, typename... Args>
FORCEINLINE void llogAny(const Args&... args)
{
    logAny<S, L, true>(args...);
}

} // namespace logdetail
