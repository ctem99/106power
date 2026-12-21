/* usage: primes N: how many primes lie below N, the largest and the sum of all, by trial division up to the square
 * root, which the floating point unit computes. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static int prime(unsigned n)
{
	unsigned d, last = (unsigned)sqrt((double)n);

	if (n < 2)
		return 0;
	for (d = 2; d <= last; d++)
		if (n % d == 0)
			return 0;
	return 1;
}

int main(int argc, char **argv)
{
	unsigned n, limit, count = 0, largest = 0;
	unsigned long long sum = 0;

	if (argc != 2 || (limit = strtoul(argv[1], NULL, 10)) < 3) {
		fprintf(stderr, "usage: primes N\n");
		return 2;
	}
	for (n = 0; n < limit; n++)
		if (prime(n)) {
			count++;
			largest = n;
			sum += n;
		}
	printf("%u primes below %u, the largest %u, their sum %llu\n", count, limit, largest, sum);
	return 0;
}
