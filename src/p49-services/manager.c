// A service manager for the programs it starts, on this Mac: their bootstrap port is its own, and it answers the look-up
// messages of macOS 27's libxpc from a list of permitted names.
//   manager [-v] [-i <library put into every program>] <list> <program> [<argument>...]
// A line of the list, its fields separated by tabs:
//   <name> hand       the service of this Mac, asked of its launchd
//   <name> start <program> [<argument>...]   a later service, started at its first look-up
// A name that is not on the list is refused and written to the standard error once. Ends with the program's status.
#include "routines.h"
#include "wire.h"
#include <bsm/libbsm.h>
#include <errno.h>
#include <mach/mach.h>
#include <servers/bootstrap.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

enum { NAMES = 64, WORDS = 8, MESSAGE_BYTES = 65536, BODY_BYTES = 512, WAIT_MS = 50, END_MS = 3000 };

struct service {
	char *name;
	char *words[WORDS + 1]; // the program with its arguments; none: handed on to launchd
	bool refused;           // not on the list
	pid_t process;
	mach_port_t receive; // until the service has checked in
	mach_port_t send;
};

struct request {
	mach_msg_header_t header;
	uint8_t rest[MESSAGE_BYTES];
};

struct reply {
	mach_msg_header_t header;
	union {
		uint8_t plain[BODY_BYTES];
		struct {
			mach_msg_body_t body;
			mach_msg_port_descriptor_t port;
			uint8_t bytes[BODY_BYTES];
		} ported;
	};
};

struct asker {
	pid_t process;
	uint32_t version;
};

extern char **environ;
extern kern_return_t bootstrap_look_up2(mach_port_t from, const char *name, mach_port_t *port, pid_t process, uint64_t flags);

static struct service services[NAMES];
static unsigned count;
static mach_port_t own;
static bool verbose;
static volatile sig_atomic_t stop;

static void stop_asked(int signal)
{
	(void)signal;
	stop = 1;
}

static void fail(const char *what, const char *why)
{
	fprintf(stderr, "Not %s (%s).\n", what, why);
	exit(1);
}

static void list_read(const char *path)
{
	FILE *f = fopen(path, "r");
	char line[1024];
	if (!f)
		fail("read: the list of names", strerror(errno));
	while (fgets(line, sizeof line, f)) {
		char *rest = line, *name, *kind, *word;
		line[strcspn(line, "\n")] = 0;
		if (!*line)
			continue;
		name = strsep(&rest, "\t");
		kind = strsep(&rest, "\t");
		if (!kind || (strcmp(kind, "hand") && strcmp(kind, "start")) || !rest != !strcmp(kind, "hand") || count == NAMES)
			fail("read: the list of names", line);
		struct service *s = &services[count++];
		s->name = strdup(name);
		for (int i = 0; i < WORDS && (word = strsep(&rest, "\t")); i++)
			s->words[i] = strdup(word);
		if (rest)
			fail("read: the list of names", "too many arguments");
	}
	if (ferror(f))
		fail("read: the list of names", strerror(errno));
	fclose(f);
}

static struct service *service_find(const char *name)
{
	for (unsigned i = 0; i < count; i++)
		if (!strcmp(services[i].name, name))
			return &services[i];
	if (count == NAMES)
		return NULL;
	services[count] = (struct service){ .name = strdup(name), .refused = true };
	fprintf(stderr, "Not permitted: %s (not on the list).\n", name);
	return &services[count++];
}

static pid_t program_start(char **words)
{
	posix_spawnattr_t a;
	pid_t process;
	posix_spawnattr_init(&a);
	posix_spawnattr_setspecialport_np(&a, own, TASK_BOOTSTRAP_PORT);
	int error = posix_spawn(&process, words[0], NULL, &a, words, environ);
	posix_spawnattr_destroy(&a);
	if (error) {
		fprintf(stderr, "Not started: %s (%s).\n", words[0], strerror(error));
		return 0;
	}
	return process;
}

static void service_end(struct service *s)
{
	if (s->receive)
		mach_port_mod_refs(mach_task_self(), s->receive, MACH_PORT_RIGHT_RECEIVE, -1);
	if (s->send)
		mach_port_deallocate(mach_task_self(), s->send);
	s->receive = s->send = MACH_PORT_NULL;
	s->process = 0;
}

static mach_port_t service_send(struct service *s, uint64_t flags, int64_t *error)
{
	mach_port_t port = MACH_PORT_NULL;
	*error = ERROR_UNKNOWN_SERVICE;
	if (s->refused)
		return port;
	if (!s->words[0]) {
		kern_return_t k = bootstrap_look_up2(bootstrap_port, s->name, &port, 0, flags);
		*error = k;
		return k ? MACH_PORT_NULL : port;
	}
	if (!s->process) {
		if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &s->receive) ||
			mach_port_insert_right(mach_task_self(), s->receive, s->receive, MACH_MSG_TYPE_MAKE_SEND))
			fail("made: a port", s->name);
		s->send = s->receive;
		s->process = program_start(s->words);
		if (!s->process) {
			service_end(s);
			return port;
		}
	}
	*error = 0;
	mach_port_mod_refs(mach_task_self(), s->send, MACH_PORT_RIGHT_SEND, 1);
	return s->send;
}

static mach_port_t service_receive(struct service *s, pid_t process, int64_t *error)
{
	mach_port_t port = s->receive;
	*error = s->refused ? ERROR_UNKNOWN_SERVICE : ERROR_NOT_PERMITTED;
	if (!port || s->process != process)
		return MACH_PORT_NULL;
	*error = 0;
	s->receive = MACH_PORT_NULL;
	return port;
}

static void reply_send(mach_msg_header_t *request, mach_port_t port, unsigned kind, struct wire_writer *w)
{
	struct reply r = { 0 };
	size_t length = wire_end(w), head = port ? offsetof(struct reply, ported.bytes) : offsetof(struct reply, plain);
	if (!length || length > BODY_BYTES)
		fail("made: a reply", "too long");
	memcpy((uint8_t *)&r + head, w->base, length);
	r.header = (mach_msg_header_t){
		.msgh_bits = MACH_MSGH_BITS(MACH_MSGH_BITS_REMOTE(request->msgh_bits), 0) | (port ? MACH_MSGH_BITS_COMPLEX : 0),
		.msgh_size = (mach_msg_size_t)(head + length), .msgh_remote_port = request->msgh_remote_port, .msgh_id = REPLY };
	if (port) {
		r.ported.body.msgh_descriptor_count = 1;
		r.ported.port = (mach_msg_port_descriptor_t){ .name = port, .disposition = (mach_msg_type_name_t)kind,
			.type = MACH_MSG_PORT_DESCRIPTOR };
	}
	request->msgh_remote_port = MACH_PORT_NULL;
	if (mach_msg(&r.header, MACH_SEND_MSG | MACH_SEND_TIMEOUT, r.header.msgh_size, 0, MACH_PORT_NULL, 0, MACH_PORT_NULL))
		mach_msg_destroy(&r.header);
}

static const char *text(const void *body, size_t length, const char *key)
{
	struct wire_value v;
	return wire_find(body, length, key, &v) && v.type == WIRE_STRING ? (const char *)v.bytes : NULL;
}

static uint64_t number(const void *body, size_t length, const char *key)
{
	struct wire_value v;
	return wire_find(body, length, key, &v) ? v.number : 0;
}

static void answer(mach_msg_header_t *m, const void *body, size_t length, struct asker from)
{
	uint8_t room[BODY_BYTES];
	struct wire_writer w;
	const char *name = text(body, length, "name");
	uint32_t routine = (uint32_t)m->msgh_id & ~(uint32_t)ROUTINE_BIT;
	mach_port_t port = MACH_PORT_NULL;
	unsigned kind = MACH_MSG_TYPE_MOVE_SEND;
	int64_t error = 0;
	struct service *s = name ? service_find(name) : NULL;

	wire_begin(&w, room, sizeof room);
	switch (routine) {
	case ROUTINE_LOOK_UP:
	case ROUTINE_LOOK_UP_ENDPOINT:
		// libxpc takes the answer only with its own process and that process's version in it
		wire_put_number(&w, "rec_execcnt", WIRE_UINT64, from.version);
		wire_put_number(&w, "req_pid", WIRE_UINT64, (uint64_t)from.process);
		if (s)
			port = service_send(s, number(body, length, "flags"), &error);
		else
			error = ERROR_UNKNOWN_SERVICE;
		if (port)
			wire_put_port(&w, "port", WIRE_SEND);
		break;
	case ROUTINE_CHECK_IN:
	case ROUTINE_CHECK_IN_ENDPOINT:
		if (s)
			port = service_receive(s, from.process, &error);
		else
			error = ERROR_UNKNOWN_SERVICE;
		kind = MACH_MSG_TYPE_MOVE_RECEIVE;
		if (port)
			wire_put_port(&w, "port", WIRE_RECEIVE);
		break;
	case ROUTINE_SWAP:
		if (number(body, length, "get") && number(body, length, "outgsk") == KEY_MANAGER_NAME)
			wire_put_bytes(&w, "out", WIRE_STRING, "Aqua", sizeof "Aqua");
		else if (number(body, length, "get") && number(body, length, "outgsk") == KEY_MANAGER_UID)
			wire_put_number(&w, "out", WIRE_INT64, getuid());
		else
			error = ERROR_UNKNOWN_ROUTINE;
		break;
	default:
		error = ERROR_UNKNOWN_ROUTINE;
	}
	if (error)
		wire_put_number(&w, "error", WIRE_INT64, (uint64_t)error);
	if (verbose || error == ERROR_UNKNOWN_ROUTINE)
		fprintf(stderr, "process %d: routine %#x %s: %s %lld\n", from.process, routine, name ? name : "",
			port ? "port, error" : "error", (long long)error);
	if (m->msgh_remote_port)
		reply_send(m, port, kind, &w);
	else if (port && kind == MACH_MSG_TYPE_MOVE_SEND)
		mach_port_deallocate(mach_task_self(), port);
}

static void message_take(struct request *q)
{
	const mach_msg_audit_trailer_t *t = (const void *)((uint8_t *)q + round_msg(q->header.msgh_size));
	struct asker from = { audit_token_to_pid(t->msgh_audit), (uint32_t)audit_token_to_pidversion(t->msgh_audit) };
	size_t head = sizeof q->header;
	struct wire_reader r;
	if (q->header.msgh_bits & MACH_MSGH_BITS_COMPLEX) {
		mach_msg_body_t body;
		memcpy(&body, q->rest, sizeof body);
		head += sizeof body;
		for (uint32_t i = 0; i < body.msgh_descriptor_count; i++, head += sizeof(mach_msg_port_descriptor_t)) {
			const mach_msg_type_descriptor_t *d = (const void *)((uint8_t *)q + head);
			if (head + sizeof(mach_msg_port_descriptor_t) > q->header.msgh_size || d->type != MACH_MSG_PORT_DESCRIPTOR)
				goto unread;
		}
	}
	if (!(q->header.msgh_id & ROUTINE_BIT) || !wire_open(&r, (uint8_t *)q + head, q->header.msgh_size - head))
		goto unread;
	answer(&q->header, (uint8_t *)q + head, q->header.msgh_size - head, from);
	mach_msg_destroy(&q->header);
	return;
unread:
	fprintf(stderr, "Not answered: message %#x of process %d (no message of 27's libxpc).\n", q->header.msgh_id, from.process);
	mach_msg_destroy(&q->header);
}

// takes messages until the process has ended; false: the time is over, or an end is asked for
static bool serve(pid_t process, int milliseconds, int *status)
{
	static struct request q;
	mach_msg_option_t options = MACH_RCV_MSG | MACH_RCV_TIMEOUT | MACH_RCV_TRAILER_TYPE(MACH_MSG_TRAILER_FORMAT_0) |
		MACH_RCV_TRAILER_ELEMENTS(MACH_RCV_TRAILER_AUDIT);
	for (int waited = 0; milliseconds ? waited < milliseconds : !stop;) {
		pid_t ended;
		int end;
		kern_return_t k = mach_msg(&q.header, options, 0, sizeof q, own, WAIT_MS, MACH_PORT_NULL);
		if (!k)
			message_take(&q);
		else if (k == MACH_RCV_TIMED_OUT)
			waited += WAIT_MS;
		else
			fail("received: a message", mach_error_string(k));
		while ((ended = waitpid(-1, &end, WNOHANG)) > 0) {
			for (unsigned i = 0; i < count; i++)
				if (services[i].process == ended)
					service_end(&services[i]);
			if (ended == process) {
				*status = end;
				return true;
			}
		}
	}
	return false;
}

int main(int argc, char **argv)
{
	int option, status = 0, ignored;
	while ((option = getopt(argc, argv, "vi:")) != -1) {
		if (option == 'v')
			verbose = true;
		else if (option == 'i')
			setenv("DYLD_INSERT_LIBRARIES", optarg, 1);
		else
			return 2;
	}
	if (argc - optind < 2)
		fail("started", "a list of names and a program are to be given");
	list_read(argv[optind]);
	if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &own) ||
		mach_port_insert_right(mach_task_self(), own, own, MACH_MSG_TYPE_MAKE_SEND))
		fail("made: a port", "the bootstrap port");
	pid_t process = program_start(argv + optind + 1);
	if (!process)
		return 1;
	signal(SIGTERM, stop_asked);
	signal(SIGINT, stop_asked);
	if (!serve(process, 0, &status)) {
		kill(process, SIGTERM);
		if (!serve(process, END_MS, &status))
			kill(process, SIGKILL);
	}
	// a later service ends after the last program that needs it
	for (unsigned i = 0; i < count; i++) {
		pid_t p = services[i].process;
		if (p && !kill(p, SIGTERM) && !serve(p, END_MS, &ignored)) {
			fprintf(stderr, "Not ended by itself: %s.\n", services[i].name);
			kill(p, SIGKILL);
			waitpid(p, &ignored, 0);
		}
	}
	return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}
