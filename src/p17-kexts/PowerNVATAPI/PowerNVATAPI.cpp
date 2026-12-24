/*
 * PowerNVATAPI: the SCSI family's way to a CD or DVD drive at a SATA port. The family (src/p17-kexts/IOSCSIArchitectureModelFamily)
 * hands its commands to a protocol driver, which this is; the drive (org_106power_PowerNVAHCIPacket in PowerNVAHCI) moves them as
 * packets. Each command goes on as it is. The drive takes one at a time, the family queues the others and sends the next one from the
 * answer to the last. After a CHECK CONDITION the family asks for the sense data itself, with the command next in line.
 */
#include "PowerNVATAPI.h"

#include <IOKit/IOLib.h>

#define NAME "PowerNVATAPI: "

#define super IOSCSIProtocolServices
OSDefineMetaClassAndStructors(org_106power_PowerNVATAPI, IOSCSIProtocolServices)

bool org_106power_PowerNVATAPI::start(IOService *provider)
{
    if (!(drive = OSDynamicCast(org_106power_PowerNVAHCIPacket, provider)) || !super::start(provider))
        return false;
    InitializePowerManagement(provider);
    registerService();
    return true;
}

bool org_106power_PowerNVATAPI::SendSCSICommand(SCSITaskIdentifier request, SCSIServiceResponse *response, SCSITaskStatus *status)
{
    org_106power_PowerNVAHCIPacket::Command command;

    *response = kSCSIServiceResponse_Request_In_Process;
    *status = kSCSITaskStatus_No_Status;
    bzero(&command, sizeof(command));
    if (!GetCommandDescriptorBlock(request, &command.bytes))
        return false;
    /* the packet of a shorter command is filled up with zeros */
    command.length = GetCommandDescriptorBlockSize(request);
    if (GetDataTransferDirection(request) != kSCSIDataTransfer_NoDataTransfer) {
        command.memory = GetDataBuffer(request);
        command.offset = GetDataBufferOffset(request);
        command.count = GetRequestedDataTransferCount(request);
        command.write = GetDataTransferDirection(request) == kSCSIDataTransfer_FromInitiatorToTarget;
        /* the family wires only a program's memory. It is wired here once more, for the time of the command. Where that fails the
         * command is over: false would have the family send it again and again */
        if (command.count && (!command.memory || command.memory->prepare() != kIOReturnSuccess)) {
            *response = kSCSIServiceResponse_SERVICE_DELIVERY_OR_TARGET_FAILURE;
            *status = kSCSITaskStatus_DeliveryFailure;
            return true;
        }
    }
    command.milliseconds = GetTimeoutDuration(request);
    command.target = this;
    command.parameter = request;
    command.answer = answer;
    if (drive->send(&command))
        return true;
    if (command.count)
        command.memory->complete();
    return false;
}

void org_106power_PowerNVATAPI::answer(void *target, void *parameter, org_106power_PowerNVAHCIPacket::Outcome outcome, UInt64 moved)
{
    org_106power_PowerNVATAPI *self = (org_106power_PowerNVATAPI *)target;
    SCSITaskIdentifier request = (SCSITaskIdentifier)parameter;
    SCSIServiceResponse response = kSCSIServiceResponse_SERVICE_DELIVERY_OR_TARGET_FAILURE;
    SCSITaskStatus status;

    switch (outcome) {
    case org_106power_PowerNVAHCIPacket::FINE:
        response = kSCSIServiceResponse_TASK_COMPLETE;
        status = kSCSITaskStatus_GOOD;
        break;
    case org_106power_PowerNVAHCIPacket::CHECK:
        response = kSCSIServiceResponse_TASK_COMPLETE;
        status = kSCSITaskStatus_CHECK_CONDITION;
        break;
    case org_106power_PowerNVAHCIPacket::LATE:
        status = kSCSITaskStatus_TaskTimeoutOccurred;
        break;
    case org_106power_PowerNVAHCIPacket::LOST:
        status = kSCSITaskStatus_DeviceNotPresent;
        break;
    default:
        status = kSCSITaskStatus_DeliveryFailure;
        break;
    }
    if (self->GetDataTransferDirection(request) != kSCSIDataTransfer_NoDataTransfer && self->GetRequestedDataTransferCount(request))
        self->GetDataBuffer(request)->complete();
    self->SetRealizedDataTransferCount(request, moved);
    self->CommandCompleted(request, response, status);
}

/* a command that runs can be ended by a reset of the drive only, which its time limit does */
SCSIServiceResponse org_106power_PowerNVATAPI::AbortSCSICommand(SCSITaskIdentifier)
{
    return kSCSIServiceResponse_FUNCTION_REJECTED;
}

bool org_106power_PowerNVATAPI::IsProtocolServiceSupported(SCSIProtocolFeature feature, void *value)
{
    switch (feature) {
    case kSCSIProtocolFeature_GetMaximumLogicalUnitNumber:
        *(UInt32 *)value = 0;
        return true;
    case kSCSIProtocolFeature_MaximumReadTransferByteCount:
    case kSCSIProtocolFeature_MaximumWriteTransferByteCount:
        *(UInt64 *)value = drive->longest();
        return true;
    default:
        return false;
    }
}

bool org_106power_PowerNVATAPI::HandleProtocolServiceFeature(SCSIProtocolFeature, void *)
{
    return false;
}
