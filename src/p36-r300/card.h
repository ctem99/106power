/*
 * The Radeon 9700 of QEMU, reached over QEMU's qtest protocol: no guest system runs.  card.c.
 * SPDX-License-Identifier: MIT
 */
#ifndef R300_MODEL_CARD_H
#define R300_MODEL_CARD_H

#include <stddef.h>
#include <stdint.h>

/* Every function ends the program with a message when the card does not answer: a picture drawn by half is of no use. */

/* Starts the QEMU of $R300_QEMU (its install folder), sets the card's PCI registers and its command processor.  Files of
 * the run (socket, pid, QEMU's messages) go to `folder`. */
void card_open(const char *folder);
void card_close(void);

uint32_t card_read_reg(uint32_t reg);
void card_write_reg(uint32_t reg, uint32_t value);

/* The card's memory, at an offset of its own; bytes as a big-endian processor sees them through the first aperture. */
void card_write_vram(uint32_t offset, const void *from, size_t size);
void card_read_vram(uint32_t offset, void *to, size_t size);
uint32_t card_vram_size(void);

/* Runs `count` dwords as an indirect buffer and returns when the card says by its fence that all of it is done. */
void card_run(const uint32_t *dwords, unsigned count);

#endif
