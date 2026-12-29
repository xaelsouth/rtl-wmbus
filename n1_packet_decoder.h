#ifndef N1_PACKET_DECODER_H
#define N1_PACKET_DECODER_H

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

/* Wireless M-Bus mode N (169 MHz, EN 13757-4) receiver

   raw I/Q -> frequency shift of the channel to 0 Hz -> integrate and dump to 200 kS/s
   -> FIR low-pass and decimation to 20 kS/s (2.4 kb/s) or 40 kS/s (4.8 kb/s) -> FM discriminator -> moving average
   over half a bit -> preamble 0x5555 + sync word, searched at every sample with a threshold from the window itself,
   so independent of the carrier offset
   -> DC (carrier offset) from the preamble, held for the packet -> zero-crossing clock recovery
   -> NRZ bytes -> format A/B length, CRC check and CRC stripping.

   The input sample rate is a multiple of 800 kHz, as for T1/C1 and S1.
   The frequency shift uses a precomputed table of cos/sin at a 6.25 kHz step, like the
   +-325 kHz shift of T1/C1 and S1: the channel offset (channel frequency - center frequency)
   must be a multiple of 6.25 kHz, i.e. the center frequency a multiple of 6.25 kHz. */

#include <complex.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rtlwmbus_settings.h"
#include "atan2.h"
#include "t1_c1_packet_decoder.h"

#define N_STAGE1_RATE_KHZ       200u         // rate after integrate and dump
#define N_FREQ_STEP_HZ          6250L        // frequency shift table step
#define N_FIR_TAPS              127u
#define N_CHANNEL_MARGIN_HZ     10000.0      // channel must lie within fs/2 - margin
#define N_PREAMBLE              0x5555u
#define N_PREAMBLE_BITS         16u
#define N_SYNC_FORMAT_A         0xF68Du
#define N_SYNC_FORMAT_B         0xF672u
#define N_SYNC_BITS             16u
#define N_SYNC_MASK             ((1u << N_SYNC_BITS) - 1u)
#define N_SYNC_WINDOW_BITS      (N_PREAMBLE_BITS + N_SYNC_BITS)   // bits checked by the sync search
#define N_PREAMBLE_ERRORS       1u           // bit errors allowed in the 16 preamble bits
#define N_DC_BITS               N_PREAMBLE_BITS   // preamble bits averaged for the DC estimate
#define N_CLOCK_GAIN            0.05f        // payload clock recovery loop gain
#define N_MIN_PACKET            12u          // shorter frames (with CRCs) are taken as noise
#define N_BIT_CENTER_PHASE      0.5f         // clock phase of a bit center; crossings at 0
#define N_RSSI_ALPHA            0.3f         // RSSI smoothing (one-pole low-pass)
#define N_MAVG_BITS             0.5f         // post-filter length in bits (moving average)
#define N_CAPTURE_RATIO         2.0f         // a new sync word during a packet must be this much stronger
#define N_HAMMING_A             0.54         // Hamming window: a - b cos(...)
#define N_HAMMING_B             (1.0 - N_HAMMING_A)

/* Channel filter and rate after it, per bit rate (8.33 samples per bit in both cases). */
#define N_BITRATE_2K4           2400.f       // channels c, d
#define N_BITRATE_4K8           4800.f       // channels a, b, e, f
#define N_BITRATE_SPLIT         ((N_BITRATE_2K4 + N_BITRATE_4K8) / 2.f)
#define N_CUTOFF_4K8_HZ         9000.0       // channels a, b, e, f
#define N_CUTOFF_2K4_HZ         7000.0       // channels c, d
#define N_STAGE2_RATE_4K8       40000u       // S/s, 8.33 samples per bit at 4.8 kb/s (d2 = 5)
#define N_STAGE2_RATE_2K4       20000u       // S/s, 8.33 samples per bit at 2.4 kb/s (d2 = 10)

/* Soft sample history: the sync search looks back N_SYNC_WINDOW_BITS bits, and the eye
   center can be found up to one bit later, so it needs N_SYNC_WINDOW_BITS + 1 bits of
   samples (33 * 9 = 297), rounded up to a power of 2 for the index mask (512). */
#define N_CEIL_DIV(a, b)        (((a) + (b) - 1u) / (b))
#define N_MAX(a, b)             ((a) > (b) ? (a) : (b))
#define N_SPB_MAX               N_MAX(N_CEIL_DIV(N_STAGE2_RATE_4K8, (unsigned)N_BITRATE_4K8), \
                                      N_CEIL_DIV(N_STAGE2_RATE_2K4, (unsigned)N_BITRATE_2K4))
#define N_OR_SHIFT(v, s)        ((v) | ((v) >> (s)))
#define N_SMEAR(v)              N_OR_SHIFT(N_OR_SHIFT(N_OR_SHIFT(N_OR_SHIFT(N_OR_SHIFT(v, 1), 2), 4), 8), 16)
#define N_POW2_CEIL(x)          (N_SMEAR((x) - 1u) + 1u)
#define N_XHIST                 N_POW2_CEIL((N_SYNC_WINDOW_BITS + 1u) * N_SPB_MAX)
_Static_assert((N_XHIST & (N_XHIST - 1u)) == 0u, "N_XHIST must be a power of 2 (index mask)");

struct n_channel
{
    /* Configuration. */
    char name[8];                   // channel name for messages, e.g. "Nc"
    char letter;                    // channel letter, printed in the mode as "N1a" .. "N1f"

    /* Frequency shift: one period of cos/sin at the table step, walked with a fixed index step. */
    float *lut_cos, *lut_sin;       // cos(2 pi k / lut_len), -sin(2 pi k / lut_len)
    unsigned lut_len, lut_step, lut_pos;

    /* Stage 1: integrate and dump. */
    unsigned d1, d1_count;
    float complex acc;

    /* Stage 2: FIR low-pass with decimation. */
    float taps[N_FIR_TAPS];
    float complex hist[2*N_FIR_TAPS];   // mirrored ring buffer
    unsigned hist_pos, d2, d2_count;
    float fs2;                      // rate after stage 2
    float sps;                      // samples per bit at fs2

    /* Demodulation. */
    float complex last;
    float *mavg;                    // moving average post-filter (half a bit)
    unsigned mavg_len, mavg_pos;
    float mavg_sum;
    float rssi;

    /* Soft sample history for the sync search, the DC estimate and the clock start. */
    float xhist[N_XHIST];
    unsigned xpos;                  // number of samples written

    /* Sync search: consecutive matching samples. */
    unsigned match_first, match_count;
    uint32_t match_sync;
    int match_invert;

    /* Payload clock recovery. */
    float phase, phase_step;        // bit clock: crossings at phase 0, bit centers at 0.5
    float z_last;                   // previous sample minus dc_held
    float dc_held;                  // carrier offset [Hz] from the preamble, held for the packet
    int invert;                     // polarity found by the sync search

    /* Packet. */
    int in_packet;
    int b_frame_type;
    unsigned nbits, byte;
    unsigned l, L;
    unsigned packet_rssi;
    __attribute__((__aligned__(16))) uint8_t packet[WMBUS_PACKET_MAX_SIZE];
    __attribute__((__aligned__(16))) char timestamp[64];
};

/* fs_kHz: input sample rate, a multiple of 800 kHz. offset_hz: channel frequency - center frequency.
   Returns 0 on success, -1 if the channel is outside the input band, -2 if offset_hz is not a
   multiple of the frequency shift table step (6.25 kHz). */
static int n_channel_init(struct n_channel *ch, const char *name, unsigned fs_kHz, long offset_hz, float bitrate)
{
    memset(ch, 0, sizeof(*ch));
    snprintf(ch->name, sizeof(ch->name), "%s", name);
    ch->letter = name[1] ? name[1] : '?';

    const long fs_hz = (long)fs_kHz * 1000L;
    if (labs(offset_hz) + (long)N_CHANNEL_MARGIN_HZ >= fs_hz / 2) return -1;
    if (offset_hz % N_FREQ_STEP_HZ != 0) return -2;

    /* Shifting by -offset: sample n is multiplied by exp(-j 2 pi offset n / fs). With
       offset = m * step and fs = lut_len * step this is entry (m * n) mod lut_len of a table of
       exp(-j 2 pi k / lut_len), so the index advances by m (mod lut_len) per sample. */
    ch->lut_len = (unsigned)(fs_hz / N_FREQ_STEP_HZ);       // 256 at 1.6 MHz
    const long m = offset_hz / N_FREQ_STEP_HZ;
    ch->lut_step = (unsigned)(((m % (long)ch->lut_len) + (long)ch->lut_len) % (long)ch->lut_len);
    ch->lut_cos = malloc(ch->lut_len * sizeof(ch->lut_cos[0]));
    ch->lut_sin = malloc(ch->lut_len * sizeof(ch->lut_sin[0]));
    if (!ch->lut_cos || !ch->lut_sin) exit(EXIT_FAILURE);
    for (unsigned k = 0; k < ch->lut_len; k++)
    {
        const double phi = 2.0 * M_PI * (double)k / (double)ch->lut_len;
        ch->lut_cos[k] = (float)cos(phi);
        ch->lut_sin[k] = (float)-sin(phi);                  // minus: shift towards 0 Hz
    }

    ch->d1 = fs_kHz / N_STAGE1_RATE_KHZ;                     // 8 at 1.6 MHz
    const float fs1 = (float)(fs_kHz * 1000u / ch->d1);

    /* Low-pass cutoff and stage-2 rate per bit rate (N_CUTOFF_*, N_STAGE2_RATE_*): the
       cutoff covers the +-2.4 kHz deviation and the bit rate plus a few kHz of carrier offset. */
    const int fast = (bitrate > N_BITRATE_SPLIT);
    const double cutoff_hz = fast ? N_CUTOFF_4K8_HZ : N_CUTOFF_2K4_HZ;
    ch->d2 = (unsigned)lroundf(fs1) / (fast ? N_STAGE2_RATE_4K8 : N_STAGE2_RATE_2K4);   // 5 or 10
    ch->fs2 = fs1 / (float)ch->d2;

    /* Windowed sinc (Hamming), unity gain at DC. */
    const int mid = (int)N_FIR_TAPS / 2;
    float sum = 0.f;
    for (int k = 0; k < (int)N_FIR_TAPS; k++)
    {
        const double x = (double)(k - mid);
        const double wc = 2.0 * cutoff_hz / fs1;
        const double sinc = (k == mid) ? wc : sin(M_PI * wc * x) / (M_PI * x);
        const double win = N_HAMMING_A - N_HAMMING_B * cos(2.0 * M_PI * k / (N_FIR_TAPS - 1));
        ch->taps[k] = (float)(sinc * win);
        sum += ch->taps[k];
    }
    for (unsigned k = 0; k < N_FIR_TAPS; k++) ch->taps[k] /= sum;

    ch->sps = ch->fs2 / bitrate;
    ch->mavg_len = (unsigned)lroundf(ch->sps * N_MAVG_BITS);
    if (ch->mavg_len < 1u) ch->mavg_len = 1u;
    ch->mavg = calloc(ch->mavg_len, sizeof(ch->mavg[0]));
    if (!ch->mavg) exit(EXIT_FAILURE);

    ch->phase_step = 1.f / ch->sps;
    return 0;
}

static void n_channel_free(struct n_channel *ch)
{
    free(ch->mavg);
    free(ch->lut_cos);
    free(ch->lut_sin);
    ch->mavg = ch->lut_cos = ch->lut_sin = NULL;
}

/* The sample that lies a given number of bit periods (bits) before sample pos, rounded to
   the nearest sample. It is a bit center only if pos is one: the sync search tries every
   position, and the middle of the run of matching positions is taken as the center. */
static inline float n_xhist_at(const struct n_channel *ch, unsigned pos, unsigned bits)
{
    const unsigned back = (unsigned)lroundf((float)bits * ch->sps);
    return ch->xhist[(pos - back) & (N_XHIST - 1u)];
}

/* Checks whether the 32 bits ending at sample pos are preamble 0x5555 + a sync word.
   The threshold is the mean of the 32 soft values, so the check does not depend on the
   carrier (DC) offset: 0x5555F672 and 0x5555F68D are nearly balanced. */
static int n_match_sync(const struct n_channel *ch, unsigned pos, uint32_t *sync, int *invert)
{
    float v[N_SYNC_WINDOW_BITS], mean = 0.f;
    for (unsigned k = 0; k < N_SYNC_WINDOW_BITS; k++)
    {
        v[k] = n_xhist_at(ch, pos, N_SYNC_WINDOW_BITS - 1u - k);    // oldest first
        mean += v[k];
    }
    mean /= (float)N_SYNC_WINDOW_BITS;

    uint32_t r = 0;
    for (unsigned k = 0; k < N_SYNC_WINDOW_BITS; k++) r = (r << 1) | (v[k] >= mean ? 1u : 0u);

    /* Try both polarities: with an I/Q swap or spectral inversion in the receiver, 0 and 1
       swap frequencies, and the inverted pattern is received. invert is kept for the payload. */
    for (int inv = 0; inv < 2; inv++)
    {
        const uint32_t w = inv ? ~r : r;
        const uint32_t s = w & N_SYNC_MASK;
        if ((s == N_SYNC_FORMAT_A || s == N_SYNC_FORMAT_B) &&
            count_set_bits((w >> N_SYNC_BITS) ^ N_PREAMBLE) <= N_PREAMBLE_ERRORS)
        {
            *sync = s;
            *invert = inv;
            return 1;
        }
    }
    return 0;
}

static void n_packet_done(struct n_channel *ch)
{
    const unsigned crc_ok = ch->b_frame_type ? check_calc_crc_wmbus_b_frame_type(ch->packet, ch->L)
                                             : check_calc_crc_wmbus(ch->packet, ch->L);

    /* Mode "N1a" .. "N1f": like "T1"/"C1"/"S1", followed by the channel letter.
       With -v the algorithm is shown as "zca;" (zero-crossing clock algorithm). */
    if (opts_show_used_algorithm) fprintf(stdout, "zca;");
    fprintf(stdout, "N1%c;%u;1;%s;%u;%u;%08X;", ch->letter,
            crc_ok ? 1u : 0u, ch->timestamp, ch->packet_rssi, (unsigned)ch->rssi, get_serial(ch->packet));

    const unsigned len = ch->b_frame_type ? cook_pkt_b_frame_type(ch->packet, ch->L)
                                          : cook_pkt(ch->packet, ch->L);
    fprintf(stdout, "0x");
    for (unsigned l = 0; l < len; l++) fprintf(stdout, "%02x", ch->packet[l]);
    fprintf(stdout, "\n");
    fflush(stdout);

    ch->in_packet = 0;
}

/* Start receiving a packet at the current sample (now). The last bit of the sync word was
   centered on sample center. */
static void n_start_packet(struct n_channel *ch, unsigned center, unsigned now)
{
    /* DC (carrier offset) from the balanced preamble: the 16 bits before the sync word. */
    float s = 0.f;
    for (unsigned k = 0; k < N_DC_BITS; k++) s += n_xhist_at(ch, center, N_SYNC_BITS + k);
    ch->dc_held = s / (float)N_DC_BITS;

    ch->in_packet = 1;
    ch->invert = ch->match_invert;
    ch->b_frame_type = (ch->match_sync == N_SYNC_FORMAT_B);
    ch->nbits = ch->byte = ch->l = 0;
    ch->L = 1;                      // until the L field is known
    ch->packet_rssi = (unsigned)ch->rssi;

    /* Bit centers are at phase 0.5: the next one is one bit after center. The run is only
       detected (now - center) samples after the center, so the phase has already advanced by
       that many steps; the fractional part is where sample now lies within its bit. Sample now
       is not demodulated (the caller returns), so it becomes z_last for the next sample, and a
       zero crossing between the two is not missed. */
    ch->phase = N_BIT_CENTER_PHASE + (float)(now - center) * ch->phase_step;
    ch->phase -= floorf(ch->phase);
    ch->z_last = ch->xhist[now & (N_XHIST - 1u)] - ch->dc_held;

#ifdef N_DEBUG
    fprintf(stderr, "%s: sync %04X inv=%d dc=%.0f Hz rssi=%.0f width=%u\n", ch->name, ch->match_sync,
            ch->invert, ch->dc_held, ch->rssi, ch->match_count);
#endif
}

static void n_rx_bit(struct n_channel *ch, unsigned bit)
{
    ch->byte = (ch->byte << 1) | (bit ^ (unsigned)ch->invert);
    if (++ch->nbits < 8u) return;

    ch->packet[ch->l++] = (uint8_t)ch->byte;
    ch->nbits = ch->byte = 0;

    /* The first byte is the L field. In format A it excludes the CRCs, so the full length on
       air adds one CRC per block (FULL_TLG_LENGTH_FROM_L_FIELD); in format B it already
       includes them. A length out of range means the sync word was a false detection (noise),
       so the packet is dropped. */
    if (ch->l == 1u)
    {
        const unsigned L = ch->packet[0];
        ch->L = ch->b_frame_type ? (unsigned)get_mode_b_tlg_length((uint8_t)L)
                                 : FULL_TLG_LENGTH_FROM_L_FIELD[L];
        if (ch->L > WMBUS_PACKET_MAX_SIZE || ch->L < N_MIN_PACKET)
        {
#ifdef N_DEBUG
            fprintf(stderr, "%s: bad L %02X\n", ch->name, L);
#endif
            ch->in_packet = 0;
            return;
        }
        make_time_string(ch->timestamp, sizeof(ch->timestamp));
    }

    if (ch->l >= ch->L) n_packet_done(ch);
}

/* Demodulate one filtered sample at the decimated rate (fs2). */
static void n_demod_sample(struct n_channel *ch, float complex y)
{
    /* FM discriminator: the angle of y * conj(last) is the phase advance since the previous
       sample, i.e. 2 pi f / fs2. The atan2 helpers return angle/pi, so f = result * fs2 / 2.
       The result is in Hz: about -2.4 kHz for a 0 and +2.4 kHz for a 1, plus the carrier
       offset. The amplitude of y does not matter. */
#if ATAN2_APPROX_ENABLED
    const float f = atan2_approximation2(y * conjf(ch->last)) * ch->fs2 * 0.5f;
#else
    const float f = atan2_libm(y * conjf(ch->last)) * ch->fs2 * 0.5f;
#endif
    ch->last = y;

    /* Simple RSSI value filter (PT1). */
    ch->rssi = (1.f - N_RSSI_ALPHA) * ch->rssi + N_RSSI_ALPHA * cabsf(y);

    /* Moving average post-filter over half a bit (4 samples at 8.3 samples per bit). It removes
       discriminator noise above the bit rate; a full bit would smear neighbouring bits into the
       bit center whenever the timing is slightly off. */
    ch->mavg_sum += f - ch->mavg[ch->mavg_pos];
    ch->mavg[ch->mavg_pos] = f;
    if (++ch->mavg_pos >= ch->mavg_len) ch->mavg_pos = 0;
    const float x = ch->mavg_sum / (float)ch->mavg_len;

    const unsigned now = ch->xpos;
    ch->xhist[now & (N_XHIST - 1u)] = x;
    ch->xpos++;

    /* Sync search at every sample, independent of any clock. A sync word matches on a run of
       consecutive samples (the eye opening); its middle is taken as the bit center. During a
       packet a new sync word is only taken if it is much stronger (datagram collision). */
    {
        uint32_t sync;
        int inv;
        const int eligible = !ch->in_packet || ch->rssi > N_CAPTURE_RATIO * (float)ch->packet_rssi;
        const int match = eligible && (now >= N_XHIST) && n_match_sync(ch, now, &sync, &inv);
        int run_ended = 0;
        if (match && (ch->match_count == 0 || (sync == ch->match_sync && inv == ch->match_invert)))
        {
            if (ch->match_count++ == 0)
            {
                ch->match_first = now;
                ch->match_sync = sync;
                ch->match_invert = inv;
            }
            /* The eye cannot be wider than one bit: stop at sps samples, so a clean signal
               does not delay the packet start into the first payload bit. */
            run_ended = ((float)ch->match_count >= ch->sps);
        }
        else run_ended = (ch->match_count != 0);

        if (run_ended)
        {
            const unsigned center = ch->match_first + (ch->match_count - 1u) / 2u;
#ifdef N_DEBUG
            if (ch->in_packet) fprintf(stderr, "%s: stronger packet, dropping current one\n", ch->name);
#endif
            n_start_packet(ch, center, now);
            ch->match_count = 0;
            return;
        }
        /* Nothing more to do outside a packet. During a packet, a run in progress may be a
           stronger packet taking over; its bits must not be added to the current packet. */
        if (!ch->in_packet || ch->match_count != 0) return;
    }

    /* Payload: zero-crossing clock recovery, crossings at phase 0, bits sampled at phase 0.5.
       At each crossing the phase error e (ideally 0) is corrected by N_CLOCK_GAIN * e, so one
       noisy crossing hardly moves the clock while a bit-rate error is followed within about
       1 / N_CLOCK_GAIN = 20 crossings. Without crossings (runs of equal bits) the phase runs
       on at the nominal rate. The bit is the sign of the sample at phase 0.5, relative to the
       carrier offset held from the preamble. */
    const float z = x - ch->dc_held;
    if ((z >= 0.f) != (ch->z_last >= 0.f))
    {
        const float frac = ch->z_last / (ch->z_last - z);    // crossing between samples, 0..1
        float e = ch->phase - (1.f - frac) * ch->phase_step; // phase at the crossing
        e -= floorf(e + 0.5f);                               // wrap to [-0.5, 0.5)
        ch->phase -= N_CLOCK_GAIN * e;
    }
    ch->z_last = z;

    const float prev = ch->phase;
    ch->phase += ch->phase_step;
    if (prev < N_BIT_CENTER_PHASE && ch->phase >= N_BIT_CENTER_PHASE) n_rx_bit(ch, z >= 0.f ? 1u : 0u);
    if (ch->phase >= 1.f) ch->phase -= 1.f;
    else if (ch->phase < 0.f) ch->phase += 1.f;
}

/* One raw I/Q sample at the input rate. */
static inline void n_channel_process(struct n_channel *ch, float i, float q)
{
    const float c = ch->lut_cos[ch->lut_pos];
    const float d = ch->lut_sin[ch->lut_pos];

    /* (i + jq) * (c + jd): shift the channel to 0 Hz. */
    ch->acc += (i * c - q * d) + (i * d + q * c) * _Complex_I;
    ch->lut_pos += ch->lut_step;
    if (ch->lut_pos >= ch->lut_len) ch->lut_pos -= ch->lut_len;

    /* Stage 1, integrate and dump: the mean of d1 consecutive samples is one 200 kS/s sample.
       This is a FIR with d1 equal taps plus decimation by d1. Its nulls are at multiples of
       200 kHz, exactly the frequencies that fold onto 0 Hz (the channel) after decimating to
       200 kS/s. Blocks do not overlap, so no history is needed, only the accumulator. */
    if (++ch->d1_count < ch->d1) return;

    const float complex s = ch->acc / (float)ch->d1; // Average samples.
    ch->acc = 0.f; // And reset.
    ch->d1_count = 0;

    /* Stage 2: every 200 kS/s sample goes into the history (stored twice, so the newest
       N_FIR_TAPS samples are always contiguous), but the dot product is computed only for
       every d2-th sample: the outputs in between would be dropped by the decimation anyway.
       The low-pass must see every sample, or neighbouring channels would alias into this one. */
    ch->hist[ch->hist_pos] = ch->hist[ch->hist_pos + N_FIR_TAPS] = s;
    if (++ch->hist_pos >= N_FIR_TAPS) ch->hist_pos = 0;

    if (++ch->d2_count < ch->d2) return;
    ch->d2_count = 0;

    /* FIR and decimate. */
    float complex y = 0.f;
    const float complex *h = &ch->hist[ch->hist_pos]; // oldest first
    for (unsigned k = 0; k < N_FIR_TAPS; k++) y += ch->taps[k] * h[k];

    /* And demodulate, finally. */
    n_demod_sample(ch, y);
}

#endif /* N1_PACKET_DECODER_H */
