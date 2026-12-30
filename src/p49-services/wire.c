#include "wire.h"
#include <string.h>

enum { MAGIC = 0x40585043, VERSION = 5, HEAD_BYTES = 20 };

static uint32_t get32(const uint8_t *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t get64(const uint8_t *p)
{
	return get32(p) | (uint64_t)get32(p + 4) << 32;
}

static void set32(uint8_t *p, uint32_t v)
{
	for (int i = 0; i < 4; i++)
		p[i] = (uint8_t)(v >> 8 * i);
}

static size_t padded(size_t length)
{
	return (length + 3) & ~(size_t)3;
}

static bool take(struct wire_reader *r, size_t length, const uint8_t **p)
{
	if ((size_t)(r->end - r->at) < length)
		return false;
	*p = r->at;
	r->at += length;
	return true;
}

bool wire_open(struct wire_reader *r, const void *body, size_t length)
{
	const uint8_t *p = body;
	*r = (struct wire_reader){ 0 };
	if (length < HEAD_BYTES || get32(p) != MAGIC || get32(p + 4) != VERSION || get32(p + 8) != WIRE_DICTIONARY)
		return false;
	uint32_t inside = get32(p + 12);
	if (inside < 4 || inside > length - 16)
		return false;
	*r = (struct wire_reader){ .at = p + HEAD_BYTES, .end = p + 16 + inside, .left = get32(p + 16), .keyed = true };
	return true;
}

bool wire_next(struct wire_reader *r, struct wire_value *v)
{
	const uint8_t *p;
	*v = (struct wire_value){ 0 };
	if (!r->left)
		return false;
	if (r->keyed) {
		const uint8_t *nul = memchr(r->at, 0, (size_t)(r->end - r->at));
		if (!nul || !take(r, padded((size_t)(nul - r->at) + 1), &p))
			return false;
		v->key = (const char *)p;
	}
	if (!take(r, 4, &p))
		return false;
	v->type = get32(p);
	switch (v->type) {
	case WIRE_NULL: case WIRE_SEND: case WIRE_RECEIVE:
		break;
	case WIRE_BOOL:
		if (!take(r, 4, &p))
			return false;
		v->number = get32(p);
		break;
	case WIRE_INT64: case WIRE_UINT64: case WIRE_DOUBLE: case WIRE_DATE:
		if (!take(r, 8, &p))
			return false;
		v->number = get64(p);
		break;
	case WIRE_UUID:
		v->length = 16;
		if (!take(r, 16, &v->bytes))
			return false;
		break;
	case WIRE_DATA: case WIRE_STRING: case WIRE_ARRAY: case WIRE_DICTIONARY:
		if (!take(r, 4, &p))
			return false;
		v->length = get32(p);
		if (v->length > (size_t)(r->end - r->at) || !take(r, padded(v->length), &v->bytes))
			return false;
		if (v->type == WIRE_STRING && (!v->length || v->bytes[v->length - 1]))
			return false;
		if ((v->type == WIRE_ARRAY || v->type == WIRE_DICTIONARY) && v->length < 4)
			return false;
		break;
	default:
		return false;
	}
	r->left--;
	return true;
}

void wire_inside(struct wire_reader *r, const struct wire_value *v)
{
	*r = (struct wire_reader){ .at = v->bytes + 4, .end = v->bytes + v->length, .left = get32(v->bytes),
		.keyed = v->type != WIRE_ARRAY };
}

bool wire_find(const void *body, size_t length, const char *key, struct wire_value *v)
{
	struct wire_reader r;
	if (!wire_open(&r, body, length))
		return false;
	while (wire_next(&r, v))
		if (!strcmp(v->key, key))
			return true;
	return false;
}

static uint8_t *more(struct wire_writer *w, size_t length)
{
	if (w->full || w->room - w->used < length) {
		w->full = true;
		return NULL;
	}
	uint8_t *p = w->base + w->used;
	w->used += length;
	return p;
}

static void more32(struct wire_writer *w, uint32_t v)
{
	uint8_t *p = more(w, 4);
	if (p)
		set32(p, v);
}

static void more_padded(struct wire_writer *w, const void *bytes, size_t length)
{
	uint8_t *p = more(w, padded(length));
	if (p) {
		memset(p, 0, padded(length));
		memcpy(p, bytes, length);
	}
}

static void entry(struct wire_writer *w, const char *key, enum wire_type type)
{
	more_padded(w, key, strlen(key) + 1);
	more32(w, type);
	w->count++;
}

void wire_begin(struct wire_writer *w, void *base, size_t room)
{
	*w = (struct wire_writer){ .base = base, .room = room };
	more(w, HEAD_BYTES);
}

void wire_put_number(struct wire_writer *w, const char *key, enum wire_type type, uint64_t number)
{
	entry(w, key, type);
	more32(w, (uint32_t)number);
	if (type != WIRE_BOOL)
		more32(w, (uint32_t)(number >> 32));
}

void wire_put_bytes(struct wire_writer *w, const char *key, enum wire_type type, const void *bytes, uint32_t length)
{
	entry(w, key, type);
	if (type != WIRE_UUID)
		more32(w, length);
	more_padded(w, bytes, length);
}

void wire_put_port(struct wire_writer *w, const char *key, enum wire_type type)
{
	entry(w, key, type);
}

size_t wire_end(struct wire_writer *w)
{
	if (w->full)
		return 0;
	set32(w->base, MAGIC);
	set32(w->base + 4, VERSION);
	set32(w->base + 8, WIRE_DICTIONARY);
	set32(w->base + 12, (uint32_t)(w->used - 16));
	set32(w->base + 16, w->count);
	return w->used;
}
