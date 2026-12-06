// Only the parts of backtest-engine's date.cpp that the logger uses (tools/sync_bte.py)
#include "date.h"
#include <assert.h>
#include <time.h>

static const int monthDaysCumulative[12] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};

static inline struct tm* gmtime_x_days(time_t t, struct tm* tm)
{
    time_t c;
    if (t >> 15 == 0) [[likely]] // days for [1970-2059] range
    {
        unsigned t32 = (unsigned)t;
        tm->tm_wday = (t32 + 4) % 7;  /* t32 >= 0 */
        c = ((t32 << 2) + 102035) / 1461;
    }
    else
    {
        int f = (int)((t + 4) % 7);
        tm->tm_wday = (f < 0) ? f + 7 : f; /* Fix negative remainder if (t + 4) was negative. Now 0 <= f <= 6. */
        c = (t << 2) + 102032;
        time_t ft = c / 146097;
        if (c % 146097 < 0)  /* Fix negative remainder if c was negative. */
            --ft;
        --ft;
        t += ft;
        ft >>= 2;
        t -= ft;
        ft = (t << 2) + 102035;
        c = ft / 1461;
        if (ft % 1461 < 0)  /* Fix negative remainder if f was negative. */
            --c;
    }
    unsigned yday = (unsigned)(t - 365 * c - (c >> 2) + 25568);  /* 0 <= yday <= 426. */
    unsigned a = yday * 5 + 8;  /* Now: 8 <= a <= 2133. Now: 0 <= yday <= 425. */
    tm->tm_mon = a / 153; /* Now: 2 <= tm->tm_mon <= 13. */
    a %= 153;  /* Now: 0 <= a <= 152. No need to fix if a < 0, because a cannot be negative here. */
    tm->tm_mday = 1 + a / 5;  /* Now: 1 <= tm->tm_mday <= 31. No need to fix if a < 0. */
    if (tm->tm_mon >= 12)
    {
        tm->tm_mon -= 12; /* Now: 0 <= tm->tm_mon <= 1. */
        ++c;
        yday -= 366;
    }
    else
    {
        /* Check for leap year (in c). */
        /* With sizeof(time_t) == 4, we have 1901 <= year <= 2038; of these
         * years only 2000 is divisible by 100, and that's a leap year, so we
         * optimize the check to `(c & 3) == 0' only.
         */
        if (!((c & 3) == 0 && (sizeof(time_t) <= 4 || c % 100 != 0 || (c + 300) % 400 == 0)))  /* These `== 0' comparisons work even if c < 0. */
            --yday;
    }
    tm->tm_year = (int)c;  /* This assignment may overflow or underflow. Example: time_t is a huge int64_t, tm->tm_year is int32_t. */
    assert(tm->tm_year == c);
    /* Now: 0 <= tm->tm_mon <= 11. */
    /* Now: 0 <= yday <= 365. */
    tm->tm_yday = yday;
    tm->tm_isdst = 0;
    return tm;
}

struct tm* gmtime_x(const time_t* timep, struct tm* tm)
{
    const time_t ts = *timep;
    unsigned hms;
    time_t t, c;
    if (sizeof(ts) == 4 || (ts >> 31 == 0)) [[likely]]
    {
        int t32 = ((int)ts) / 86400;
        hms = ((int)ts) % 86400;  /* -86399 <= hms <= 86399. */
        if constexpr (sizeof(ts) == 4)
        {
            if ((int)hms < 0) /* Fix quotient and negative remainder if ts was negative (i.e. before year 1970 CE). */
            {
                --t32;
                hms += 86400;
            }
            tm->tm_wday = (t32 + 24861) % 7;  /* t32 + 24861 >= 0. */
        }
        else
        {
            tm->tm_wday = (t32 + 4) % 7;  /* t32 >= 0 */
        }
        /* Now: -24856 <= t32 <= 24855. */
        c = ((t32 << 2) + 102035) / 1461;
        t = t32;
    }
    else
    {
        t = ts / 86400;
        hms = ts % 86400;  /* -86399 <= hms <= 86399. */
        if ((int)hms < 0)  /* Fix quotient and negative remainder if ts was negative (i.e. before year 1970 CE). */
        {
            --t;
            hms += 86400;
        }
        int f = (int)((t + 4) % 7);
        tm->tm_wday = (f < 0) ? f + 7 : f; /* Fix negative remainder if (t + 4) was negative. Now 0 <= f <= 6. */
        c = (t << 2) + 102032;
        time_t ft = c / 146097;
        if (c % 146097 < 0)  /* Fix negative remainder if c was negative. */
            --ft;
        --ft;
        t += ft;
        ft >>= 2;
        t -= ft;
        ft = (t << 2) + 102035;
        c = ft / 1461;
        if (ft % 1461 < 0)  /* Fix negative remainder if f was negative. */
            --c;
    }
    tm->tm_sec = hms % 60;
    hms /= 60;
    tm->tm_min = hms % 60;
    tm->tm_hour = hms / 60;
    unsigned yday = (unsigned)(t - 365 * c - (c >> 2) + 25568);  /* 0 <= yday <= 426. */
    unsigned a = yday * 5 + 8;  /* Now: 8 <= a <= 2133. Now: 0 <= yday <= 425. */
    tm->tm_mon = a / 153; /* Now: 2 <= tm->tm_mon <= 13. */
    a %= 153;  /* Now: 0 <= a <= 152. No need to fix if a < 0, because a cannot be negative here. */
    tm->tm_mday = 1 + a / 5;  /* Now: 1 <= tm->tm_mday <= 31. No need to fix if a < 0. */
    if (tm->tm_mon >= 12)
    {
        tm->tm_mon -= 12; /* Now: 0 <= tm->tm_mon <= 1. */
        ++c;
        yday -= 366;
    }
    else
    {
        /* Check for leap year (in c). */
        /* With sizeof(time_t) == 4, we have 1901 <= year <= 2038; of these
         * years only 2000 is divisible by 100, and that's a leap year, so we
         * optimize the check to `(c & 3) == 0' only.
         */
        if (!((c & 3) == 0 && (sizeof(time_t) <= 4 || c % 100 != 0 || (c + 300) % 400 == 0)))  /* These `== 0' comparisons work even if c < 0. */
            --yday;
    }
    tm->tm_year = (int)c;  /* This assignment may overflow or underflow. Example: time_t is a huge int64_t, tm->tm_year is int32_t. */
    assert(tm->tm_year == c);
    /* Now: 0 <= tm->tm_mon <= 11. */
    /* Now: 0 <= yday <= 365. */
    tm->tm_yday = yday;
    tm->tm_isdst = 0;
    return tm;
}

time_t mkgmtime(struct tm* tm)
{
    int year = tm->tm_year + 1900;
    int month = tm->tm_mon;
    if (month < 0)
    {
        year += (11 - month) / 12;
        month = 11 - (11 - month) % 12;
    }
    else if (month >= 12)
    {
        year -= month / 12;
        month = month % 12;
    }

    int leap_days = year - (month <= 1);
    leap_days = ((leap_days / 4) - (leap_days / 100) + (leap_days / 400)
        - (1969 / 4) + (1969 / 100) - (1969 / 400));

    return ((((time_t)(year - 1970) * 365
        + leap_days + monthDaysCumulative[month] + tm->tm_mday - 1) * 24
        + tm->tm_hour) * 60 + tm->tm_min) * 60 + tm->tm_sec;
}

long long localTimeOffset(time_t t)
{
    struct tm local = {};
    localtime_r(&t, &local);
    return mkgmtime(&local) - t;
}

static char* putTwoDigits(char* out, int value)
{
    out[0] = char('0' + value / 10);
    out[1] = char('0' + value % 10);
    return out + 2;
}

void formatDateTimeMs(char* out, long long ms)
{
    long long sec = ms / 1000;
    int milli = int(ms % 1000);
    if (milli < 0) // before 1970
    {
        milli += 1000;
        --sec;
    }
    const time_t t = time_t(sec);
    struct tm tm;
    gmtime_x(&t, &tm);
    const int year = tm.tm_year + 1900;
    out = putTwoDigits(out, year / 100);
    out = putTwoDigits(out, year % 100);
    *out++ = '-';
    out = putTwoDigits(out, tm.tm_mon + 1);
    *out++ = '-';
    out = putTwoDigits(out, tm.tm_mday);
    *out++ = ' ';
    out = putTwoDigits(out, tm.tm_hour);
    *out++ = ':';
    out = putTwoDigits(out, tm.tm_min);
    *out++ = ':';
    out = putTwoDigits(out, tm.tm_sec);
    *out++ = '.';
    *out++ = char('0' + milli / 100);
    putTwoDigits(out, milli % 100);
}
