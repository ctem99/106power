/* usage: cksum [FILE ...]: prints for each file, or for what comes in, the check sum and the number of bytes that cksum(1) prints:
 * the CRC of POSIX with the polynomial 0x04C11DB7, over the bytes and then their number, the lowest byte first. */
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

static unsigned table[256];

static int sum(int fd, const char *name)
{
	static unsigned char buffer[65536];
	unsigned crc = 0;
	unsigned long long size = 0, left;
	ssize_t n, i;

	while ((n = read(fd, buffer, sizeof(buffer))) > 0) {
		for (i = 0; i < n; i++)
			crc = crc << 8 ^ table[crc >> 24 ^ buffer[i]];
		size += n;
	}
	if (n < 0) {
		perror(name);
		return 1;
	}
	for (left = size; left; left >>= 8)
		crc = crc << 8 ^ table[crc >> 24 ^ (left & 0xFF)];
	printf("%u %llu%s%s\n", ~crc, size, *name ? " " : "", name);
	return 0;
}

int main(int argc, char **argv)
{
	unsigned i, bit, c;
	int fd, failed = 0;

	for (i = 0; i < 256; i++) {
		for (c = i << 24, bit = 0; bit < 8; bit++)
			c = c << 1 ^ (c & 0x80000000 ? 0x04C11DB7 : 0);
		table[i] = c;
	}
	if (argc < 2)
		return sum(0, "");
	for (i = 1; i < (unsigned)argc; i++) {
		if ((fd = open(argv[i], O_RDONLY)) < 0) {
			perror(argv[i]);
			failed = 1;
			continue;
		}
		failed |= sum(fd, argv[i]);
		close(fd);
	}
	return failed;
}
