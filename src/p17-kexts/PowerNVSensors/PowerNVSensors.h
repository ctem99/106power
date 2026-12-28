/*
 * PowerNVSensors: the machine's sensors and service indicators, read through OPAL for whoever asks. PowerNVSensors.cpp says how.
 */
#ifndef POWERNVSENSORS_H
#define POWERNVSENSORS_H

#include <IOKit/IOService.h>
#include <IOKit/IOLocks.h>

class org_106power_PowerNVSensors : public IOService
{
    OSDeclareDefaultStructors(org_106power_PowerNVSensors)

private:
    struct Page;				/* what OPAL reads and writes */

    IOLock *lock;				/* one request at a time */
    Page *page;
    UInt64 pageAt;				/* its real address */
    bool wide;					/* OPAL has OPAL_SENSOR_READ_U64 */
    enum { SLOTS = 2 };
    UInt32 awaited[SLOTS];		/* the sensors whose answers are still to come, into the page; 0 for none */

    SInt64 call(UInt32 token, UInt64 a0 = 0, UInt64 a1 = 0, UInt64 a2 = 0, UInt64 a3 = 0);
    bool answered(int slot, IOReturn *how);
    IOReturn told(SInt64 result);
    IORegistryEntry *entry(const char *list, const char *name, UInt32 sensor);
    void publish(const char *list, const char *name, OSObject *value);
    IOReturn ended(int slot, UInt32 sensor, SInt64 result);
    IOReturn readSensor(UInt32 sensor);
    IOReturn readIndicator(const char *place);

public:
    virtual bool start(IOService *provider);
    virtual void free(void);
    virtual IOReturn setProperties(OSObject *properties);
};

#endif
