#include <stddef.h>
#include <stdint.h>
#include <time.h>

#if WINDOWS_BUILD
#else
#include <sys/time.h>
#endif

/* Maximum Wireless M-Bus frame on air: L field, data and all CRC fields (format A, L = 255). */
#define WMBUS_PACKET_MAX_SIZE 290u


int make_time_string(char* timestamp, size_t timestamp_size)
{
    memset(timestamp, 0, timestamp_size);

#if WINDOWS_BUILD
    time_t now;
    if (time(&now) == (time_t)-1)
        return -1;

    struct tm* timeinfo = gmtime(&now);
    if (timeinfo == NULL)
        return -1;

    strftime(timestamp, timestamp_size, "%Y-%m-%d %H:%M:%S.000000", timeinfo);
#else
    struct timeval tv;
    if (gettimeofday(&tv, NULL) != 0)
        return -1;

    struct tm timeinfo;
    if (gmtime_r(&tv.tv_sec, &timeinfo) == NULL)
        return -1;

    char fmt[timestamp_size];
    strftime(fmt, sizeof(fmt), "%Y-%m-%d %H:%M:%S.%%06u", &timeinfo);
    snprintf(timestamp, timestamp_size, fmt, tv.tv_usec);
#endif

    return 0;
}

/** @brief Sparse Ones runs in time proportional to the number
 *         of 1 bits.
 *
 *   From: http://gurmeet.net/puzzles/fast-bit-counting-routines
 */
static inline unsigned count_set_bits_sparse_one(uint32_t n)
{
    unsigned count = 0;

    while (n)
    {
        count++;
        n &= (n - 1); // set rightmost 1 bit in n to 0
    }

    return count;
}


static inline unsigned count_set_bits(uint32_t n)
{
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_popcount(n);
#else
    return count_set_bits_sparse_one(n);
#endif
}
