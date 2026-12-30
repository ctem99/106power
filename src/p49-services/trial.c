// Put into every program of the trial on this Mac:
// - libxpc takes the answers of a service manager that is not process 1. The byte is the one that libxpc of 27.2.1
//   (26B131) sets for its own unit test (section __TEXT,__libxpcunittest);
// - the user's home folder is the one HOME names, for CoreFoundation's preferences too, which take it from the user
//   database;
// - a service with SYSTEM_SERVICE in its environment takes itself for root's: in its test mode cfprefsd is by that
//   the service of all users. It gets no right by it.
#include "trial.h"
#include <pwd.h>
#include <stdint.h>
#include <stdlib.h>
#include <unistd.h>

enum { LIBXPC = 1, ANY_PROCESS_ANSWERS = 0x58 };

struct once {
	long once;
	void *memory;
};

extern struct once _os_alloc_once_table[];

__attribute__((constructor)) static void any_process_answers(void)
{
	uint8_t *libxpc = _os_alloc_once_table[LIBXPC].memory;
	if (libxpc)
		libxpc[ANY_PROCESS_ANSWERS] = 1;
}

static struct passwd *own_home(struct passwd *user)
{
	char *home = getenv("HOME");
	if (user && user->pw_uid == geteuid() && home)
		user->pw_dir = home;
	return user;
}

static struct passwd *by_number(uid_t uid)
{
	return own_home(getpwuid(uid));
}

static struct passwd *by_name(const char *name)
{
	return own_home(getpwnam(name));
}

static uid_t real_user(void)
{
	return getenv(SYSTEM_SERVICE) ? 0 : getuid();
}

__attribute__((used, section("__DATA,__interpose"))) static const struct {
	const void *with, *instead;
} calls[] = { { by_number, getpwuid }, { by_name, getpwnam }, { real_user, getuid } };
