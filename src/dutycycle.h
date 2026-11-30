/*
 * --- Revised 3-Clause BSD License ---
 * Copyright Xose Pérez 2026. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without modification,
 * are permitted provided that the following conditions are met:
 *
 *     * Redistributions of source code must retain the above copyright notice,
 *       this list of conditions and the following disclaimer.
 *     * Redistributions in binary form must reproduce the above copyright notice,
 *       this list of conditions and the following disclaimer in the documentation
 *       and/or other materials provided with the distribution.
 *     * Neither the name of the copyright holder nor the names of its
 *       contributors may be used to endorse or promote products derived from this
 *       software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
 * WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
 * DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR
 * ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
 * (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS
 * OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
 * NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN
 * IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

// EU868 duty cycle: which band of ERC Recommendation 70-03 / ETSI EN 300 220-2
// a downlink falls in, and how much airtime each band has used in the hour
// that ends with a frame. See dutycycle.c for the rule and where it comes from.

#ifndef _dutycycle_h_
#define _dutycycle_h_

#include "rt.h"
#include "s2conf.h"

enum {
    DC_BAND_K,                    // 863.0-865.0 MHz,  0.1 %, <= 16 dBm EIRP
    DC_BAND_L,                    // 865.0-868.0 MHz,  1 %,   <= 16 dBm
    DC_BAND_M,                    // 868.0-868.6 MHz,  1 %,   <= 16 dBm
    DC_BAND_N,                    // 868.7-869.2 MHz,  0.1 %, <= 16 dBm
    DC_BAND_P,                    // 869.4-869.65 MHz, 10 %,  <= 29 dBm
    DC_BAND_Q,                    // 869.7-870.0 MHz,  1 %,   <= 16 dBm
    DC_NTRACKED,                  // the bands above have an hourly budget
    DC_BAND_Q_LOW = DC_NTRACKED,  // 869.7-870.0 MHz,  no limit, <= 9 dBm
    DC_NBANDS,
    DC_NOBAND = -1
};

// One-minute airtime slots per band. The hour that ends at an arbitrary time
// touches 61 minutes, so 61 slots are needed for the oldest, partly covered
// minute to still be there.
enum { DC_SLOTS = 61 };

// The airtime record of one TX unit. All bands share the newest minute
// recorded (headMin): their rings hold minutes headMin-60 .. headMin.
// Slots hold exact microseconds. One TX unit sends one frame at a time, so a
// slot never holds more than a minute's worth, 60 000 000 us.
typedef struct dc_unit {
    s4_t headMin;
    u4_t us[DC_NTRACKED][DC_SLOTS];
} dc_unit_t;

// The records of all TX units, MAX_TXUNITS entries. It points at a static,
// zeroed array by default. A port may point it at its own zeroed
// dc_unit_t[MAX_TXUNITS] once, before station starts, to choose where that
// memory lives. Nothing but a restart resets it: a reconnect to the LNS or a
// new router_config must not hand the gateway a fresh hour.
extern dc_unit_t* dc_units;

// Times are station's monotonic clock in us, at or after 0. txpow is the EIRP
// planned for the frame, in 1/TXPOW_SCALE dBm.
int      dc_band     (u4_t freq, s2_t txpow);
str_t    dc_bandName (int band);
ustime_t dc_budget   (int band);
ustime_t dc_used     (u1_t txunit, int band, ustime_t end);
int      dc_canTx    (u1_t txunit, int band, ustime_t txtime, ustime_t airtime);
void     dc_record   (u1_t txunit, int band, ustime_t txtime, ustime_t airtime);
ustime_t dc_freesIn  (u1_t txunit, int band, ustime_t txtime, ustime_t airtime);
void     dc_reset    ();

#endif // _dutycycle_h_
