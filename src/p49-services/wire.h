// The body of an XPC message: read and made without libxpc, in any byte order of the processor.
// The body is little-endian. It stands behind the Mach header and the message's port descriptors.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum wire_type {
	WIRE_NULL = 0x1000,
	WIRE_BOOL = 0x2000,
	WIRE_INT64 = 0x3000,
	WIRE_UINT64 = 0x4000,
	WIRE_DOUBLE = 0x5000,
	WIRE_DATE = 0x7000,
	WIRE_DATA = 0x8000,
	WIRE_STRING = 0x9000,
	WIRE_UUID = 0xa000,
	WIRE_SEND = 0xd000,
	WIRE_ARRAY = 0xe000,
	WIRE_DICTIONARY = 0xf000,
	WIRE_RECEIVE = 0x15000,
};

struct wire_reader {
	const uint8_t *at, *end;
	uint32_t left; // entries not yet read
	bool keyed;    // entries of a dictionary, not of an array
};

struct wire_value {
	const char *key; // NULL in an array
	uint32_t type;
	uint64_t number;      // bool, int64, uint64, double, date: the bits
	const uint8_t *bytes; // data, string, uuid
	uint32_t length;
};

struct wire_writer {
	uint8_t *base;
	size_t room, used;
	uint32_t count;
	bool full;
};

// false: not such a body
bool wire_open(struct wire_reader *r, const void *body, size_t length);
// false: no further entry; r->left is 0 then unless the body is damaged or holds an unknown type
bool wire_next(struct wire_reader *r, struct wire_value *v);
// the entries of an array or a dictionary that wire_next has returned
void wire_inside(struct wire_reader *r, const struct wire_value *v);
bool wire_find(const void *body, size_t length, const char *key, struct wire_value *v);

void wire_begin(struct wire_writer *w, void *base, size_t room);
void wire_put_number(struct wire_writer *w, const char *key, enum wire_type type, uint64_t number);
void wire_put_bytes(struct wire_writer *w, const char *key, enum wire_type type, const void *bytes, uint32_t length);
// a right goes in the message's next port descriptor; the body holds its key and kind
void wire_put_port(struct wire_writer *w, const char *key, enum wire_type type);
// length of the body, 0 when the room was too small
size_t wire_end(struct wire_writer *w);
