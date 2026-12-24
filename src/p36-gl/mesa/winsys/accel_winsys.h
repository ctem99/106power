/*
 * SPDX-License-Identifier: MIT
 */
#ifndef ACCEL_WINSYS_H
#define ACCEL_WINSYS_H

#include <stdbool.h>
#include <stdint.h>

struct radeon_winsys;
struct pb_buffer_lean;

/* The winsys of RadeonAccel.kext, or NULL with a line on stderr when no card is served.  no_draw: every packet that draws is
 * made an empty one on its way to the card. */
struct radeon_winsys *accel_winsys_create(bool no_draw);

/* What went to the card so far, on one line; and how many streams the kext refused. */
void accel_winsys_report(struct radeon_winsys *ws);
unsigned accel_winsys_refused(struct radeon_winsys *ws);

/* The connection (an io_connect_t), and the kext's handle of a buffer: for what the kext does beside running streams. */
unsigned accel_winsys_connection(struct radeon_winsys *ws);
uint32_t accel_buffer_handle(struct pb_buffer_lean *buf);
uint64_t accel_buffer_address(struct pb_buffer_lean *buf);    /* the card's; the video memory starts at the other one */
uint64_t accel_winsys_video_base(struct radeon_winsys *ws);

/* A buffer over a handle that the kext lent (kAccelSurfaceBuffer, kAccelScreenBuffer), which is freed with it. */
struct pb_buffer_lean *accel_buffer_lent(struct radeon_winsys *ws, uint32_t handle, uint64_t address, uint64_t size);

/* What the driver's import of a buffer asks: the one of a winsys_handle's handle and offset, with a reference, or NULL. */
void accel_winsys_set_find(struct radeon_winsys *ws, struct pb_buffer_lean *(*find)(unsigned handle, unsigned offset));

#endif
