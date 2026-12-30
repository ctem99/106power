// A second cfprefsd: CoreFoundation of macOS 27 holds the whole service, /usr/sbin/cfprefsd only calls it. Apple's
// program itself is started by launchd alone.
//   settings agent | settings daemon
#include "trial.h"
#include <stdlib.h>
#include <string.h>

extern int __CFXPreferencesDaemon_main(int argc, char **argv);

int main(int argc, char **argv)
{
	if (argc == 2 && !strcmp(argv[1], "daemon"))
		setenv(SYSTEM_SERVICE, "1", 1);
	return __CFXPreferencesDaemon_main(argc, argv);
}
