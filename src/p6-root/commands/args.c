/* Prints how many arguments it got and each of them in brackets. */
#include <stdio.h>

int main(int argc, char **argv)
{
	int i;

	printf("%d arguments\n", argc - 1);
	for (i = 1; i < argc; i++)
		printf("%d [%s]\n", i, argv[i]);
	return 0;
}
