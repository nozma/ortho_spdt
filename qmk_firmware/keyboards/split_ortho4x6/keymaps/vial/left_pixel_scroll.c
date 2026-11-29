// SPDX-License-Identifier: GPL-2.0-or-later
#include "left_pixel_scroll.h"
#include "timer.h"
#include "virtser.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static bool leased;
static uint32_t last_poll;
static float pending_x, pending_y;

bool left_pixel_scroll_active(void) {
    if (leased && timer_elapsed32(last_poll) > 250) {
        leased = false;
        pending_x = pending_y = 0;
    }
    return leased;
}

void left_pixel_scroll_add(float x, float y) {
    pending_x += x;
    pending_y += y;
}

// Each host request drains the displacement since its previous request.
// 1/256 wheel counts; keep the remaining fraction for the following packet.
static int32_t take_fixed(float *pending) {
    int32_t value = (int32_t)truncf(fmaxf(-8000000, fminf(8000000, *pending)) * 256.0f);
    *pending -= (float)value / 256.0f;
    return value;
}

void virtser_recv(uint8_t byte) {
    static const char request[] = "LSP1\n";
    static uint8_t matched;
    if (byte != request[matched]) {
        matched = byte == request[0];
        return;
    }
    if (++matched < sizeof(request) - 1) return;
    matched = 0;
    left_pixel_scroll_active();
    last_poll = timer_read32();
    leased = true;
    char reply[48];
    int length = snprintf(reply, sizeof(reply), "LSP1 %ld %ld\n",
                          (long)take_fixed(&pending_x), (long)take_fixed(&pending_y));
    for (int i = 0; i < length; ++i) virtser_send(reply[i]);
}
