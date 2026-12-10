#include "HammingCode.h"

/* ---- bit helpers (little-endian within each byte) ---- */
static inline uint8_t get_bit(const uint8_t* b, int i) {
    return (b[i >> 3] >> (i & 7)) & 1u;
}

static inline void flip_bit(uint8_t* b, int i) {
    b[i >> 3] ^= (uint8_t)(1u << (i & 7));
}

/* ---- compute 8-bit SECDED Hamming code for 72 data bits (9 bytes) ---- */
uint8_t computeHamming72(const uint8_t* data) {
    uint8_t parity = 0;
    uint8_t overall = 0;

    // 1. Map the 72 data bits onto 1-indexed non-power-of-two positions (1..79)
    int d = 0;
    for (int pos = 1; pos <= HAMMING_BITS; pos++) {
        if ((pos & (pos - 1)) == 0) continue; // Skip power-of-two parity slots

        uint8_t bit = get_bit(data, d);
        if (bit) {
            overall ^= 1u;
            for (int p = 0; p < 7; p++) {
                if (pos & (1 << p)) {
                    parity ^= (1u << p);
                }
            }
        }
        d++;
    }

    // 2. Include the 7 Hamming parity bits in the overall parity calculation (bit 7)
    for (int p = 0; p < 7; p++) {
        if (parity & (1u << p)) {
            overall ^= 1u;
        }
    }

    return (uint8_t)(parity | (overall << 7));
}

/* ---- verify & correct single-bit errors on the ESP32 ---- */
bool decodeAndCorrect(TelemetryPacket* pkt) {
    uint8_t* raw_data = (uint8_t*)pkt; // First 9 bytes are msClock + telemetry
    uint8_t expected = computeHamming72(raw_data);
    uint8_t diff = expected ^ pkt->hamming;

    // Case 1: Zero difference -> packet is completely intact
    if (diff == 0) {
        return true;
    }

    uint8_t sec_syndrome = diff & 0x7F;
    uint8_t overall_err  = (diff >> 7) & 1u;

    // Case 2: Only bit 7 (the overall parity bit) flipped
    if (sec_syndrome == 0 && overall_err == 1) {
        pkt->hamming ^= 0x80;
        return true;
    }

    // Recompute actual overall parity across all 80 received bits
    // Note: If a single data or SEC parity bit flipped, expected's bit 7 also flipped,
    // which cancels out in diff's bit 7 (making overall_err == 0 for 1-bit errors!).
    if (overall_err != 0) {
        // An even number of bits (e.g., 2-bit error) flipped -> uncorrectable!
        return false;
    }

    // Case 3: Single-bit flip in one of the 7 SEC parity bits (power of two)
    if ((sec_syndrome & (sec_syndrome - 1)) == 0) {
        pkt->hamming ^= sec_syndrome;
        return true;
    }

    // Case 4: Syndrome points outside the 79-bit codeword -> multi-bit corruption
    if (sec_syndrome > HAMMING_BITS) {
        return false;
    }

    // Case 5: Single-bit flip in one of the 72 data bits -> locate and flip it back
    int data_bit_index = 0;
    for (int pos = 1; pos < sec_syndrome; pos++) {
        if ((pos & (pos - 1)) != 0) {
            data_bit_index++;
        }
    }

    if (data_bit_index < DATA_BITS) {
        flip_bit(raw_data, data_bit_index);
        pkt->hamming = computeHamming72(raw_data);
        return true;
    }

    return false;
}

