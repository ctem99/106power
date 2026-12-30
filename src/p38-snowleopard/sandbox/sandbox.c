/* The sandbox functions of libSystem, written from <sandbox.h> and what Mac OS X 10.6's libSystem calls: Apple publishes no source.
 * A profile is compiled by libsandbox.1.dylib, opened when it is asked for; the kernel's policy keeps it. Without either, sandbox_init
 * says so in its message and returns -1, as Apple's does. */
#include <sandbox.h>

#include <dlfcn.h>
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

#ifndef SANDBOX_NAMED_BUILTIN
#define SANDBOX_NAMED_BUILTIN 0x0002
#define SANDBOX_NAMED_EXTERNAL 0x0003
#endif

extern int __sandbox_ms(const char *policy, int call, void *argument);        /* libsyscall's */

const char kSBXProfileNoInternet[] = "no-internet";
const char kSBXProfileNoNetwork[] = "no-network";
const char kSBXProfileNoWrite[] = "no-write";
const char kSBXProfileNoWriteExceptTemporary[] = "no-write-except-temporary";
const char kSBXProfilePureComputation[] = "pure-computation";

static char unknown[] = "(unknown failure)";

static int
builtin(const char *profile, char **error)
{
	uint64_t arguments[2] = {0, (uint64_t)(uintptr_t)profile};
	if (__sandbox_ms("Sandbox", 1, arguments) != 0) {
		asprintf(error, "%s", strerror(errno));
		return -1;
	}
	return 0;
}

int
sandbox_init(const char *profile, uint64_t flags, char **errorbuf)
{
	static const char *const compilers[] = {"sandbox_compile_string", "sandbox_compile_named", NULL, "sandbox_compile_file"};
	char *local = NULL, **error = errorbuf != NULL ? errorbuf : &local;
	void *library, *(*compile)(const char *, uint64_t, char **), *compiled;
	int (*apply)(void *), result = -1;
	void (*release)(void *);

	*error = NULL;
	if (flags == SANDBOX_NAMED_BUILTIN) {
		result = builtin(profile, error);
	} else if (flags > SANDBOX_NAMED_EXTERNAL) {
		asprintf(error, "%s", "Invalid flags");
	} else if ((library = dlopen("libsandbox.1.dylib", RTLD_LAZY | RTLD_LOCAL | RTLD_FIRST)) == NULL) {
		asprintf(error, "%s", dlerror());
	} else {
		compile = (void *(*)(const char *, uint64_t, char **))dlsym(library, compilers[flags]);
		if (compile == NULL) {
			asprintf(error, "%s", dlerror());
		} else if ((compiled = compile(profile, 0, error)) != NULL) {
			apply = (int (*)(void *))dlsym(library, "sandbox_apply");
			if (apply == NULL) {
				asprintf(error, "%s", dlerror());
			} else if ((result = apply(compiled)) != 0) {
				result = -1;
				asprintf(error, "%s", strerror(errno));
			}
			release = (void (*)(void *))dlsym(library, "sandbox_free_profile");
			if (release != NULL) {
				release(compiled);
			}
		}
		dlclose(library);
	}
	if (result != 0 && *error == NULL) {
		*error = unknown;
	}
	if (error == &local) {
		sandbox_free_error(local);
	}
	return result;
}

void
sandbox_free_error(char *errorbuf)
{
	if (errorbuf != unknown) {
		free(errorbuf);
	}
}

/* 0: allowed; 1: denied; -1: not known, with errno */
int
sandbox_check(pid_t pid, const char *operation, enum sandbox_filter_type type, ...)
{
	uint64_t allowed[1] = {0}, arguments[5] = {0};
	va_list more;

	if ((unsigned int)type > SANDBOX_FILTER_LOCAL_NAME) {
		errno = EINVAL;
		return -1;
	}
	arguments[0] = (uint64_t)(uintptr_t)allowed;
	arguments[1] = (uint64_t)(int64_t)pid;
	arguments[2] = (uint64_t)(uintptr_t)operation;
	if (type != SANDBOX_FILTER_NONE) {
		static const int kinds[] = {0, 1, 4, 5};
		va_start(more, type);
		arguments[3] = kinds[type];
		arguments[4] = (uint64_t)(uintptr_t)va_arg(more, void *);
		va_end(more);
	}
	if (__sandbox_ms("Sandbox", 2, arguments) != 0) {
		return -1;
	}
	return allowed[0] != 0;
}
