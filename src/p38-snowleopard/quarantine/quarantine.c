/* The quarantine functions of libSystem, written from their interface: Apple publishes no source. Results, limits and the text of a
 * label are those of Mac OS X 10.6. The marks themselves are kept by a policy in the kernel; without it each call that
 * needs it returns QTN_UNAVAILABLE, as Apple's functions do. */
#include "quarantine.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LABEL_MAX 384           /* a label's text with its final 0 */
#define IDENTIFIER_MAX 256
#define METADATA_MAX 64

struct _qtn_file {
	char identifier[IDENTIFIER_MAX];
	time_t timestamp;
	char metadata[METADATA_MAX];
	size_t metadata_size;
};

struct _qtn_proc {
	char identifier[IDENTIFIER_MAX];
	char metadata[METADATA_MAX];
	size_t metadata_size;
	char *path_exclusion_pattern;
};

const char *qtn_xattr_name = "com.apple.quarantine";
const char *qtn_label_name = "com.apple.quarantine";

/* The policy's calls. A 32-bit kernel interface gives each argument 64 bits: a pointer and a size of a 64-bit program as they are */
extern int __mac_syscall(const char *policy, int call, void *argument);
#define POLICY "Quarantine"
enum { GET_PATH = 0x50, SET_PATH, GET_FD, SET_FD, GET_PROCESS, SET_PROCESS = 0x57, GET_MOUNT_POINT, SET_MOUNT_POINT };

static int
call(int number, uint64_t a, uint64_t b, uint64_t c, uint64_t d)
{
	uint64_t arguments[4] = {a, b, c, d};
	if (__mac_syscall(POLICY, number, arguments) == 0) {
		return 0;
	}
	switch (errno) {
	case ENOATTR:
	case ENODATA: return QTN_NOT_QUARANTINED;
	case ENOPOLICY: return QTN_UNAVAILABLE;
	default: return errno;
	}
}
#define ADDRESS(p) ((uint64_t)(uintptr_t)(p))

/* the calls by themselves, which 10.6.8 gives too: 0, or -1 with errno */
#define RAW(name, number, types, ...) \
	int __qtn_syscall_quarantine_##name types; \
	int __qtn_syscall_quarantine_##name types { uint64_t arguments[4] = {__VA_ARGS__}; return __mac_syscall(POLICY, number, arguments); }
RAW(getinfo_path, GET_PATH, (const char *path, size_t *size, char *label), ADDRESS(path), ADDRESS(size), ADDRESS(label))
RAW(setinfo_path, SET_PATH, (const char *path, size_t size, const char *label), ADDRESS(path), size, ADDRESS(label))
RAW(getinfo_fd, GET_FD, (int fd, size_t *size, char *label), fd, ADDRESS(size), ADDRESS(label))
RAW(setinfo_fd, SET_FD, (int fd, size_t size, const char *label), fd, size, ADDRESS(label))
RAW(getinfo_mount_point, GET_MOUNT_POINT, (const char *path, size_t *size, char *label), ADDRESS(path), ADDRESS(size), ADDRESS(label))
RAW(setinfo_mount_point, SET_MOUNT_POINT, (const char *path, size_t size, const char *label), ADDRESS(path), size, ADDRESS(label))
RAW(getprocinfo, GET_PROCESS, (size_t *length, char *identifier, size_t *size, char *metadata), ADDRESS(length), ADDRESS(identifier), ADDRESS(size), ADDRESS(metadata))
RAW(setprocinfo, SET_PROCESS, (const char *identifier, size_t size, const void *metadata, const char *pattern), ADDRESS(identifier), size, ADDRESS(metadata), ADDRESS(pattern))

const char *
_qtn_error(int error)
{
	switch (error) {
	case QTN_NOT_QUARANTINED: return "Item not quarantined";
	case QTN_UNAVAILABLE: return "Quarantine is unavailable";
	default: return strerror(error);
	}
}

/* A label keeps ; and the like in a string as \xNN. Both return the length wanted, more than there is room for when it is cut */
static size_t
encode(const char *from, size_t length, char *to, size_t room)
{
	size_t at = 0, i;
	for (i = 0; i < length; i++) {
		unsigned char c = from[i];
		if (c <= ' ' || c >= 0x7f || strchr("/,:;{}[]$\"\\", c) != NULL) {
			char text[5];
			snprintf(text, sizeof(text), "\\x%02x", c);
			if (at + 4 <= room) {
				memcpy(to + at, text, 4);
			}
			at += 4;
		} else {
			if (at < room) {
				to[at] = c;
			}
			at++;
		}
	}
	return at;
}

static int
digit(char c)
{
	return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static size_t
decode(const char *from, size_t length, char *to, size_t room)
{
	size_t at = 0, i;
	for (i = 0; i < length; i++) {
		char c = from[i];
		if (c == '\\' && i + 3 < length && from[i + 1] == 'x' && digit(from[i + 2]) >= 0 && digit(from[i + 3]) >= 0) {
			c = (char)(digit(from[i + 2]) << 4 | digit(from[i + 3]));
			i += 3;
		}
		if (at < room) {
			to[at] = c;
		}
		at++;
	}
	return at;
}

/* one text after another into a buffer that may be too small */
struct text {
	char *at, *end;
	size_t length;
};

static void
put(struct text *t, const char *what, size_t length, int encoded)
{
	size_t room = t->end - t->at, n;
	if (encoded) {
		n = encode(what, length, t->at, room);
	} else {
		n = length;
		memcpy(t->at, what, n < room ? n : room);
	}
	t->length += n;
	t->at += n < room ? n : room;
}

static int
finish(struct text *t, char *data, size_t *size)
{
	size_t room = *size;
	*size = t->length + 1;
	if (t->length < room) {
		data[t->length] = 0;
		return 0;
	}
	if (room > 0) {
		data[room - 1] = 0;
	}
	return ERANGE;
}

/* files: q/<flags>;<time>;<identifier>;<metadata> */

qtn_file_t
_qtn_file_alloc(void)
{
	return calloc(1, sizeof(struct _qtn_file));
}

void
_qtn_file_init(qtn_file_t q)
{
	memset(q, 0, sizeof(*q));
}

void
_qtn_file_free(qtn_file_t q)
{
	free(q);
}

qtn_file_t
_qtn_file_clone(qtn_file_t q)
{
	qtn_file_t copy = malloc(sizeof(*copy));
	if (copy != NULL) {
		*copy = *q;
	}
	return copy;
}

int
_qtn_file_init_with_data(qtn_file_t q, const void *data, size_t size)
{
	const char *at = data, *end = at + size, *next;
	char head[18];
	unsigned int flags, stamp;
	size_t n;

	if (size > INT32_MAX) {
		return ERANGE;
	}
	if (size < sizeof(head) - 1) {
		return EINVAL;
	}
	memcpy(head, at, sizeof(head) - 1);
	head[sizeof(head) - 1] = 0;
	/* of the flags only 0 is known */
	if (sscanf(head, "q/%04x;%08x;", &flags, &stamp) != 2 || flags != 0) {
		return EINVAL;
	}
	at += strlen("q/0000;00000000;");
	next = memchr(at, ';', end - at);
	if (next == NULL) {
		return EINVAL;
	}
	n = decode(at, next - at, q->identifier, IDENTIFIER_MAX);
	if (n >= IDENTIFIER_MAX) {
		return ERANGE;
	}
	q->identifier[n] = 0;
	q->timestamp = stamp;
	at = next + 1;
	next = memchr(at, 0, end - at);
	n = decode(at, (next != NULL ? next : end) - at, q->metadata, METADATA_MAX);
	if (n > METADATA_MAX) {
		return ERANGE;
	}
	q->metadata_size = n;
	return 0;
}

int
_qtn_file_to_data(qtn_file_t q, char *data, size_t *size)
{
	struct text t = {data, data + *size, 0};
	char head[20];
	int n = snprintf(head, sizeof(head), "q/%04x;%08x;", 0, (unsigned int)q->timestamp);
	put(&t, head, n, 0);
	put(&t, q->identifier, strlen(q->identifier), 1);
	put(&t, ";", 1, 0);
	put(&t, q->metadata, q->metadata_size, 1);
	return finish(&t, data, size);
}

static int
get(qtn_file_t q, int number, uint64_t what)
{
	char label[LABEL_MAX];
	uint64_t size = sizeof(label);
	int error;
	memset(label, 0, sizeof(label));
	error = call(number, what, ADDRESS(&size), ADDRESS(label), 0);
	return error != 0 ? error : _qtn_file_init_with_data(q, label, strlen(label));
}

/* without a label the mark is taken off */
static int
set(qtn_file_t q, int number, uint64_t what)
{
	char label[LABEL_MAX];
	size_t size = sizeof(label);
	if (q == NULL) {
		return call(number, what, sizeof("q/"), ADDRESS("q/"), 0);
	}
	if (_qtn_file_to_data(q, label, &size) != 0) {
		return ERANGE;
	}
	return call(number, what, size, ADDRESS(label), 0);
}

int
_qtn_file_init_with_path(qtn_file_t q, const char *path)
{
	return get(q, GET_PATH, ADDRESS(path));
}

int
_qtn_file_init_with_fd(qtn_file_t q, int fd)
{
	return get(q, GET_FD, fd);
}

int
_qtn_file_init_with_mount_point(qtn_file_t q, const char *path)
{
	return get(q, GET_MOUNT_POINT, ADDRESS(path));
}

int
_qtn_file_apply_to_path(qtn_file_t q, const char *path)
{
	return set(q, SET_PATH, ADDRESS(path));
}

int
_qtn_file_apply_to_fd(qtn_file_t q, int fd)
{
	return set(q, SET_FD, fd);
}

int
_qtn_file_apply_to_mount_point(qtn_file_t q, const char *path)
{
	return set(q, SET_MOUNT_POINT, ADDRESS(path));
}

const char *
_qtn_file_get_identifier(qtn_file_t q)
{
	return q->identifier;
}

int
_qtn_file_set_identifier(qtn_file_t q, const char *identifier)
{
	if (strlen(identifier) >= IDENTIFIER_MAX) {
		return ERANGE;
	}
	strcpy(q->identifier, identifier);
	return 0;
}

time_t
_qtn_file_get_timestamp(qtn_file_t q)
{
	return q->timestamp;
}

int
_qtn_file_set_timestamp(qtn_file_t q, time_t timestamp)
{
	q->timestamp = timestamp;
	return 0;
}

const void *
_qtn_file_get_metadata(qtn_file_t q)
{
	return q->metadata;
}

size_t
_qtn_file_get_metadata_size(qtn_file_t q)
{
	return q->metadata_size;
}

int
_qtn_file_set_metadata(qtn_file_t q, const void *metadata, size_t size)
{
	if (size > METADATA_MAX) {
		return ERANGE;
	}
	memcpy(q->metadata, metadata, size);
	q->metadata_size = size;
	return 0;
}

/* programs: q/<flags>;<identifier>;<pattern of the paths that are left out> */

qtn_proc_t
_qtn_proc_alloc(void)
{
	return calloc(1, sizeof(struct _qtn_proc));
}

void
_qtn_proc_init(qtn_proc_t q)
{
	free(q->path_exclusion_pattern);
	memset(q, 0, sizeof(*q));
}

void
_qtn_proc_free(qtn_proc_t q)
{
	if (q != NULL) {
		free(q->path_exclusion_pattern);
		free(q);
	}
}

qtn_proc_t
_qtn_proc_clone(qtn_proc_t q)
{
	qtn_proc_t copy = malloc(sizeof(*copy));
	if (copy == NULL) {
		return NULL;
	}
	*copy = *q;
	if (q->path_exclusion_pattern != NULL && (copy->path_exclusion_pattern = strdup(q->path_exclusion_pattern)) == NULL) {
		free(copy);
		return NULL;
	}
	return copy;
}

int
_qtn_proc_init_with_data(qtn_proc_t q, const void *data, size_t size)
{
	const char *at = data, *end = at + size, *next;
	char head[8];
	unsigned int flags;
	size_t n;

	_qtn_proc_init(q);
	if (size < sizeof(head) - 1) {
		return EINVAL;
	}
	memcpy(head, at, sizeof(head) - 1);
	head[sizeof(head) - 1] = 0;
	if (sscanf(head, "q/%04x;", &flags) != 1 || flags != 0) {
		return EINVAL;
	}
	at += sizeof(head) - 1;
	next = memchr(at, ';', end - at);
	if (next == NULL) {
		return EINVAL;
	}
	n = decode(at, next - at, q->identifier, IDENTIFIER_MAX);
	if (n >= IDENTIFIER_MAX) {
		return ERANGE;
	}
	q->identifier[n] = 0;
	at = next + 1;
	next = memchr(at, 0, end - at);
	n = (next != NULL ? next : end) - at;
	if (n > 0) {
		q->path_exclusion_pattern = malloc(n + 1);
		if (q->path_exclusion_pattern == NULL) {
			return ENOMEM;
		}
		q->path_exclusion_pattern[decode(at, n, q->path_exclusion_pattern, n)] = 0;
	}
	return 0;
}

int
_qtn_proc_to_data(qtn_proc_t q, char *data, size_t *size)
{
	struct text t = {data, data + *size, 0};
	put(&t, "q/0000;", 7, 0);
	put(&t, q->identifier, strlen(q->identifier), 1);
	put(&t, ";", 1, 0);
	if (q->path_exclusion_pattern != NULL) {
		put(&t, q->path_exclusion_pattern, strlen(q->path_exclusion_pattern), 1);
	}
	return finish(&t, data, size);
}

int
_qtn_proc_init_with_self(qtn_proc_t q)
{
	char identifier[4 * IDENTIFIER_MAX + 1], metadata[4 * METADATA_MAX + 1];
	uint64_t length = sizeof(identifier), size = sizeof(metadata);
	size_t n;
	int error;

	_qtn_proc_init(q);
	error = call(GET_PROCESS, ADDRESS(&length), ADDRESS(identifier), ADDRESS(&size), ADDRESS(metadata));
	if (error != 0) {
		return error;
	}
	n = decode(identifier, length, q->identifier, IDENTIFIER_MAX);
	if (n >= IDENTIFIER_MAX) {
		return ERANGE;
	}
	q->identifier[n] = 0;
	n = decode(metadata, size, q->metadata, METADATA_MAX);
	if (n > METADATA_MAX) {
		return ERANGE;
	}
	q->metadata_size = n;
	return 0;
}

int
_qtn_proc_apply_to_self(qtn_proc_t q)
{
	if (q->identifier[0] == 0) {
		return EINVAL;
	}
	return call(SET_PROCESS, ADDRESS(q->identifier), q->metadata_size, ADDRESS(q->metadata), ADDRESS(q->path_exclusion_pattern));
}

const char *
_qtn_proc_get_identifier(qtn_proc_t q)
{
	return q->identifier;
}

int
_qtn_proc_set_identifier(qtn_proc_t q, const char *identifier)
{
	if (strlen(identifier) >= IDENTIFIER_MAX) {
		return ERANGE;
	}
	strcpy(q->identifier, identifier);
	return 0;
}

const void *
_qtn_proc_get_metadata(qtn_proc_t q)
{
	return q->metadata;
}

size_t
_qtn_proc_get_metadata_size(qtn_proc_t q)
{
	return q->metadata_size;
}

int
_qtn_proc_set_metadata(qtn_proc_t q, const void *metadata, size_t size)
{
	q->metadata_size = 0;
	if (size > METADATA_MAX) {
		return ERANGE;
	}
	memcpy(q->metadata, metadata, size);
	q->metadata_size = size;
	return 0;
}

const char *
_qtn_proc_get_path_exclusion_pattern(qtn_proc_t q)
{
	return q->path_exclusion_pattern;
}

int
_qtn_proc_set_path_exclusion_pattern(qtn_proc_t q, const char *pattern)
{
	char *copy = NULL;
	if (pattern != NULL && (copy = strdup(pattern)) == NULL) {
		return ENOMEM;
	}
	free(q->path_exclusion_pattern);
	q->path_exclusion_pattern = copy;
	return 0;
}
