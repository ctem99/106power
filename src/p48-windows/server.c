// The one window server: programs of the 27 language open, draw, order, move and close windows; each window is
// written as a picture into a folder (PAM, colours times alpha) whenever its content has changed.
//   server [-p <folder for the pictures>] [-c <ICC file of the display's colours>] [-v]
#include "core.h"
#include "front27.h"
#include "layers.h"
#include "names.h"
#include <bootstrap.h>
#include <errno.h>
#include <mach/mach.h>
#include <mach/notify.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { MESSAGE_BYTES = 16384, TREE_CHANGED = 1 };

struct tree_changed {
	mach_msg_header_t header;
	uint32_t tree;
};

static mach_port_t wake_port;
static const char *pictures;
static bool verbose;

// QuartzCore calls this on its own threads: the core belongs to the main one
static void tree_changed(uint32_t tree)
{
	struct tree_changed m = { .header = { .msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_MAKE_SEND, 0), .msgh_size = sizeof m,
		.msgh_remote_port = wake_port, .msgh_id = TREE_CHANGED }, .tree = tree };
	if (mach_msg(&m.header, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof m, 0, MACH_PORT_NULL, 0, MACH_PORT_NULL))
		mach_msg_destroy(&m.header);
}

static int picture_write(const struct window *w, const uint32_t *points)
{
	char name[1024], part[1040];
	snprintf(name, sizeof name, "%s/window-%u.pam", pictures, w->id);
	snprintf(part, sizeof part, "%s.part", name);
	FILE *f = fopen(part, "wb");
	if (!f)
		return errno;
	fprintf(f, "P7\nWIDTH %d\nHEIGHT %d\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n", w->frame.w, w->frame.h);
	for (int i = 0; i < w->frame.w * w->frame.h; i++) {
		uint32_t p = points[i];
		uint8_t b[4] = { p >> 16, p >> 8, p, p >> 24 };
		fwrite(b, 1, sizeof b, f);
	}
	int bad = ferror(f);
	return fclose(f) || bad || rename(part, name) ? EIO : 0;
}

static void draw(struct window *w)
{
	w->dirty = false;
	if (w->frame.w <= 0 || w->frame.h <= 0)
		return;
	uint32_t *points = calloc((size_t)w->frame.w * (size_t)w->frame.h, sizeof *points);
	int e = points ? layers_draw(w->layers, w->frame.w, w->frame.h, points) : ENOMEM;
	if (!e && pictures)
		e = picture_write(w, points);
	free(points);
	if (e || verbose)
		fprintf(stderr, "window %u %s: %s\n", w->id, e ? "not drawn" : "drawn", e ? strerror(e) : "ok");
}

static void answer(mach_msg_header_t *in, mach_msg_header_t *out)
{
	mig_reply_error_t *reply = (mig_reply_error_t *)out;
	bool known = front27_answer(in, out);
	bool wants = in->msgh_remote_port != MACH_PORT_NULL;
	int result = out->msgh_bits & MACH_MSGH_BITS_COMPLEX ? 0 : reply->RetCode;
	if (verbose || !known || (result && result != MIG_NO_REPLY))
		fprintf(stderr, "%d %s, %u bytes: %d, %u bytes back\n", in->msgh_id, front27_name(in->msgh_id), in->msgh_size,
			result, wants ? out->msgh_size : 0);
	if (result && result != MIG_NO_REPLY) { // what came with the request was not taken
		in->msgh_remote_port = MACH_PORT_NULL;
		mach_msg_destroy(in);
	}
	if (!wants || result == MIG_NO_REPLY)
		return;
	kern_return_t e = mach_msg(out, MACH_SEND_MSG | MACH_SEND_TIMEOUT, out->msgh_size, 0, MACH_PORT_NULL, 1000, MACH_PORT_NULL);
	if (e) {
		fprintf(stderr, "%d not answered: %s\n", in->msgh_id, mach_error_string(e));
		mach_msg_destroy(out);
	}
}

static void serve(mach_port_t ports)
{
	static _Alignas(8) char in[MESSAGE_BYTES], out[MESSAGE_BYTES];
	mach_msg_header_t *request = (mach_msg_header_t *)in, *reply = (mach_msg_header_t *)out;
	for (;;) {
		kern_return_t e = mach_msg(request, MACH_RCV_MSG, 0, sizeof in, ports, 0, MACH_PORT_NULL);
		if (e == MACH_RCV_TOO_LARGE) { // the kernel has thrown the message away
			fprintf(stderr, "message over %d bytes not taken\n", MESSAGE_BYTES);
			continue;
		}
		if (e) {
			fprintf(stderr, "not received: %s\n", mach_error_string(e));
			exit(1);
		}
		struct connection *c = connection_of_port(request->msgh_local_port);
		if (request->msgh_local_port == wake_port) {
			struct window *w = window_of_layers(((struct tree_changed *)request)->tree);
			if (w)
				w->dirty = true;
		} else if (request->msgh_id == MACH_NOTIFY_NO_SENDERS && c) {
			if (verbose)
				fprintf(stderr, "connection %u ended\n", c->id);
			connection_end(c);
		} else {
			answer(request, reply);
		}
		for (struct window *w = window_next(0); w; w = window_next(w)) {
			if (!w->watched && w->layers)
				w->watched = !layers_watch(w->layers);
			if (w->dirty && layers_seed(w->layers))
				draw(w);
		}
	}
}

int main(int count, char **words)
{
	const char *profile = 0;
	int option;
	while ((option = getopt(count, words, "p:c:v")) != -1)
		if (option == 'p')
			pictures = optarg;
		else if (option == 'c')
			profile = optarg;
		else if (option == 'v')
			verbose = true;
		else
			return 2;
	mach_port_t ports, server;
	kern_return_t e;
	if ((e = mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_PORT_SET, &ports)) ||
	    (e = mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &wake_port)) ||
	    (e = mach_port_move_member(mach_task_self(), wake_port, ports)) || (e = front27_start(ports, &server)) ||
	    (e = bootstrap_register(bootstrap_port, SERVICE_WINDOWS, server))) {
		fprintf(stderr, "not started: %s (%d)\n", bootstrap_strerror(e), e);
		return 1;
	}
	int error = layers_start(SERVICE_LAYERS, tree_changed);
	if (!error && profile)
		error = layers_profile(profile);
	if (error) {
		fprintf(stderr, "layers not started: %s\n", strerror(error));
		return 1;
	}
	fprintf(stderr, "ready\n");
	serve(ports);
}
