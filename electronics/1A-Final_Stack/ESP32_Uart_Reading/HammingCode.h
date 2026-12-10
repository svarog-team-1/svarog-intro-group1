#ifndef HAMMINGCODE_H
#define HAMMINGCODE_H

#include <stdint.h>
#include <stdbool.h>

#define DATA_BITS     72
#define HAMMING_BITS  79  // 72 data bits + 7 SEC parity bits
#define DATA_BYTES    9   // 3 bytes (msClock) + 6 bytes (3x int16_t)
#define PACKET_BYTES  10  // 9 data bytes + 1 byte SECDED Hamming code

// Packed struct matching the exact STM32 UART format (10 bytes total)
typedef struct __attribute__((packed)) {
    uint8_t msClock[3];      // 24-bit unsigned timestamp from STM32 (little-endian)
    int16_t telemetry[3];    // 3 x 16-bit signed words (little-endian)
    uint8_t hamming;         // 8-bit unsigned SECDED Hamming code
} TelemetryPacket;

#ifdef __cplusplus
static_assert(sizeof(TelemetryPacket) == PACKET_BYTES, "TelemetryPacket must be exactly 10 bytes");
extern "C" {
#else
_Static_assert(sizeof(TelemetryPacket) == PACKET_BYTES, "TelemetryPacket must be exactly 10 bytes");
#endif

// Computes the 8-bit SECDED Hamming code for 9 bytes (72 bits) of input data
uint8_t computeHamming72(const uint8_t* data);

// Validates and corrects single-bit errors in a received 10-byte packet.
// Returns true if valid or single-bit error was corrected; false if multi-bit error detected.
bool decodeAndCorrect(TelemetryPacket* pkt);

#ifdef __cplusplus
}
#endif

#endif // HAMMINGCODE_H
