/*
 * The machine's clock through OPAL. opalclock.h says for whom.
 *
 * A call only starts the work or asks whether it is done: it is repeated, with OPAL_POLL_EVENTS and a wait between, while OPAL is
 * busy. The machines whose clock is in the BMC (skiboot hw/ipmi/ipmi-rtc.c) differ from the manual in two ways, both met here:
 *   - the call that starts the work returns OPAL_SUCCESS, a read then without having written a date. The date is 0 before the
 *     call, and one still 0 after it counts as busy
 *   - what became of a write is told to the next call, be it a read or a write; a write that finds it returns OPAL_SUCCESS and
 *     does nothing. So a write is to be followed by a read, which waits for it and takes the news away
 */
#include "opalclock.h"
#include <mach/vm_types.h>

extern "C" {
extern struct pmap *kernel_pmap;
ppnum_t pmap_find_phys(struct pmap *map, addr64_t address);
}

#define WAIT		10		/* ms between two calls */
#define WAITS		1000

bool OPALClock::init(IOPlatformExpert *expert)
{
    ppnum_t page;

    platform = expert;
    answer = (Answer *)IOMallocAligned(sizeof(Answer), sizeof(Answer));	/* within a page */
    if (!answer)
        return false;
    bzero((void *)answer, sizeof(Answer));
    page = pmap_find_phys(kernel_pmap, (addr64_t)(vm_offset_t)answer);
    answerAt = ((UInt64)page << 12) | ((vm_offset_t)answer & 0xfff);
    if (page)
        return true;
    free();
    return false;
}

void OPALClock::free(void)
{
    if (answer)
        IOFreeAligned(answer, sizeof(Answer));
    answer = 0;
}

SInt64 OPALClock::call(UInt32 token, UInt64 a0, UInt64 a1)
{
    UInt64 arguments[8] = { a0, a1, 0, 0, 0, 0, 0, 0 };
    SInt64 result = OPALCLOCK_NO_CALL;

    if (((IOService *)platform)->callPlatformFunction("ml_opal_call", false, (void *)token, arguments, &result, 0) != kIOReturnSuccess)
        return OPALCLOCK_NO_CALL;
    return result;
}

void OPALClock::wait(void)
{
    call(OPAL_POLL_EVENTS, 0, 0);
    IOSleep(WAIT);
}

static UInt32 fromBCD(UInt32 v)
{
    UInt32 n = 0;

    for (int shift = 28; shift >= 0; shift -= 4)
        n = n * 10 + ((v >> shift) & 0xf);
    return n;
}

static UInt32 toBCD(UInt32 n)
{
    UInt32 v = 0;

    for (int shift = 0; shift < 32; shift += 4, n /= 10)
        v |= (n % 10) << shift;
    return v;
}

static bool leap(UInt32 year)
{
    return !(year % 4) && (year % 100 || !(year % 400));
}

static UInt32 daysOf(UInt32 year, UInt32 month)		/* month from 1 */
{
    static const UInt8 days[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };

    return days[month - 1] + (month == 2 && leap(year) ? 1 : 0);
}

SInt64 OPALClock::read(UInt32 *seconds)
{
    SInt64 result = OPALCLOCK_LATE;
    UInt32 date, time, year, month, day, hour, minute, second, days = 0;

    for (int i = 0; ; i++) {
        if (i == WAITS)
            return OPALCLOCK_LATE;
        answer->date = 0;
        answer->time = 0;
        OSSynchronizeIO();
        result = call(OPAL_RTC_READ, answerAt + 8, answerAt);
        OSSynchronizeIO();
        date = answer->date;
        time = (UInt32)(answer->time >> 32);
        if (result == OPAL_SUCCESS && date)
            break;
        if (result != OPAL_SUCCESS && result != OPAL_BUSY && result != OPAL_BUSY_EVENT)
            return result;
        wait();
    }
    /* year (4 digits), month, day; hour, minute, second, and what is less */
    year = fromBCD(date >> 16);
    month = fromBCD((date >> 8) & 0xff);
    day = fromBCD(date & 0xff);
    hour = fromBCD(time >> 24);
    minute = fromBCD((time >> 16) & 0xff);
    second = fromBCD((time >> 8) & 0xff);
    if (year < 1970 || year > 2105 || month < 1 || month > 12 || day < 1 || day > daysOf(year, month) || hour > 23 || minute > 59
        || second > 60)
        return OPAL_HARDWARE;
    for (UInt32 y = 1970; y < year; y++)
        days += leap(y) ? 366 : 365;
    for (UInt32 m = 1; m < month; m++)
        days += daysOf(year, m);
    *seconds = (((days + day - 1) * 24 + hour) * 60 + minute) * 60 + second;
    return OPAL_SUCCESS;
}

SInt64 OPALClock::write(UInt32 seconds)
{
    UInt32 days = seconds / 86400, rest = seconds % 86400, year = 1970, month = 1, date, time;
    SInt64 result;

    for (; days >= (leap(year) ? 366U : 365U); year++)
        days -= leap(year) ? 366 : 365;
    for (; days >= daysOf(year, month); month++)
        days -= daysOf(year, month);
    date = toBCD(year) << 16 | toBCD(month) << 8 | toBCD(days + 1);
    time = toBCD(rest / 3600) << 24 | toBCD(rest / 60 % 60) << 16 | toBCD(rest % 60) << 8;
    for (int i = 0; i < WAITS; i++) {
        result = call(OPAL_RTC_WRITE, date, (UInt64)time << 32);
        if (result != OPAL_BUSY && result != OPAL_BUSY_EVENT)
            return result;
        wait();
    }
    return OPALCLOCK_LATE;
}
