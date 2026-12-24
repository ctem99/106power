/* gcc: -framework IOKit -framework CoreFoundation */
/*
 * Gives the machine's first Ethernet interface its name and an address, as configd does at the start of the whole system: it asks
 * IONetworkStack for the name, which makes the interface known to the BSD side, and does the rest by ioctl.
 *   interface                        says what is there: name, hardware address, link, by message or by the line
 *   interface <address> <netmask>    does it, waits up to 20 s for the link and says the same
 * Exits 0; 1 when there is no interface or a call fails, with the reason.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <arpa/inet.h>
#include <net/if.h>
#include <net/if_media.h>
#include <netinet/in.h>
#include <netinet/in_var.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

static int fail(const char *what, int code)
{
    printf("interface: %s: 0x%x\n", what, code);
    return 1;
}

static int name(io_service_t interface)
{
    io_service_t stack = IOServiceGetMatchingService(kIOMasterPortDefault, IOServiceMatching("IONetworkStack"));
    CFMutableDictionaryRef ask = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    io_connect_t connection;
    io_string_t path;
    int one = 1, unit = 0;
    kern_return_t rc;

    if (!stack)
        return fail("no IONetworkStack", 0);
    if ((rc = IOServiceOpen(stack, mach_task_self(), 0, &connection)))
        return fail("IOServiceOpen", rc);
    if ((rc = IORegistryEntryGetPath(interface, kIOServicePlane, path)))
        return fail("IORegistryEntryGetPath", rc);
    CFDictionarySetValue(ask, CFSTR("IONetworkStackUserCommand"), CFNumberCreate(NULL, kCFNumberIntType, &one));
    CFDictionarySetValue(ask, CFSTR("IOPathMatch"), CFStringCreateWithCString(NULL, path, kCFStringEncodingUTF8));
    CFDictionarySetValue(ask, CFSTR("IOInterfaceUnit"), CFNumberCreate(NULL, kCFNumberIntType, &unit));
    if ((rc = IOConnectSetCFProperties(connection, ask)))
        return fail("IOConnectSetCFProperties", rc);
    IOServiceClose(connection);
    return 0;
}

static CFTypeRef property(io_service_t of, const char *key, int above)
{
    return IORegistryEntrySearchCFProperty(of, kIOServicePlane, CFStringCreateWithCString(NULL, key, kCFStringEncodingUTF8), NULL,
                                           above ? kIORegistryIterateRecursively | kIORegistryIterateParents : 0);
}

int main(int argc, char **argv)
{
    io_service_t interface = IOServiceGetMatchingService(kIOMasterPortDefault, IOServiceMatching("IOEthernetInterface"));
    struct ifaliasreq address;
    struct ifmediareq media;
    struct ifreq flags;
    struct sockaddr_in *in;
    CFTypeRef found;
    char bsd[IFNAMSIZ] = "";
    const UInt8 *b;
    int s, i;

    if (!interface)
        return fail("there is no Ethernet interface", 0);
    if (argc == 3 && !property(interface, "BSD Name", 0) && name(interface))
        return 1;
    if ((found = property(interface, "BSD Name", 0)))
        CFStringGetCString(found, bsd, sizeof(bsd), kCFStringEncodingUTF8);
    printf("interface %s", *bsd ? bsd : "without a name");
    if ((found = property(interface, "IOMACAddress", 1)) && CFDataGetLength(found) == 6) {
        b = CFDataGetBytePtr(found);
        printf(" %02x:%02x:%02x:%02x:%02x:%02x", b[0], b[1], b[2], b[3], b[4], b[5]);
    }
    found = property(interface, "InterruptsByMessage", 1);
    printf(", interrupts by %s", found && CFBooleanGetValue(found) ? "message" : "the line");
    if (!*bsd) {
        printf("\n");
        return 0;
    }

    if ((s = socket(AF_INET, SOCK_DGRAM, 0)) < 0)
        return perror("\ninterface: socket"), 1;
    if (argc == 3) {
        /* Up first: an address on an interface that is down brings it up before ARP has the address, and the route to
         * the network is then made without ARP (bsd/net/ether_inet_pr_module.c, rip_ctlinput in bsd/netinet/raw_ip.c). */
        memset(&flags, 0, sizeof(flags));
        strlcpy(flags.ifr_name, bsd, sizeof(flags.ifr_name));
        if (ioctl(s, SIOCGIFFLAGS, &flags))
            return perror("\ninterface: SIOCGIFFLAGS"), 1;
        flags.ifr_flags |= IFF_UP;
        if (ioctl(s, SIOCSIFFLAGS, &flags))
            return perror("\ninterface: SIOCSIFFLAGS"), 1;
        memset(&address, 0, sizeof(address));
        strlcpy(address.ifra_name, bsd, sizeof(address.ifra_name));
        for (i = 0; i < 2; i++) {
            in = (struct sockaddr_in *)(i ? &address.ifra_mask : &address.ifra_addr);
            in->sin_len = sizeof(*in);
            in->sin_family = AF_INET;
            if (inet_pton(AF_INET, argv[1 + i], &in->sin_addr) != 1)
                return fail("not an address", i);
        }
        if (ioctl(s, SIOCAIFADDR, &address))
            return perror("\ninterface: SIOCAIFADDR"), 1;
        printf(", %s", argv[1]);
    }
    for (i = 0;; i++) {
        memset(&media, 0, sizeof(media));
        strlcpy(media.ifm_name, bsd, sizeof(media.ifm_name));
        if (ioctl(s, SIOCGIFMEDIA, &media))
            return perror("\ninterface: SIOCGIFMEDIA"), 1;
        if ((media.ifm_status & IFM_ACTIVE) || argc != 3 || i == 20)
            break;
        sleep(1);
    }
    printf(", link %s, medium 0x%x\n", media.ifm_status & IFM_ACTIVE ? "up" : "down", media.ifm_active);
    return 0;
}
