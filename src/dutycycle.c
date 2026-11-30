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

// EU868 duty cycle over a one-hour window, per band and per TX unit.
//
// The band table, the way a frame is matched to a band, and the window rule
// follow ChirpStack Concentratord 4.7.1 (commit 0904a8d,
// libconcentratord/src/regulation/; MIT licence, (c) 2022 Orne Brocaar),
// re-implemented here in C. No code was copied.
//
// Concentratord labels the low-power 869.7-870 MHz entry "P". Here it is Q,
// like the other 869.7-870 MHz entry, as in ETSI EN 300 220-2.
//
// The rule. A frame belongs to the first band whose range [min,max) holds its
// frequency and whose maximum EIRP is at least the frame's. It may be sent if
// the airtime already sent in that band, in the hour that ends with the frame,
// plus the frame's own airtime, is at most the band's budget: its duty cycle
// times one hour. A frame that fills the budget exactly is accepted.
//
// Where this differs from concentratord. Concentratord keeps every frame of
// the hour in a list that grows with the traffic. Here memory is fixed: each
// band keeps 61 one-minute slots of airtime, and each frame's airtime is split
// exactly, in microseconds, across the minutes it spans. The airtime in an
// hour is the sum of the slots of the minutes the hour touches. That sum:
//  - is never below the exact airtime in the hour, since every recorded
//    microsecond inside the hour lies in a minute the sum includes;
//  - is above it by at most the content of the oldest minute, the only one
//    that can stick out of the hour, and a slot holds at most 60 s.
// A band therefore reopens at most one minute later than under the exact
// rule, never earlier. Rounding each part to coarser units would break the
// first bound, or add up past the second over tens of thousands of frames.
//
// Concentratord also counts frames from the moment they are queued. Station
// counts a frame once it is on air, and checks a frame both when it is queued
// and again when it starts, so the budget is never exceeded either way.

#include "dutycycle.h"

#define DC_MINUTE  ((ustime_t)60000000)
#define DC_HOUR    (60*DC_MINUTE)

static const struct {
    u4_t minFreq;   // Hz, inclusive
    u4_t maxFreq;   // Hz, exclusive
    s2_t maxEirp;   // 1/TXPOW_SCALE dBm
    s1_t band;
} BANDS[] = {
    // Order matters: the first match wins. The 869.7-870 MHz entry without a
    // limit only holds frames at 9 dBm or less, so it comes before Q.
    { 863000000, 865000000, 16*TXPOW_SCALE, DC_BAND_K     },
    { 865000000, 868000000, 16*TXPOW_SCALE, DC_BAND_L     },
    { 868000000, 868600000, 16*TXPOW_SCALE, DC_BAND_M     },
    { 868700000, 869200000, 16*TXPOW_SCALE, DC_BAND_N     },
    { 869400000, 869650000, 29*TXPOW_SCALE, DC_BAND_P     },
    { 869700000, 870000000,  9*TXPOW_SCALE, DC_BAND_Q_LOW },
    { 869700000, 870000000, 16*TXPOW_SCALE, DC_BAND_Q     },
};

// Duty cycle in per mille of the hour
static const u2_t PERMILLE[DC_NTRACKED] = {
    [DC_BAND_K] =   1,
    [DC_BAND_L] =  10,
    [DC_BAND_M] =  10,
    [DC_BAND_N] =   1,
    [DC_BAND_P] = 100,
    [DC_BAND_Q] =  10,
};

static const char BAND_NAMES[DC_NBANDS][2] = {
    [DC_BAND_K] = "K",
    [DC_BAND_L] = "L",
    [DC_BAND_M] = "M",
    [DC_BAND_N] = "N",
    [DC_BAND_P] = "P",
    [DC_BAND_Q] = "Q",
    [DC_BAND_Q_LOW] = "Q",
};

static dc_unit_t dc_static[MAX_TXUNITS];
dc_unit_t* dc_units = dc_static;


// Times before station's clock started can't hold recorded airtime, so the
// callers clamp them to 0 first: C's division would put a negative time in
// the wrong minute, and a negative minute outside the ring.
static inline s4_t minuteOf (ustime_t t) {
    return (s4_t)(t / DC_MINUTE);
}

// The minute holding the last microsecond before end
static inline s4_t lastMinute (ustime_t end) {
    return minuteOf(end > 0 ? end-1 : 0);
}

static inline u4_t* slotOf (dc_unit_t* u, int band, s4_t minute) {
    return &u->us[band][minute % DC_SLOTS];
}


int dc_band (u4_t freq, s2_t txpow) {
    for( int i=0; i < (int)SIZE_ARRAY(BANDS); i++ ) {
        if( freq >= BANDS[i].minFreq && freq < BANDS[i].maxFreq && txpow <= BANDS[i].maxEirp )
            return BANDS[i].band;
    }
    return DC_NOBAND;
}


str_t dc_bandName (int band) {
    return band >= 0 && band < DC_NBANDS ? BAND_NAMES[band] : "-";
}


// The airtime a band allows in one hour. The low-power Q entry has no limit.
ustime_t dc_budget (int band) {
    if( band == DC_BAND_Q_LOW )
        return USTIME_MAX;
    if( band < 0 || band >= DC_NTRACKED )
        return 0;
    return DC_HOUR / 1000 * PERMILLE[band];
}


// Airtime of a band in the hour [end-1h, end), summed over the slots of the
// minutes that hour touches. Minutes after the newest one recorded hold
// nothing yet. Only the minutes the ring still holds are summed: a window
// that ends before the newest recorded minute may need an older one, which
// is why dc_canTx refuses such a window instead of trusting this sum.
ustime_t dc_used (u1_t txunit, int band, ustime_t end) {
    if( txunit >= MAX_TXUNITS || band < 0 || band >= DC_NTRACKED || end <= 0 )
        return 0;
    dc_unit_t* u = &dc_units[txunit];
    ustime_t beg = end - DC_HOUR;
    s4_t first = minuteOf(beg > 0 ? beg : 0);
    s4_t last  = lastMinute(end);
    if( last > u->headMin )
        last = u->headMin;
    if( first < u->headMin - (DC_SLOTS-1) )
        first = u->headMin - (DC_SLOTS-1);
    ustime_t sum = 0;
    for( s4_t m=first; m <= last; m++ )
        sum += *slotOf(u, band, m);
    return sum;
}


int dc_canTx (u1_t txunit, int band, ustime_t txtime, ustime_t airtime) {
    if( band == DC_BAND_Q_LOW )
        return 1;  // no limit: on one radio the exact rule can never refuse it
    if( txunit >= MAX_TXUNITS || band < 0 || band >= DC_NTRACKED )
        return 0;
    ustime_t end = txtime + airtime;
    // The ring no longer holds the oldest minute of a window that ends before
    // the newest recorded minute. Refuse rather than sum short. The scheduler
    // only checks frames that start once the frame on air on the same TX unit
    // has ended, so it gets here only just after abandoning a frame, which is
    // recorded whole. Refusing then errs on the safe side.
    if( lastMinute(end) < dc_units[txunit].headMin )
        return 0;
    return dc_used(txunit, band, end) + airtime <= dc_budget(band);
}


// Count a frame that went on air. Its airtime is split exactly across the
// minutes it spans. Slots of minutes that the newest minute leaves behind
// are cleared as it advances.
void dc_record (u1_t txunit, int band, ustime_t txtime, ustime_t airtime) {
    if( txunit >= MAX_TXUNITS || band < 0 || band >= DC_NTRACKED || airtime <= 0 )
        return;
    ustime_t beg = txtime;
    ustime_t end = txtime + airtime;
    if( end <= 0 )
        return;
    if( beg < 0 )
        beg = 0;
    dc_unit_t* u = &dc_units[txunit];
    s4_t last = lastMinute(end);
    if( last > u->headMin ) {
        s4_t m = u->headMin + 1;
        if( m < last - (DC_SLOTS-1) )
            m = last - (DC_SLOTS-1);   // every slot gets cleared at most once
        for( ; m <= last; m++ ) {
            for( int b=0; b < DC_NTRACKED; b++ )
                *slotOf(u, b, m) = 0;
        }
        u->headMin = last;
    }
    // Minutes older than the ring holds can't be in any window it answers
    ustime_t oldest = (ustime_t)(u->headMin - (DC_SLOTS-1)) * DC_MINUTE;
    if( beg < oldest )
        beg = oldest;
    while( beg < end ) {
        s4_t m = minuteOf(beg);
        ustime_t mend = (ustime_t)(m+1) * DC_MINUTE;
        ustime_t e = end < mend ? end : mend;
        *slotOf(u, band, m) += (u4_t)(e - beg);
        beg = e;
    }
}


// How long after txtime a frame of this airtime would first be accepted, if
// nothing else is sent: 0 if it is accepted now, USTIME_MAX if its airtime
// alone exceeds the band's budget.
//
// With nothing else sent, the sum for a start time t can only fall as t
// grows. The window's newer end adds nothing, since minutes after the newest
// recorded one are empty. Its older end drops one whole minute m when
// t+airtime-1h reaches the start of minute m+1. So the sum is a falling step
// function, which changes only at t = (m+1)*1min + 1h - airtime.
//
// Before that applies, the window must end in the newest recorded minute or
// later, which first happens at t_edge = headMin*1min + 1us - airtime; until
// then dc_canTx refuses at the ring's edge. The search starts at
// max(txtime, t_edge) and tries each step after it, oldest first: at most
// 1 + 61 calls. The first time accepted is the earliest one dc_canTx accepts.
ustime_t dc_freesIn (u1_t txunit, int band, ustime_t txtime, ustime_t airtime) {
    if( band == DC_BAND_Q_LOW )
        return 0;
    if( txunit >= MAX_TXUNITS || band < 0 || band >= DC_NTRACKED || airtime > dc_budget(band) )
        return USTIME_MAX;
    ustime_t t0 = (ustime_t)dc_units[txunit].headMin * DC_MINUTE + 1 - airtime;
    if( t0 < txtime )
        t0 = txtime;
    if( dc_canTx(txunit, band, t0, airtime) )
        return t0 - txtime;
    ustime_t beg = t0 + airtime - DC_HOUR;
    s4_t first = minuteOf(beg > 0 ? beg : 0);
    s4_t last  = dc_units[txunit].headMin;
    for( s4_t m=first; m <= last; m++ ) {
        ustime_t t = (ustime_t)(m+1) * DC_MINUTE + DC_HOUR - airtime;
        if( t > t0 && dc_canTx(txunit, band, t, airtime) )
            return t - txtime;
    }
    return USTIME_MAX;  // not reached: once the newest minute has left the window, the band is empty
}


// Forget all recorded airtime, in whatever storage dc_units points at
void dc_reset () {
    memset(dc_units, 0, sizeof(dc_unit_t) * MAX_TXUNITS);
}
