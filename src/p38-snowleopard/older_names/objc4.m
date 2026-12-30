/* Names of the runtime of Mac OS X 10.5 that 10.6's has no more in its 64-bit form: Foundation, AppKit and PreferencePanes of 10.5 take them. */
#include <objc/objc-auto.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

void objc_collect_if_needed(unsigned long);
const char *NXUniqueStringWithLength(const char *, int);
const char *NXUniqueString(const char *);
const char *NXUniqueStringNoCopy(const char *);
char *NXCopyStringBuffer(const char *);

/* OBJC_GENERATIONAL of 10.5 is 1; without it the collection is a full one */
void
objc_collect_if_needed(unsigned long options)
{
	objc_collect(options & 1 ? OBJC_COLLECT_IF_NEEDED | OBJC_RATIO_COLLECTION : OBJC_EXHAUSTIVE_COLLECTION);
}

/* one copy of each string, kept for good: equal strings have equal addresses */
struct unique {
	struct unique *next;
	size_t length;
	const char *text;
};
static struct unique *strings[1024];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static const char *
unique(const char *text, size_t length, int copy)
{
	struct unique *u, **slot;
	unsigned int h = 5381;
	size_t i;
	for (i = 0; i < length; i++) {
		h = h * 33 + (unsigned char)text[i];
	}
	slot = &strings[h % (sizeof(strings) / sizeof(strings[0]))];
	pthread_mutex_lock(&lock);
	for (u = *slot; u != NULL && (u->length != length || memcmp(u->text, text, length) != 0); u = u->next) {
	}
	if (u == NULL && (u = malloc(sizeof(*u))) != NULL) {
		if (copy) {
			char *own = malloc(length + 1);
			memcpy(own, text, length);
			own[length] = 0;
			text = own;
		}
		u->text = text;
		u->length = length;
		u->next = *slot;
		*slot = u;
	}
	pthread_mutex_unlock(&lock);
	return u != NULL ? u->text : NULL;
}

const char *
NXUniqueStringWithLength(const char *text, int length)
{
	return text != NULL ? unique(text, length, 1) : NULL;
}

const char *
NXUniqueString(const char *text)
{
	return text != NULL ? unique(text, strlen(text), 1) : NULL;
}

const char *
NXUniqueStringNoCopy(const char *text)
{
	return text != NULL ? unique(text, strlen(text), 0) : NULL;
}

char *
NXCopyStringBuffer(const char *text)
{
	return strdup(text);
}
