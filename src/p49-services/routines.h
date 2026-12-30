// Messages of macOS 27's libxpc to the bootstrap port. The number of a message is ROUTINE_BIT | routine; every reply
// has the number REPLY.
#pragma once

enum {
	ROUTINE_BIT = 0x40000000,
	REPLY = 0x20000000,

	ROUTINE_CHECK_IN = 0xce,
	ROUTINE_LOOK_UP = 0xcf,
	ROUTINE_SWAP = 0x12d, // vproc_swap_integer, vproc_swap_complex
	ROUTINE_LOOK_UP_ENDPOINT = 0x324,
	ROUTINE_CHECK_IN_ENDPOINT = 0x325,
};

// flag of a look-up: only a service of the system's own is the answer (BOOTSTRAP_PRIVILEGED_SERVER)
enum { FLAG_PRIVILEGED = 8 };

// values asked for with ROUTINE_SWAP (launchd's vproc_priv.h, vproc_global_key_t)
enum { KEY_MANAGER_UID = 3, KEY_MANAGER_NAME = 6 };

// "error" in a reply
enum { ERROR_NOT_PERMITTED = 1100, ERROR_UNKNOWN_SERVICE = 1102, ERROR_UNKNOWN_ROUTINE = 78 };
