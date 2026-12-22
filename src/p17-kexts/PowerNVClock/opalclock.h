/*
 * The machine's clock through OPAL: OPAL_RTC_READ and OPAL_RTC_WRITE (skiboot doc/opal-api/opal-rtc-read-write-3-4.rst).
 * Dates are seconds from the start of 1970, UTC.
 */
#ifndef OPALCLOCK_H
#define OPALCLOCK_H

#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>

/* skiboot include/opal-api.h */
#define OPAL_RTC_READ		3
#define OPAL_RTC_WRITE		4
#define OPAL_POLL_EVENTS	10

#define OPAL_SUCCESS		0
#define OPAL_BUSY			-2
#define OPAL_HARDWARE		-6
#define OPAL_BUSY_EVENT		-12

#define OPALCLOCK_NO_CALL	-1000	/* not OPAL's: this kernel has no way to it, or the machine has none */
#define OPALCLOCK_LATE		-1001	/* not OPAL's: still busy after WAITS */

class OPALClock
{
private:
    struct Answer { volatile UInt64 time; volatile UInt32 date; UInt32 unused; };	/* as OPAL writes it */

    IOPlatformExpert *platform;
    Answer *answer;
    UInt64 answerAt;		/* its real address */

    SInt64 call(UInt32 token, UInt64 a0, UInt64 a1);
    void wait(void);

public:
    bool init(IOPlatformExpert *expert);
    void free(void);
    /* both sleep and return what OPAL does. One caller at a time */
    SInt64 read(UInt32 *seconds);
    SInt64 write(UInt32 seconds);
};

#endif
