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

#endif
