/*
 * RadeonOland: the driver of an AMD Radeon R7 430 (Oland, PCI 1002:6611) for Mac OS X on PowerPC, 32 and 64 bits.
 *
 * What the card is told comes from Firebrand's hardware library, which build.sh takes from its tree as it is; this class is the
 * library's way to the card and to the kernel. It follows Firebrand's FirebrandCore (kext/Firebrand/FirebrandCore.cpp).
 * Firebrand: https://github.com/jbettcher-wg/firebrand, commit 8e912467f52328e5f64fee481fbf0699e4f454b1.
 *
 * Copyright (c) 2026 Jordan Bettcher
 * Copyright (c) 2026 106power
 * SPDX-License-Identifier: MIT
 */
#ifndef RADEON_OLAND_H
#define RADEON_OLAND_H

#include <IOKit/IOService.h>
#include <IOKit/pci/IOPCIDevice.h>

extern "C" {
#include "frb_device.h"
}

class org_106power_RadeonOland : public IOService
{
    OSDeclareDefaultStructors(org_106power_RadeonOland)

public:
    virtual IOService *probe(IOService *provider, SInt32 *score);
    virtual bool start(IOService *provider);
    virtual void stop(IOService *provider);

    /* what the library asks for */
    UInt32 readRegister(UInt32 offset);
    void writeRegister(UInt32 offset, UInt32 value);
    IOPCIDevice *device(void) { return card; }
    void say(const char *format, ...) __attribute__((format(printf, 2, 3)));
    void sayList(const char *format, va_list values);

private:
    bool mapBars(void);
    const char *checkImage(const UInt8 *image, UInt32 length);
    bool imageFromCard(void);
    bool imageFromProperty(void);
    bool loadImage(void);
    void dropImage(void);
    void publish(void);
    void letGo(void);

    IOPCIDevice *card;
    IOMemoryMap *registerMap, *apertureMap;
    volatile UInt8 *registers;
    UInt8 *image;           /* the ROM's first image, in the ROM's order of bytes */
    UInt32 imageLength;
    const char *trouble;    /* what keeps the ROM from being used, for the registry */
    char *log;              /* all that was said, for the registry */
    UInt32 logLength;
    int stage;              /* the last stage that is done */
    struct frb_trace_ent *trace;
    struct frb_os os;
    struct frb_device library;
};

#endif
