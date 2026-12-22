/*
 * PowerNVNVRAM: the NVRAM OPAL keeps, as Mac OS X's. PowerNVNVRAM.cpp says how.
 */
#ifndef POWERNVNVRAM_H
#define POWERNVNVRAM_H

#include <IOKit/nvram/IONVRAMController.h>
#include "opalnvram.h"

#define IMAGE	0x2000		/* what the kernel takes for the whole NVRAM: kIODTNVRAMImageSize */

class org_106power_PowerNVNVRAM : public IONVRAMController
{
	OSDeclareDefaultStructors(org_106power_PowerNVNVRAM)

private:
	OPALNVRAM nvram;
	UInt32 contents;		/* where in the NVRAM the image is kept; 0: only in memory */
	UInt8 image[IMAGE];		/* as the kernel has it */
	UInt8 kept[IMAGE];		/* as the NVRAM has it */

	void open(IOService *provider);

public:
	virtual bool start(IOService *provider);
	virtual void free(void);
	virtual IOReturn read(IOByteCount offset, UInt8 *buffer, IOByteCount length);
	virtual IOReturn write(IOByteCount offset, UInt8 *buffer, IOByteCount length);
};

#endif
