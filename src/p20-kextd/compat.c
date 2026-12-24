/* What kext_tools-180.2.1 and the kext library of IOKitUser-514.16.50 ask of CoreFoundation and Mac OS X 10.5.8 has not, and
 * the helpers of the kernel's linker that its check of a copyright line calls. */
#include <CoreFoundation/CoreFoundation.h>
#include <CoreFoundation/CFPriv.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include "kxld_util.h"

CFDataRef CFPropertyListCreateData(CFAllocatorRef allocator, CFPropertyListRef list, CFPropertyListFormat format, CFOptionFlags options, CFErrorRef *error)
{
    CFWriteStreamRef stream = CFWriteStreamCreateWithAllocatedBuffers(allocator, allocator);
    CFDataRef data = NULL;

    if (error) *error = NULL;
    if (!stream) return NULL;
    if (CFWriteStreamOpen(stream)) {
        if (CFPropertyListWriteToStream(list, stream, format, NULL) > 0)
            data = CFWriteStreamCopyProperty(stream, kCFStreamPropertyDataWritten);
        CFWriteStreamClose(stream);
    }
    CFRelease(stream);
    if (!data && error) *error = CFErrorCreate(allocator, kCFErrorDomainPOSIX, EINVAL, NULL);
    return data;
}

CFPropertyListRef CFPropertyListCreateWithData(CFAllocatorRef allocator, CFDataRef data, CFOptionFlags options, CFPropertyListFormat *format, CFErrorRef *error)
{
    CFReadStreamRef stream = CFReadStreamCreateWithBytesNoCopy(allocator, CFDataGetBytePtr(data), CFDataGetLength(data), kCFAllocatorNull);
    CFPropertyListFormat found;
    CFPropertyListRef list = NULL;

    if (error) *error = NULL;
    if (!stream) return NULL;
    if (CFReadStreamOpen(stream)) {
        list = CFPropertyListCreateFromStream(allocator, stream, CFDataGetLength(data), options, &found, NULL);
        CFReadStreamClose(stream);
    }
    CFRelease(stream);
    if (list && format) *format = found;
    if (!list && error) *error = CFErrorCreate(allocator, kCFErrorDomainPOSIX, EINVAL, NULL);
    return list;
}

/* the kernel's linker */
void *kxld_alloc(size_t size) { return malloc(size); }
void kxld_free(void *ptr, size_t size) { free(ptr); }
const char *kxld_strstr(const char *s, const char *find) { return strstr(s, find); }
