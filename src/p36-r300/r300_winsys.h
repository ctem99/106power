/*
 * SPDX-License-Identifier: MIT
 */
#ifndef R300_MODEL_WINSYS_H
#define R300_MODEL_WINSYS_H

#include <stdbool.h>

struct radeon_winsys;

/* The winsys of the card that card_open has started.  no_draw: every packet that draws is made an empty one. */
struct radeon_winsys *r300_model_winsys_create(bool no_draw);

/* What went to the card so far, on one line. */
void r300_model_winsys_report(struct radeon_winsys *ws);

#endif
