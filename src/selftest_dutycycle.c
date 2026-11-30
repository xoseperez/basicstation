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

// EU868 duty cycle: band choice and the hourly window in one-minute slots,
// checked against an exact reference that keeps every frame, as
// concentratord does. The bucketed sum must never be below the exact one, and
// above it by at most the oldest slot it includes.
//
// The cases marked as concentratord's come from the unit tests of ChirpStack
// Concentratord 4.7.1 (commit 0904a8d; MIT licence, (c) 2022 Orne Brocaar).

#include <stdio.h>
#include "selftests.h"
#include "dutycycle.h"
#include "s2e.h"

#define US(x)    ((ustime_t)(x))
#define MS(x)    ((ustime_t)(x)*1000)
#define SEC(x)   ((ustime_t)(x)*1000000)
#define MINUTE   SEC(60)
#define HOUR     (60*MINUTE)
#define DBM(x)   ((s2_t)((x)*TXPOW_SCALE))


// --------------------------------------------------------------------------------
// The exact reference: a plain list of frames, each summed by its overlap
// with the hour. Only the self-tests build it.
// --------------------------------------------------------------------------------

typedef struct { ustime_t beg, air; } frame_t;

enum { MAX_HIST = 256 };

typedef struct {
    int      n;
    ustime_t lastEnd;
    frame_t  f[MAX_HIST];
} hist_t;

static hist_t H;   // one TX unit and one band at a time

static ustime_t overlap (ustime_t beg, ustime_t end, ustime_t wbeg, ustime_t wend) {
    ustime_t lo = beg > wbeg ? beg : wbeg;
    ustime_t hi = end < wend ? end : wend;
    return hi > lo ? hi - lo : 0;
}

// Exact airtime of the reference in [end-1h, end); time starts at 0
static ustime_t refUsed (ustime_t end) {
    ustime_t wbeg = end - HOUR;
    if( wbeg < 0 ) wbeg = 0;
    ustime_t sum = 0;
    for( int i=0; i < H.n; i++ )
        sum += overlap(H.f[i].beg, H.f[i].beg + H.f[i].air, wbeg, end);
    return sum;
}

static int refFits (int band, ustime_t txtime, ustime_t airtime) {
    return refUsed(txtime + airtime) + airtime <= dc_budget(band);
}

static void histReset () {
    dc_reset();
    H.n = 0;
    H.lastEnd = 0;
}

// Record a frame in both the slots and the reference
static void rec (u1_t txunit, int band, ustime_t beg, ustime_t air) {
    dc_record(txunit, band, beg, air);
    TCHECK(H.n < MAX_HIST);
    H.f[H.n].beg = beg;
    H.f[H.n].air = air;
    H.n += 1;
    if( beg + air > H.lastEnd )
        H.lastEnd = beg + air;
}

// Content of the oldest slot that dc_used includes for a window ending at end
static ustime_t oldestSlot (u1_t txunit, int band, ustime_t end) {
    dc_unit_t* u = &dc_units[txunit];
    ustime_t wbeg = end - HOUR;
    s4_t m = (s4_t)((wbeg > 0 ? wbeg : 0) / MINUTE);
    if( m < u->headMin - (DC_SLOTS-1) )
        m = u->headMin - (DC_SLOTS-1);
    return u->us[band][m % DC_SLOTS];
}

static u4_t maxSlot (u1_t txunit) {
    u4_t mx = 0;
    for( int b=0; b < DC_NTRACKED; b++ )
        for( int s=0; s < DC_SLOTS; s++ )
            if( dc_units[txunit].us[b][s] > mx )
                mx = dc_units[txunit].us[b][s];
    return mx;
}

// The bounds that hold for every query the scheduler makes, which ends after
// every frame recorded on its TX unit: never below the exact sum, and above
// it by at most the oldest slot included.
static void checkBounds (u1_t txunit, int band, ustime_t end) {
    ustime_t used = dc_used(txunit, band, end);
    ustime_t ref  = refUsed(end);
    TCHECK(used >= ref);
    TCHECK(used - ref <= oldestSlot(txunit, band, end));
    TCHECK(maxSlot(txunit) <= 60000000);
}

// dc_freesIn gives the earliest time the bucket rule accepts: it accepts
// then, and refuses a microsecond before. Where the reference's exact rule is
// monotone - the query starts once every recorded frame has ended - that time
// is not before the exact rule's earliest fit, and at most one bucket after.
// Returns the delay found.
static ustime_t checkFreesIn (u1_t txunit, int band, ustime_t txtime, ustime_t airtime) {
    ustime_t d = dc_freesIn(txunit, band, txtime, airtime);
    if( airtime > dc_budget(band) ) {
        TCHECK(d == USTIME_MAX);
        return d;
    }
    TCHECK(d >= 0 && d != USTIME_MAX);
    ustime_t tb = txtime + d;
    TCHECK(dc_canTx(txunit, band, tb, airtime));
    if( d > 0 )
        TCHECK(!dc_canTx(txunit, band, tb-1, airtime));
    TCHECK(refFits(band, tb, airtime));   // follows from the bucket sum >= exact sum
    if( txtime >= H.lastEnd ) {
        // Earliest exact fit, by bisection over a monotone predicate
        ustime_t lo = txtime, hi = tb;
        if( !refFits(band, lo, airtime) ) {
            while( hi - lo > 1 ) {
                ustime_t mid = lo + (hi-lo)/2;
                if( refFits(band, mid, airtime) ) hi = mid; else lo = mid;
            }
            lo = hi;
        }
        TCHECK(lo <= tb);
        TCHECK(tb - lo <= MINUTE);
    }
    return d;
}


// --------------------------------------------------------------------------------
// Band choice
// --------------------------------------------------------------------------------

static const struct { u4_t freq; s2_t txpow; s1_t band; } BAND_CASES[] = {
    // Every range edge at 16 dBm, and the last hertz below it
    { 862999999, DBM(16), DC_NOBAND     },
    { 863000000, DBM(16), DC_BAND_K     },
    { 864999999, DBM(16), DC_BAND_K     },
    { 865000000, DBM(16), DC_BAND_L     },
    { 867100000, DBM(16), DC_BAND_L     },
    { 867999999, DBM(16), DC_BAND_L     },
    { 868000000, DBM(16), DC_BAND_M     },
    { 868599999, DBM(16), DC_BAND_M     },
    { 868600000, DBM(16), DC_NOBAND     },
    { 868650000, DBM(16), DC_NOBAND     },
    { 868699999, DBM(16), DC_NOBAND     },
    { 868700000, DBM(16), DC_BAND_N     },
    { 868900000, DBM(16), DC_BAND_N     },
    { 869199999, DBM(16), DC_BAND_N     },
    { 869200000, DBM(16), DC_NOBAND     },
    { 869399999, DBM(16), DC_NOBAND     },
    { 869400000, DBM(16), DC_BAND_P     },
    { 869649999, DBM(16), DC_BAND_P     },
    { 869650000, DBM(16), DC_NOBAND     },
    { 869699999, DBM(16), DC_NOBAND     },
    { 869700000, DBM(16), DC_BAND_Q     },
    { 869999999, DBM(16), DC_BAND_Q     },
    { 870000000, DBM(16), DC_NOBAND     },
    // Power edges: 9/10 and 16/17 dBm at 869.8 MHz, 29/30 dBm at 869.525 MHz
    { 869800000, DBM(9),  DC_BAND_Q_LOW },
    { 869800000, 91,      DC_BAND_Q     },  // 9.1 dBm
    { 869800000, DBM(10), DC_BAND_Q     },
    { 869800000, DBM(16), DC_BAND_Q     },
    { 869800000, 161,     DC_NOBAND     },  // 16.1 dBm
    { 869800000, DBM(17), DC_NOBAND     },
    { 869700000, DBM(9),  DC_BAND_Q_LOW },
    { 869700000, DBM(0),  DC_BAND_Q_LOW },
    { 869525000, DBM(27), DC_BAND_P     },  // station's own EU868 power there
    { 869525000, DBM(29), DC_BAND_P     },
    { 869525000, DBM(30), DC_NOBAND     },
    { 868100000, 161,     DC_NOBAND     },
    // Concentratord's test_get_band
    { 868100000, DBM(16), DC_BAND_M     },
    // and the bands of its test_etsi_en_300_220
    { 920000000, DBM(16), DC_NOBAND     },
    { 863000000, DBM(17), DC_NOBAND     },
    { 863000000, DBM(12), DC_BAND_K     },
};

static void test_bands () {
    for( int i=0; i < (int)SIZE_ARRAY(BAND_CASES); i++ ) {
        if( dc_band(BAND_CASES[i].freq, BAND_CASES[i].txpow) != BAND_CASES[i].band ) {
            fprintf(stderr, "dc_band(%u, %d) = %d, expected %d\n",
                    BAND_CASES[i].freq, BAND_CASES[i].txpow,
                    dc_band(BAND_CASES[i].freq, BAND_CASES[i].txpow), BAND_CASES[i].band);
            TFAIL(dc_band);
        }
    }
    TCHECK(strcmp(dc_bandName(DC_BAND_K), "K") == 0);
    TCHECK(strcmp(dc_bandName(DC_BAND_L), "L") == 0);
    TCHECK(strcmp(dc_bandName(DC_BAND_M), "M") == 0);
    TCHECK(strcmp(dc_bandName(DC_BAND_N), "N") == 0);
    TCHECK(strcmp(dc_bandName(DC_BAND_P), "P") == 0);
    TCHECK(strcmp(dc_bandName(DC_BAND_Q), "Q") == 0);
    TCHECK(strcmp(dc_bandName(DC_BAND_Q_LOW), "Q") == 0);
    TCHECK(strcmp(dc_bandName(DC_NOBAND), "-") == 0);

    TCHECK(dc_budget(DC_BAND_K) == MS(3600));
    TCHECK(dc_budget(DC_BAND_L) == SEC(36));
    TCHECK(dc_budget(DC_BAND_M) == SEC(36));
    TCHECK(dc_budget(DC_BAND_N) == MS(3600));
    TCHECK(dc_budget(DC_BAND_P) == SEC(360));
    TCHECK(dc_budget(DC_BAND_Q) == SEC(36));
    TCHECK(dc_budget(DC_BAND_Q_LOW) == USTIME_MAX);
    TCHECK(dc_budget(DC_NOBAND) == 0);

    // No band, no sending
    TCHECK(!dc_canTx(0, DC_NOBAND, SEC(10), MS(1)));
    TCHECK(dc_freesIn(0, DC_NOBAND, SEC(10), MS(1)) == USTIME_MAX);
    TCHECK(!dc_canTx(MAX_TXUNITS, DC_BAND_L, SEC(10), MS(1)));
}


// --------------------------------------------------------------------------------
// Concentratord's cases
// --------------------------------------------------------------------------------

// tracker.rs test_etsi_en_300_220: each case starts empty; every item of an
// accepted case must be accepted, in order
static const struct {
    u1_t ok;
    u1_t n;
    struct { u4_t freq; s1_t dbm; ustime_t beg, end; } items[2];
} ETSI_CASES[] = {
    { 1, 1, {{ 863000000, 16, MS(0), MS(3600) }} },                       // K - 0.1%
    { 0, 1, {{ 863000000, 16, MS(0), MS(3601) }} },                       // K - > 0.1%
    { 1, 1, {{ 868000000, 16, MS(0), MS(36000) }} },                      // M - 1%
    { 0, 1, {{ 868000000, 16, MS(0), MS(36001) }} },                      // M - >1%
    { 1, 2, {{ 865000000, 16, MS(0), MS(36000) },
             { 868000000, 16, MS(36000), MS(72000) }} },                  // L - 1% - M 1%
    { 0, 1, {{ 920000000, 16, MS(0), MS(1) }} },                          // Invalid freq
    { 0, 1, {{ 863000000, 17, MS(0), MS(3600) }} },                       // K - invalid tx_power
    { 1, 1, {{ 863000000, 12, MS(0), MS(3600) }} },                       // K - lower tx_power
};

static int tryInsert (u1_t txunit, int band, ustime_t beg, ustime_t end) {
    if( !dc_canTx(txunit, band, beg, end-beg) )
        return 0;
    dc_record(txunit, band, beg, end-beg);
    return 1;
}

static void test_concentratord () {
    for( int i=0; i < (int)SIZE_ARRAY(ETSI_CASES); i++ ) {
        dc_reset();
        int ok = 1;
        for( int j=0; j < ETSI_CASES[i].n; j++ ) {
            int band = dc_band(ETSI_CASES[i].items[j].freq, DBM(ETSI_CASES[i].items[j].dbm));
            ok &= tryInsert(0, band, ETSI_CASES[i].items[j].beg, ETSI_CASES[i].items[j].end);
        }
        TCHECK(ok == ETSI_CASES[i].ok);
    }

    // dutycycle.rs test_tracker_try_insert, with a 36 s budget (band L).
    // Cases g and h queue frames ahead of the one inserted. Station counts a
    // frame only once it is on air, so they don't apply.
    int L = DC_BAND_L;
    dc_reset();                                                   // a: empty, fits exactly
    TCHECK(tryInsert(0, L, SEC(0), SEC(36)));
    dc_reset();                                                   // b: empty, exceeds
    TCHECK(!tryInsert(0, L, SEC(0), SEC(37)));
    dc_reset();                                                   // c: 24 s tracked, fits
    dc_record(0, L, SEC(0), SEC(12));
    dc_record(0, L, SEC(20), SEC(12));
    TCHECK(tryInsert(0, L, SEC(40), SEC(52)));
    TCHECK(!tryInsert(0, L, SEC(60), SEC(61)));                   // d: 36 s tracked, full
    TCHECK(!tryInsert(0, L, SEC(3600), SEC(3613)));               // f: 13 s don't fit
    // e: the frame [3600 s, 3612 s) fits in concentratord, where the frame
    // [0 s, 12 s) has left the hour. Here all three frames share minute 0,
    // which stays in the window until the frame ends at 3660 s or later.
    TCHECK(!tryInsert(0, L, SEC(3600), SEC(3612)));
    TCHECK(!tryInsert(0, L, SEC(3648)-1, SEC(3660)-1));
    TCHECK(tryInsert(0, L, SEC(3648), SEC(3660)));

    // dutycycle.rs test_tracker_tracked_duration: an item [3564 s, 3600 s)
    dc_reset();
    dc_record(0, L, SEC(3564), SEC(36));
    TCHECK(dc_used(0, L, SEC(3600)) == SEC(36));                  // a: whole item
    // b and c cut the item in half. The window can only drop or keep whole
    // minutes, so the whole item counts: an over-count within one bucket.
    TCHECK(dc_used(0, L, SEC(3600-18)) == SEC(36));               // b: exact 18 s
    TCHECK(dc_used(0, L, SEC(3582+3600)) == SEC(36));             // c: exact 18 s
    TCHECK(dc_used(0, L, SEC(3600+3600)) == 0);                   // the minute has left
}


// --------------------------------------------------------------------------------
// The window
// --------------------------------------------------------------------------------

// Fill a band exactly to its budget in n frames, each accepted, then refuse
// the next frame of 1 us
static void fill (u1_t txunit, int band, ustime_t start, int n) {
    ustime_t air = dc_budget(band) / n;
    TCHECK(air * n == dc_budget(band));
    ustime_t t = start;
    for( int i=0; i < n; i++ ) {
        TCHECK(dc_canTx(txunit, band, t, air));
        rec(txunit, band, t, air);
        t += air + MS(10);
    }
    TCHECK(dc_used(txunit, band, t) == dc_budget(band));
    TCHECK(!dc_canTx(txunit, band, t, US(1)));
}

static void test_window () {
    // Fill exactly, refuse by 1 us
    histReset(); fill(0, DC_BAND_K, SEC(10), 3);
    histReset(); fill(0, DC_BAND_L, SEC(10), 18);
    histReset(); fill(0, DC_BAND_P, SEC(10), 10);  // 36 s frames, across minutes
    checkBounds(0, DC_BAND_P, H.lastEnd);
    checkFreesIn(0, DC_BAND_P, H.lastEnd, US(1));

    // Ageing out: 36 s in L between 10 s and 46 s, all in minute 0. The exact
    // rule takes a 2 s frame once [10 s, 12 s) has left the hour, at 1h+10s.
    // The slots wait for all of minute 0 to leave, a bucket later.
    histReset();
    for( int i=0; i < 18; i++ )
        rec(0, DC_BAND_L, SEC(10+2*i), SEC(2));
    TCHECK(!dc_canTx(0, DC_BAND_L, HOUR+SEC(58)-1, SEC(2)));
    TCHECK( dc_canTx(0, DC_BAND_L, HOUR+SEC(58),   SEC(2)));
    TCHECK(refFits(DC_BAND_L, HOUR+SEC(10), SEC(2)));
    TCHECK(!refFits(DC_BAND_L, HOUR+SEC(10)-1, SEC(2)));
    TCHECK(dc_freesIn(0, DC_BAND_L, HOUR, SEC(2)) == SEC(58));
    TCHECK(checkFreesIn(0, DC_BAND_L, SEC(50), SEC(2)) == HOUR+SEC(8));

    // Bands don't share budgets, nor do TX units
    histReset();
    fill(0, DC_BAND_L, SEC(10), 2);
    TCHECK(dc_canTx(0, DC_BAND_M, SEC(100), SEC(36)));
    TCHECK(dc_canTx(0, DC_BAND_K, SEC(100), MS(3600)));
    TCHECK(dc_canTx(0, DC_BAND_N, SEC(100), MS(3600)));
    TCHECK(dc_canTx(0, DC_BAND_P, SEC(100), SEC(360)));
    TCHECK(dc_canTx(0, DC_BAND_Q, SEC(100), SEC(36)));
    TCHECK(dc_canTx(1, DC_BAND_L, SEC(100), SEC(36)));
    dc_record(0, DC_BAND_Q, SEC(100), SEC(36));
    TCHECK(!dc_canTx(0, DC_BAND_Q, SEC(200), US(1)));
    TCHECK(dc_canTx(0, DC_BAND_Q_LOW, SEC(200), SEC(600)));       // no limit, own entry
    TCHECK(dc_freesIn(0, DC_BAND_Q_LOW, SEC(200), SEC(600)) == 0);
    dc_record(0, DC_BAND_Q_LOW, SEC(200), SEC(600));               // nothing to track
    TCHECK(dc_used(0, DC_BAND_Q_LOW, SEC(900)) == 0);
    TCHECK(dc_used(0, DC_BAND_Q, SEC(900)) == SEC(36));

    // A frame across a minute edge is split exactly
    histReset();
    rec(0, DC_BAND_M, SEC(59)+MS(500), SEC(1));
    TCHECK(dc_units[0].us[DC_BAND_M][0] == 500000);
    TCHECK(dc_units[0].us[DC_BAND_M][1] == 500000);
    TCHECK(dc_units[0].headMin == 1);
    // ... and across several
    rec(0, DC_BAND_M, SEC(119), SEC(122));
    TCHECK(dc_units[0].us[DC_BAND_M][1] == 1500000);
    TCHECK(dc_units[0].us[DC_BAND_M][2] == 60000000);
    TCHECK(dc_units[0].us[DC_BAND_M][3] == 60000000);
    TCHECK(dc_units[0].us[DC_BAND_M][4] == 1000000);
    TCHECK(dc_units[0].headMin == 4);
    TCHECK(dc_used(0, DC_BAND_M, SEC(241)) == SEC(123));

    // A frame that starts before the window and ends inside it counts
    histReset();
    rec(0, DC_BAND_P, SEC(50), SEC(20));                           // [50 s, 70 s)
    TCHECK(refUsed(HOUR+SEC(65)) == SEC(5));
    TCHECK(dc_used(0, DC_BAND_P, HOUR+SEC(65)) == SEC(10));        // minute 1's share
    checkBounds(0, DC_BAND_P, HOUR+SEC(65));
    checkBounds(0, DC_BAND_P, HOUR+SEC(55));                       // both minutes

    // Wide sums: a full ring of full slots, summed and compared in 64 bits
    dc_reset();
    dc_units[0].headMin = 100;
    for( int s=0; s < DC_SLOTS; s++ )
        dc_units[0].us[DC_BAND_P][s] = 60000000;
    TCHECK(dc_used(0, DC_BAND_P, 100*MINUTE+SEC(30)) == US(3660000000));
    TCHECK(!dc_canTx(0, DC_BAND_P, 100*MINUTE+SEC(30), US(1)));
    TCHECK(sizeof(dc_used(0, 0, 0)) == 8);
}


// The ring holds minutes headMin-60 .. headMin. A window ending before
// headMin's minute may need minute headMin-61, so it is refused.
static void test_ringEdge () {
    histReset();
    rec(0, DC_BAND_L, 10*MINUTE+SEC(5), SEC(1));
    TCHECK(dc_units[0].headMin == 10);
    TCHECK(!dc_canTx(0, DC_BAND_L, 9*MINUTE, SEC(1)));              // ends in minute 9
    TCHECK(!dc_canTx(0, DC_BAND_L, 10*MINUTE-SEC(1), SEC(1)));      // ends at 10 min
    TCHECK( dc_canTx(0, DC_BAND_L, 10*MINUTE+1-SEC(1), SEC(1)));    // ends 1 us into minute 10
    // From before the edge, the first accepted time is the edge itself
    ustime_t d = checkFreesIn(0, DC_BAND_L, 9*MINUTE, SEC(1));
    TCHECK(9*MINUTE + d == 10*MINUTE+1-SEC(1));

    // Full in minute 10: past the edge the band stays full until minute 10
    // leaves the hour
    histReset();
    rec(0, DC_BAND_L, 10*MINUTE, SEC(36));
    d = checkFreesIn(0, DC_BAND_L, 9*MINUTE, SEC(1));
    TCHECK(9*MINUTE + d == 11*MINUTE+HOUR-SEC(1));
    for( ustime_t t = 10*MINUTE+1-SEC(1); t < 9*MINUTE+d; t += SEC(37) )
        TCHECK(!dc_canTx(0, DC_BAND_L, t, SEC(1)));
    // and the exact rule's earliest fit after the frame, 10 min + 1 h, is
    // less than one bucket before
    TCHECK(refFits(DC_BAND_L, 10*MINUTE+HOUR, SEC(1)));
    TCHECK(!refFits(DC_BAND_L, 10*MINUTE+HOUR-1, SEC(1)));
    TCHECK(9*MINUTE + d - (10*MINUTE+HOUR) <= MINUTE);
}


// Station's clock starts near zero at boot, so the first hour's windows
// start before time 0. They must give the exact sum, with no negative minute
// or slot index.
static void test_earlyUptime () {
    histReset();
    TCHECK(dc_used(0, DC_BAND_L, 0) == 0);
    TCHECK(dc_canTx(0, DC_BAND_L, 0, 0));
    dc_record(0, DC_BAND_L, 0, 0);                                 // zero airtime records nothing
    TCHECK(dc_units[0].headMin == 0);
    TCHECK(maxSlot(0) == 0);
    TCHECK(dc_used(0, DC_BAND_L, 1) == 0);

    static const ustime_t ends[][2] = {   // a 1 us frame ending at, then a window ending at
        { 1,           1           },
        { 59999999,    59999999    },
        { 60000000,    60000000    },     // the minute 0/1 edge
        { 60000001,    60000001    },
        { 30*MINUTE,   30*MINUTE   },
        { HOUR-1,      HOUR-1      },
        { HOUR-1,      HOUR        },
    };
    for( int i=0; i < (int)SIZE_ARRAY(ends); i++ ) {
        if( ends[i][0] > H.lastEnd )
            rec(0, DC_BAND_L, ends[i][0]-1, US(1));
        TCHECK(dc_used(0, DC_BAND_L, ends[i][1]) == refUsed(ends[i][1]));
        checkBounds(0, DC_BAND_L, ends[i][1]);
    }
    TCHECK(dc_used(0, DC_BAND_L, HOUR) == US(6));
    // Past the first hour the window no longer starts at 0: the frame at
    // [0, 1 us) has left it, but its minute hasn't, so it is one slot over
    TCHECK(refUsed(HOUR+1) == US(5));
    TCHECK(dc_used(0, DC_BAND_L, HOUR+1) == US(6));
    checkBounds(0, DC_BAND_L, HOUR+1);

    // Full in the first minute, then the earliest fit
    histReset();
    rec(0, DC_BAND_L, 0, SEC(36));
    TCHECK(checkFreesIn(0, DC_BAND_L, 2*MINUTE, SEC(1)) == HOUR+SEC(59)-2*MINUTE);
}


// --------------------------------------------------------------------------------
// Against the reference, at scale
// --------------------------------------------------------------------------------

// Exact airtime of periodic frames [i*period, i*period+air), i < n, in the
// hour ending at end
static ustime_t periodicRef (ustime_t period, ustime_t air, sL_t n, ustime_t end) {
    ustime_t wbeg = end - HOUR;
    if( wbeg < 0 ) wbeg = 0;
    sL_t i = (wbeg - air) / period;
    if( i < 0 ) i = 0;
    ustime_t sum = 0;
    for( ; i < n && i*period < end; i++ )
        sum += overlap(i*period, i*period+air, wbeg, end);
    return sum;
}

// Two hours of frames with a fixed gap, from time 0, recorded whatever the
// budget, as under nodc. At the end of every minute, and 37 s past it, the
// slots are checked against the exact sum.
static void stress (const char* what, ustime_t air, ustime_t gap, int band) {
    dc_reset();
    ustime_t period = air + gap;
    ustime_t worst = 0;
    sL_t n = 0;
    for( int k=1; k <= 120; k++ ) {
        for( int phase=0; phase < 2; phase++ ) {
            ustime_t end = k*MINUTE + (phase ? SEC(37) : 0);
            while( n*period + air <= end ) {
                dc_record(0, band, n*period, air);
                n += 1;
            }
            ustime_t used = dc_used(0, band, end);
            ustime_t ref  = periodicRef(period, air, n, end);
            TCHECK(used >= ref);
            TCHECK(used - ref <= oldestSlot(0, band, end));
            TCHECK(maxSlot(0) <= 60000000);
            if( used - ref > worst )
                worst = used - ref;
        }
    }
    fprintf(stderr, "dutycycle: %s, %lld frames in 2h: worst excess %lld us, largest slot %u us\n",
            what, (long long)n, (long long)worst, maxSlot(0));
    if( gap == 0 )
        TCHECK(maxSlot(0) == 60000000);
}


static u4_t rndState;

static u4_t rnd () {   // xorshift32: the same sequence on every target
    rndState ^= rndState << 13;
    rndState ^= rndState >> 17;
    rndState ^= rndState << 5;
    return rndState;
}

static ustime_t rndRange (ustime_t lo, ustime_t hi) {   // [lo, hi]
    uL_t r = ((uL_t)rnd() << 32) | rnd();
    return lo + (ustime_t)(r % (uL_t)(hi - lo + 1));
}

// Random histories over two to three hours: short and long frames, frames
// starting or ending on a minute edge, back to back or far apart. Queries
// start once the last frame has ended, as the scheduler's do, and their
// window starts on the edges of frames and minutes, where the oldest slot is
// most likely to stick out.
static void test_adversarial () {
    static const s1_t bands[] = { DC_BAND_N, DC_BAND_L, DC_BAND_P };
    rndState = 0x5EED0005;
    int queries = 0;
    for( int h=0; h < 150; h++ ) {
        int band = bands[h % 3];
        histReset();
        ustime_t t = rnd() % 4 == 0 ? 0 : rndRange(0, 3*HOUR);
        int nframes = 5 + rnd() % 40;
        for( int i=0; i < nframes; i++ ) {
            ustime_t air;
            switch( rnd() % 4 ) {
            case 0:  air = rndRange(1, MS(5));       break;   // FSK-short
            case 1:  air = rndRange(MS(36), SEC(3)); break;   // one or two minutes
            case 2:  air = rndRange(SEC(55), SEC(65)); break; // straddles at least one edge
            default: air = rndRange(SEC(1), SEC(200)); break; // several minutes
            }
            switch( rnd() % 4 ) {
            case 0:  t = (t/MINUTE + 1) * MINUTE; break;                   // start on an edge
            case 1:  t = (t/MINUTE + 1 + rnd()%3) * MINUTE - air; break;   // end on an edge
            case 2:  break;                                                 // back to back
            default: t += rndRange(MS(10), 20*MINUTE); break;
            }
            if( t < H.lastEnd )
                t = H.lastEnd;
            rec(0, band, t, air);
            t += air;
        }
        for( int q=0; q < 12; q++ ) {
            // Choose where the window starts: an edge of a frame or a minute,
            // nudged by -1, 0 or +1 us, or anywhere
            const frame_t* f = &H.f[rnd() % H.n];
            ustime_t wbeg;
            switch( rnd() % 5 ) {
            case 0:  wbeg = f->beg; break;
            case 1:  wbeg = f->beg + f->air; break;
            case 2:  wbeg = (f->beg/MINUTE) * MINUTE; break;
            case 3:  wbeg = (f->beg/MINUTE + 1) * MINUTE; break;
            default: wbeg = rndRange(0, H.lastEnd); break;
            }
            wbeg += (ustime_t)(rnd() % 3) - 1;
            ustime_t air = rnd() % 2 ? rndRange(1, MS(50)) : rndRange(1, dc_budget(band));
            ustime_t txtime = wbeg + HOUR - air;
            if( txtime < H.lastEnd )
                txtime = H.lastEnd + rndRange(0, MINUTE);
            checkBounds(0, band, txtime + air);
            checkFreesIn(0, band, txtime, air);
            queries += 1;
        }
        // A frame longer than the whole budget never fits
        TCHECK(checkFreesIn(0, band, H.lastEnd, dc_budget(band)+1) == USTIME_MAX);
    }
    fprintf(stderr, "dutycycle: 150 random histories, %d queries against the exact reference\n", queries);
}


// --------------------------------------------------------------------------------

void selftest_dutycycle () {
    // The memory stated for the window. It must not drift on any target.
    TCHECK(sizeof(dc_unit_t) == 1468);

    test_bands();
    test_concentratord();
    test_window();
    test_ringEdge();
    test_earlyUptime();

    // Recorded while nodc is on, judged once it is off: four 20-byte SF12
    // frames in N are 5.3 s, past its 3.6 s budget
    histReset();
    ustime_t air = s2e_calcDnAirTime(rps_make(SF12, BW125), 20, 0, 0);
    TCHECK(air == 1318996);
    for( int i=0; i < 4; i++ )
        rec(0, DC_BAND_N, SEC(10) + i*SEC(5), air);
    TCHECK(!dc_canTx(0, DC_BAND_N, SEC(40), air));
    TCHECK(checkFreesIn(0, DC_BAND_N, SEC(40), air) == HOUR+MINUTE-SEC(40)-air);
    TCHECK(checkFreesIn(0, DC_BAND_N, SEC(40), SEC(9)+MS(200)) == USTIME_MAX);

    ustime_t sf7 = s2e_calcDnAirTime(rps_make(SF7, BW125), 8, 0, 0);
    ustime_t fsk = s2e_calcDnAirTime(RPS_FSK, 12, 0, 0);
    ustime_t sf12 = s2e_calcDnAirTime(rps_make(SF12, BW125), 51, 0, 0);
    TCHECK(sf7 == 36096 && fsk == 3680 && sf12 == 2302099);
    stress("8-byte SF7 at 10 ms gaps", sf7, MS(10), DC_BAND_M);
    stress("12-byte FSK at 10 ms gaps", fsk, MS(10), DC_BAND_M);
    stress("51-byte SF12 back to back", sf12, 0, DC_BAND_P);

    test_adversarial();

    // A port may point the window at its own storage
    static dc_unit_t other[MAX_TXUNITS];
    dc_unit_t* saved = dc_units;
    dc_units = other;
    dc_record(1, DC_BAND_L, SEC(10), SEC(1));
    TCHECK(other[1].us[DC_BAND_L][0] == 1000000);
    dc_reset();
    TCHECK(other[1].us[DC_BAND_L][0] == 0);
    dc_units = saved;

    dc_reset();
}
