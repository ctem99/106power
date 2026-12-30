/* gcc: -framework IOKit -framework CoreFoundation */
/* net: the network without a system around it, for the memory disk of a first start. Usage: net <http url> [<MiB to send>]
 * Has the kernel name all Ethernet interfaces (a whole system's configd does that), switches them on, waits for the links, asks for an address
 * by DHCP on each port with a link in turn until one gives an answer (petitboot's on the machine took up to 100 s), fetches <url> over TCP and says its sha256; then sends that many MiB of made
 * bytes by POST to <url's folder>/put/sent, whose answer is the sha256 of what arrived there, and compares.
 * Every wait has an end. Lines begin with "net: "; one with BAD says what failed. Exits 0 when all went well. */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <net/bpf.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <net/if_media.h>
#include <net/route.h>
#include <netinet/in.h>
#include <CommonCrypto/CommonDigest.h>
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>

enum { PORTS = 8, LINK_WAIT = 20, DHCP_WAIT = 200, DHCP_TRIES = 2, REGISTER_ALL = 2 /* IONetworkStack.h kRegisterAllInterfaces */ };

struct port { char name[IFNAMSIZ]; unsigned char mac[6]; int link; };
struct lease { struct in_addr own, mask, router, server; };

static double now(void)
{
	struct timeval t;

	gettimeofday(&t, 0);
	return t.tv_sec + t.tv_usec / 1e6;
}

static int bad(const char *what)
{
	printf("net: BAD %s: %s\n", what, strerror(errno));
	return 1;
}

/* --- the interfaces */

static int name_them(void)
{
	io_service_t stack = 0;
	io_connect_t way = 0;
	int all = REGISTER_ALL, i;
	kern_return_t rc;
	CFNumberRef number = CFNumberCreate(0, kCFNumberIntType, &all);
	CFMutableDictionaryRef wish = CFDictionaryCreateMutable(0, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);

	CFDictionarySetValue(wish, CFSTR("IONetworkStackUserCommand"), number);
	for (i = 0; i < 30 && !stack; i++)
		if (!(stack = IOServiceGetMatchingService(kIOMasterPortDefault, IOServiceMatching("IONetworkStack"))))
			sleep(1);
	if (!stack)
		return printf("net: BAD no IONetworkStack in the kernel\n"), 1;
	if ((rc = IOServiceOpen(stack, mach_task_self(), 0, &way)) || (rc = IOConnectSetCFProperties(way, wish)))
		return printf("net: BAD the interfaces get no names: 0x%08x\n", rc), 1;
	IOServiceClose(way);
	return 0;
}

static int list(struct port *ports)
{
	struct ifaddrs *all, *a;
	int n = 0;

	if (getifaddrs(&all))
		return 0;
	for (a = all; a && n < PORTS; a = a->ifa_next) {
		struct sockaddr_dl *link = (struct sockaddr_dl *)a->ifa_addr;

		if (!link || link->sdl_family != AF_LINK || link->sdl_alen != 6 || strncmp(a->ifa_name, "en", 2))
			continue;
		strlcpy(ports[n].name, a->ifa_name, IFNAMSIZ);
		memcpy(ports[n].mac, LLADDR(link), 6);
		ports[n++].link = 0;
	}
	freeifaddrs(all);
	return n;
}

static int look(int s, struct port *p, int *word)
{
	struct ifmediareq m;

	memset(&m, 0, sizeof m);
	strlcpy(m.ifm_name, p->name, IFNAMSIZ);
	if (ioctl(s, SIOCGIFMEDIA, &m))
		return -1;
	*word = m.ifm_active;
	return (m.ifm_status & IFM_AVALID) && (m.ifm_status & IFM_ACTIVE);
}

/* --- DHCP (RFC 2131), over bpf, since no interface has an address yet */

static unsigned sum(const unsigned char *p, int n, unsigned s)
{
	for (; n > 1; p += 2, n -= 2)
		s += p[0] << 8 | p[1];
	if (n)
		s += p[0] << 8;
	while (s >> 16)
		s = (s & 0xffff) + (s >> 16);
	return s;
}

static int ask(int bpf, const struct port *p, unsigned id, int kind, const struct lease *l)
{
	unsigned char f[14 + 20 + 8 + 300], *ip = f + 14, *udp = ip + 20, *b = udp + 8, *o = b + 240;
	unsigned c;

	memset(f, 0, sizeof f);
	memset(f, 0xff, 6);
	memcpy(f + 6, p->mac, 6);
	f[12] = 8;
	ip[0] = 0x45, ip[2] = 328 >> 8, ip[3] = 328 & 255, ip[8] = 64, ip[9] = 17;
	memset(ip + 16, 0xff, 4);
	c = ~sum(ip, 20, 0);
	ip[10] = c >> 8, ip[11] = c;
	udp[1] = 68, udp[3] = 67, udp[4] = 308 >> 8, udp[5] = 308 & 255;	/* its sum stays 0: none */
	b[0] = 1, b[1] = 1, b[2] = 6;
	b[4] = id >> 24, b[5] = id >> 16, b[6] = id >> 8, b[7] = id;
	b[10] = 0x80;							/* the answer as a broadcast */
	memcpy(b + 28, p->mac, 6);
	memcpy(b + 236, "\x63\x82\x53\x63", 4);
	*o++ = 53, *o++ = 1, *o++ = kind;
	if (kind == 3) {
		*o++ = 50, *o++ = 4, memcpy(o, &l->own, 4), o += 4;
		*o++ = 54, *o++ = 4, memcpy(o, &l->server, 4), o += 4;
	}
	*o++ = 55, *o++ = 2, *o++ = 1, *o++ = 3;
	*o = 255;
	return write(bpf, f, sizeof f) == sizeof f ? 0 : bad("a frame is not sent");
}

/* The kind of the answer in a frame, 0 when it is none to this question */
static int answer(const unsigned char *f, int n, unsigned id, struct lease *l)
{
	const unsigned char *ip = f + 14, *udp, *b, *o, *end = f + n;
	int kind = 0;

	if (n < 14 + 20 + 8 + 240 || f[12] != 8 || f[13] || ip[9] != 17)
		return 0;
	udp = ip + (ip[0] & 15) * 4, b = udp + 8;
	if (b + 240 > end || udp[2] || udp[3] != 68 || b[0] != 2 || (unsigned)(b[4] << 24 | b[5] << 16 | b[6] << 8 | b[7]) != id)
		return 0;
	memcpy(&l->own, b + 16, 4);
	for (o = b + 240; o + 1 < end && *o != 255; o += *o ? 2 + o[1] : 1) {
		if (!*o)
			continue;
		if (o + 2 + o[1] > end)
			break;
		if (o[0] == 53)
			kind = o[2];
		else if (o[1] >= 4 && (o[0] == 1 || o[0] == 3 || o[0] == 54))
			memcpy(o[0] == 1 ? &l->mask : o[0] == 3 ? &l->router : &l->server, o + 2, 4);
	}
	return kind;
}

static int lease(const struct port *p, struct lease *l)
{
	char name[16];
	struct ifreq r;
	struct timeval wait = { 1, 0 };
	unsigned one = 1, room, id = arc4random();
	unsigned char *buffer;
	int bpf = -1, i, kind = 1, tries;

	for (i = 0; i < 4 && bpf < 0; i++) {
		snprintf(name, sizeof name, "/dev/bpf%d", i);
		bpf = open(name, O_RDWR);
	}
	if (bpf < 0)
		return bad("/dev/bpf");
	memset(&r, 0, sizeof r);
	strlcpy(r.ifr_name, p->name, IFNAMSIZ);
	if (ioctl(bpf, BIOCSETIF, &r) || ioctl(bpf, BIOCIMMEDIATE, &one) || ioctl(bpf, BIOCSHDRCMPLT, &one) || ioctl(bpf, BIOCSRTIMEOUT, &wait) ||
	    ioctl(bpf, BIOCGBLEN, &room))
		return close(bpf), bad("bpf on the port");
	buffer = malloc(room);
	memset(l, 0, sizeof *l);
	for (tries = 0; tries < DHCP_TRIES; tries++) {
		double end = now() + 4;

		if (ask(bpf, p, id, kind, l))
			break;
		while (now() < end) {
			ssize_t n = read(bpf, buffer, room);
			unsigned char *at = buffer;

			while (n > 0 && at < buffer + n) {
				struct bpf_hdr *h = (struct bpf_hdr *)at;
				struct lease got = *l;
				int said = answer(at + h->bh_hdrlen, h->bh_caplen, id, &got);

				if (said == 2 && kind == 1) {
					*l = got, kind = 3, tries = -1;
					end = 0;
					break;
				}
				if (said == 5 && kind == 3) {
					*l = got;
					close(bpf), free(buffer);
					return 0;
				}
				at += BPF_WORDALIGN(h->bh_hdrlen + h->bh_caplen);
			}
		}
	}
	close(bpf), free(buffer);
	return 1;
}

static void put(struct sockaddr *to, struct in_addr a)
{
	struct sockaddr_in *s = (struct sockaddr_in *)to;

	memset(s, 0, sizeof *s);
	s->sin_len = sizeof *s, s->sin_family = AF_INET, s->sin_addr = a;
}

static int settle(int s, const struct port *p, const struct lease *l)
{
	struct ifaliasreq a;
	struct in_addr wide = { l->own.s_addr | ~l->mask.s_addr }, none = { 0 };
	struct { struct rt_msghdr h; struct sockaddr_in to[3]; } m;
	int way;

	memset(&a, 0, sizeof a);
	strlcpy(a.ifra_name, p->name, IFNAMSIZ);
	put(&a.ifra_addr, l->own), put(&a.ifra_broadaddr, wide), put(&a.ifra_mask, l->mask);
	if (ioctl(s, SIOCAIFADDR, &a))
		return bad("the address is not taken");
	if (!l->router.s_addr)
		return 0;
	memset(&m, 0, sizeof m);
	m.h.rtm_msglen = sizeof m, m.h.rtm_version = RTM_VERSION, m.h.rtm_type = RTM_ADD, m.h.rtm_seq = 1;
	m.h.rtm_flags = RTF_UP | RTF_GATEWAY | RTF_STATIC, m.h.rtm_addrs = RTA_DST | RTA_GATEWAY | RTA_NETMASK;
	put((struct sockaddr *)&m.to[0], none), put((struct sockaddr *)&m.to[1], l->router), put((struct sockaddr *)&m.to[2], none);
	way = socket(PF_ROUTE, SOCK_RAW, 0);
	if (way < 0 || (write(way, &m, sizeof m) != sizeof m && errno != EEXIST))
		printf("net: no way beyond the own network: %s\n", strerror(errno));
	close(way);
	return 0;
}

/* --- HTTP */

static int connected(const char *host, int port)
{
	struct sockaddr_in to;
	struct timeval wait = { 60, 0 };
	int s = socket(AF_INET, SOCK_STREAM, 0), room = 1 << 18;

	put((struct sockaddr *)&to, (struct in_addr){ inet_addr(host) });
	to.sin_port = htons(port);
	setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof wait), setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &wait, sizeof wait);
	setsockopt(s, SOL_SOCKET, SO_RCVBUF, &room, sizeof room), setsockopt(s, SOL_SOCKET, SO_SNDBUF, &room, sizeof room);
	if (connect(s, (struct sockaddr *)&to, sizeof to)) {
		bad("no connection");
		close(s);
		return -1;
	}
	return s;
}

static int all(int s, const void *data, size_t n)
{
	const char *p = data;

	while (n) {
		ssize_t w = write(s, p, n);

		if (w <= 0)
			return 1;
		p += w, n -= w;
	}
	return 0;
}

/* The answer's status, its body's first bytes in `keep` and, when wanted, its sum; the length of the body in *size, -1 when it was cut */
static int hear(int s, char *keep, size_t room, unsigned char *digest, long long *size)
{
	static char buffer[1 << 16];
	char head[4096], *end = 0, *length;
	size_t have = 0;
	long long want = -1, got = 0;
	ssize_t n;
	int status = 0;
	CC_SHA256_CTX c;

	CC_SHA256_Init(&c);
	while (!end && have < sizeof head - 1 && (n = read(s, head + have, sizeof head - 1 - have)) > 0) {
		have += n, head[have] = 0;
		end = strstr(head, "\r\n\r\n");
	}
	if (!end)
		return 0;
	sscanf(head, "HTTP/%*s %d", &status);
	if ((length = strcasestr(head, "content-length:")) && length < end)
		want = atoll(length + 15);
	n = have - (end + 4 - head);
	memcpy(buffer, end + 4, n);
	memset(keep, 0, room);
	if (!n && want)						/* the head came alone */
		n = read(s, buffer, sizeof buffer);
	while (n > 0) {
		if ((size_t)got < room - 1)
			memcpy(keep + got, buffer, (size_t)n < room - 1 - got ? (size_t)n : room - 1 - (size_t)got);
		CC_SHA256_Update(&c, buffer, (CC_LONG)n);
		if ((got += n) == want)
			break;
		n = read(s, buffer, sizeof buffer);
	}
	CC_SHA256_Final(digest, &c);
	*size = want < 0 || got == want ? got : -1;
	return status;
}

static void words(const unsigned char *digest, char *to)
{
	int i;

	for (i = 0; i < CC_SHA256_DIGEST_LENGTH; i++)
		sprintf(to + 2 * i, "%02x", digest[i]);
}

int main(int argc, char **argv)
{
	static char piece[1 << 16];
	struct port ports[PORTS];
	struct lease l;
	char host[64], path[256], line[512], keep[256], hex[65];
	unsigned char digest[CC_SHA256_DIGEST_LENGTH];
	int number = 80, count, i, s, linked = 0, chosen = -1, word, status;
	long long size, mib = argc > 2 ? atoll(argv[2]) : 0, sent;
	double began, end;
	CC_SHA256_CTX c;

	setvbuf(stdout, 0, _IOLBF, 0);
	if (argc < 2 || sscanf(argv[1], "http://%63[0-9.]:%d%255s", host, &number, path) != 3)
		return fprintf(stderr, "usage: net http://<address>:<port>/<path> [<MiB to send>]\n"), 2;
	if (name_them())
		return 1;
	for (count = i = 0; i < 20 && !(count = list(ports)); i++)
		sleep(1);
	if (!count)
		return printf("net: BAD no Ethernet interface\n"), 1;
	s = socket(AF_INET, SOCK_DGRAM, 0);
	for (i = 0; i < count; i++) {
		struct ifreq r;

		memset(&r, 0, sizeof r);
		strlcpy(r.ifr_name, ports[i].name, IFNAMSIZ);
		if (ioctl(s, SIOCGIFFLAGS, &r) || (r.ifr_flags |= IFF_UP, ioctl(s, SIOCSIFFLAGS, &r)))
			printf("net: BAD %s is not switched on: %s\n", ports[i].name, strerror(errno));
	}
	for (began = now(); now() < began + LINK_WAIT && linked < count; usleep(250000))
		for (linked = i = 0; i < count; i++)
			linked += ports[i].link = look(s, &ports[i], &word) == 1;
	for (i = 0; i < count; i++) {
		unsigned char *m = ports[i].mac;

		word = 0;
		look(s, &ports[i], &word);
		printf("net: %s %02x:%02x:%02x:%02x:%02x:%02x %s, media 0x%x\n", ports[i].name, m[0], m[1], m[2], m[3], m[4], m[5],
		    ports[i].link ? "has a link" : "has no link", word);
	}
	for (began = now(); chosen < 0 && now() < began + DHCP_WAIT; usleep(250000))
		for (i = 0; i < count && chosen < 0; i++)
			if (look(s, &ports[i], &word) == 1 && !lease(&ports[i], &l) && !settle(s, &ports[i], &l))
				chosen = i;
	if (chosen < 0)
		return printf("net: BAD no port has an address after %d s\n", DHCP_WAIT), 1;
	strlcpy(line, inet_ntoa(l.own), 32);
	printf("net: %s has %s by DHCP", ports[chosen].name, line);
	printf(" from %s after %.0f s\n", inet_ntoa(l.server), now() - began);

	began = now();
	if ((s = connected(host, number)) < 0)
		return 1;
	snprintf(line, sizeof line, "GET %s HTTP/1.0\r\nHost: %s\r\n\r\n", path, host);
	if (all(s, line, strlen(line)))
		return bad("the question is not sent");
	status = hear(s, keep, sizeof keep, digest, &size);
	close(s), end = now();
	if (status != 200 || size < 0)
		return printf("net: BAD status %d, the file did not come whole\n", status), 1;
	words(digest, hex);
	printf("net: fetched %lld bytes in %.1f s, %.1f MB/s, sha256 %s\n", size, end - began, size / 1e6 / (end - began), hex);
	if (!mib)
		return 0;

	if (!strrchr(path, '/') || (s = connected(host, number)) < 0)
		return 1;
	*strrchr(path, '/') = 0;
	snprintf(line, sizeof line, "POST %s/put/sent HTTP/1.0\r\nHost: %s\r\nContent-Length: %lld\r\n\r\n", path, host, mib << 20);
	began = now();
	CC_SHA256_Init(&c);
	if (all(s, line, strlen(line)))
		return bad("the question is not sent");
	for (sent = 0; sent < mib << 20; sent += sizeof piece) {
		for (i = 0; i < (int)sizeof piece; i += 4)
			*(unsigned *)(piece + i) = arc4random();
		CC_SHA256_Update(&c, piece, sizeof piece);
		if (all(s, piece, sizeof piece))
			return bad("not all is sent");
	}
	CC_SHA256_Final(digest, &c);
	words(digest, hex);
	status = hear(s, keep, sizeof keep, digest, &size);
	close(s), end = now();
	if (status != 200 || strncmp(keep, hex, 64))
		return printf("net: BAD status %d, sent %s, arrived %.64s\n", status, hex, keep), 1;
	printf("net: sent %lld bytes in %.1f s, %.1f MB/s, the sum there is the same\n", sent, end - began, sent / 1e6 / (end - began));
	return 0;
}
