/* PowerNVATAPI: see PowerNVATAPI.cpp */
#ifndef POWERNVATAPI_H
#define POWERNVATAPI_H

#include <IOKit/scsi/IOSCSIProtocolServices.h>
#include "../PowerNVAHCI/PowerNVAHCI.h"

class org_106power_PowerNVATAPI : public IOSCSIProtocolServices
{
    OSDeclareDefaultStructors(org_106power_PowerNVATAPI)
    org_106power_PowerNVAHCIPacket *drive;

    static void answer(void *target, void *parameter, org_106power_PowerNVAHCIPacket::Outcome outcome, UInt64 moved);
protected:
    virtual bool SendSCSICommand(SCSITaskIdentifier request, SCSIServiceResponse *response, SCSITaskStatus *status);
    virtual SCSIServiceResponse AbortSCSICommand(SCSITaskIdentifier request);
public:
    virtual bool start(IOService *provider);
    virtual bool IsProtocolServiceSupported(SCSIProtocolFeature feature, void *value);
    virtual bool HandleProtocolServiceFeature(SCSIProtocolFeature feature, void *value);
};

#endif
