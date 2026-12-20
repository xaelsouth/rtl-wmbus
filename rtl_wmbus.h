#ifndef RTL_WMBUS_H
#define RTL_WMBUS_H

/*-
 * Copyright (c) 2026 <xael.south@yandex.com>
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */

/*
 * To receive packets inside another program, compile rtl_wmbus.c with -DRTL_WMBUS_LIBRARY (no main function)
 * and call the functions below. The state is global: receive one signal at a time.
*/

#include <stddef.h>
#include <stdint.h>

#define RTL_WMBUS_FREQUENCY 868950000u      // T1 and C1 [Hz]
#define RTL_WMBUS_SAMPLE_RATE 1600000u      // [Hz]

struct rtl_wmbus_packet
{
    const char *algorithm;
    const char *mode;           // "T1", "C1" or "S1"
    unsigned crc_ok;
    unsigned err_3outof6;       // always 0 for S1
    const char *timestamp;
    unsigned packet_rssi;
    unsigned current_rssi;
    uint32_t serial;
    const uint8_t *data;        // without CRCs
    size_t len;
};

/* The packet is valid only during the call. */
typedef void (*rtl_wmbus_packet_handler)(void *ctx, const struct rtl_wmbus_packet *packet);

/* Start a new signal, with or without the T1/C1 and S1 decoders. */
void rtl_wmbus_reset(int enable_t1_c1, int enable_s1);

/* Demodulate interleaved unsigned 8 bit I/Q samples. len is the number of bytes and must be even. */
void rtl_wmbus_process(const uint8_t *samples, size_t len, rtl_wmbus_packet_handler handler, void *ctx);

#endif /* RTL_WMBUS_H */
