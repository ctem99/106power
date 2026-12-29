/* What dyld's own copy of Libc and of the C++ library needs of threads. dyld holds a lock around all it does (dyldLock.cpp), so what they
 * would keep apart by thread is there once, and their locks have nothing to do. Libc's thread functions would bring a second
 * malloc beside dyld's (dyldNew.cpp). */
#include <errno.h>
#include <pthread.h>

int __is_threaded = 0;

/* Libc's assembly: it makes the register of the running thread point at the thread */
extern void __pthread_set_self(void *);
void _pthread_set_self(void *);
void cthread_set_self(void *);
void *ur_cthread_self(void);

/* Libc's own abort, of which dyld has another (glue.c) */
extern void abort(void) __attribute__((noreturn));
void __abort(void);
void
__abort(void)
{
	abort();
}

/* What a program's start file gives to Libc. Nothing in dyld asks for them; Libc's file that names the program has all in one */
char **environ;
char *__progname;
int NXArgc;
char **NXArgv;
const int _mh_execute_header = 0;
void *_Block_copy(const void *);
void *
_Block_copy(const void *block)
{
	return (void *)block;
}

static void *only[1024];        /* stands for a struct _pthread, which is smaller */
#define KEYS 16
static const void *values[KEYS];
static int keys;

void
_pthread_set_self(void *thread)
{
	__pthread_set_self(thread != 0 ? thread : only);
}

void
cthread_set_self(void *self)
{
}

void *
ur_cthread_self(void)
{
	return only;
}

int
pthread_mutex_lock(pthread_mutex_t *mutex)
{
	return 0;
}

int
pthread_mutex_unlock(pthread_mutex_t *mutex)
{
	return 0;
}

int
pthread_mutex_destroy(pthread_mutex_t *mutex)
{
	return 0;
}

int
pthread_once(pthread_once_t *control, void (*function)(void))
{
	static const long done = 0x4f4e4345;    /* as Libc marks it */
	if (*(long *)control != done) {
		*(long *)control = done;
		function();
	}
	return 0;
}

int
pthread_key_create(pthread_key_t *key, void (*destructor)(void *))
{
	if (keys == KEYS) {
		return EAGAIN;
	}
	*key = keys++;
	return 0;
}

int
pthread_key_delete(pthread_key_t key)
{
	return 0;
}

void *
pthread_getspecific(pthread_key_t key)
{
	return (void *)values[key];
}

int
pthread_setspecific(pthread_key_t key, const void *value)
{
	values[key] = value;
	return 0;
}
