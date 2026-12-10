from enum import Enum
import struct

DATA_BITS = 72
HAMMING_BITS = 79   # 72 data bits + 7 SEC parity bits
CODE_BITS = 80      # 79 bits + 1 overall parity bit (10 bytes total)
DATA_BYTES = 9      # 3 bytes (msClock) + 6 bytes (3x int16_t)
CODE_BYTES = 10     # 9 data bytes + 1 byte SECDED Hamming code


class Checksum(Enum):
    NO_ERR = 0
    BIT_ERR = 1
    CORRUPT = 2


def _get_bit(buf, i):
    return (buf[i >> 3] >> (i & 7)) & 1


def _flip_bit(buf, i):
    buf[i >> 3] ^= 1 << (i & 7)


def _log2(x):
    return x.bit_length() - 1


def calculate_error_syndrome(code):
    """Evaluate a 10-byte SECDED packet.

    Returns (status: Checksum, sec_syndrome: int):
      - (Checksum.NO_ERR, 0): packet is clean
      - (Checksum.BIT_ERR, pos): single-bit error at 1-based logical pos (1..79) or 80 (overall parity bit)
      - (Checksum.CORRUPT, syndrome): uncorrectable multi-bit error
    """
    sec_syndrome = 0
    overall = 0

    # 1. Compute 7-bit SEC syndrome and overall parity across the 72 data bits
    d = 0
    for pos in range(1, HAMMING_BITS + 1):
        if (pos & (pos - 1)) == 0:
            continue  # power-of-two = parity slot
        bit = _get_bit(code, d)
        if bit:
            overall ^= 1
            for p in range(7):
                if pos & (1 << p):
                    sec_syndrome |= (1 << p)
        d += 1

    # 2. XOR in the received 7 SEC parity bits (bits 0..6 of byte 9)
    rx_parity = code[DATA_BYTES]
    for p in range(7):
        rx_pbit = (rx_parity >> p) & 1
        if rx_pbit:
            sec_syndrome ^= (1 << p)
            overall ^= 1

    # 3. XOR in the received overall parity bit (bit 7 of byte 9)
    rx_overall = (rx_parity >> 7) & 1
    overall ^= rx_overall

    if sec_syndrome == 0 and overall == 0:
        return Checksum.NO_ERR, 0

    # If overall parity is 1, an odd number of bits (1 bit) flipped -> correctable!
    if overall == 1:
        if sec_syndrome == 0:
            return Checksum.BIT_ERR, CODE_BITS  # bit 7 of byte 9 flipped
        if sec_syndrome <= HAMMING_BITS:
            return Checksum.BIT_ERR, sec_syndrome
        return Checksum.CORRUPT, sec_syndrome

    # overall == 0 with non-zero sec_syndrome -> even number of bits (e.g., 2-bit) flipped
    return Checksum.CORRUPT, sec_syndrome


def decode(code):
    """Verify and correct a 10-byte packet.

    Returns (status: Checksum, payload: bytes) where payload is the 9 corrected data bytes.
    Input buffer is not modified.
    """
    status, syndrome = calculate_error_syndrome(code)
    out = bytearray(code[:DATA_BYTES])

    # Correct only if a single data bit flipped (1..79 and not a power of two)
    if status == Checksum.BIT_ERR and 1 <= syndrome <= HAMMING_BITS and (syndrome & (syndrome - 1)) != 0:
        phys = syndrome - 2 - _log2(syndrome)  # logical 1-based -> physical 0-based data bit
        _flip_bit(out, phys)

    return status, bytes(out)


def unpack_packet(code):
    """Decode and unpack a 10-byte packet into structured values.

    Returns (status: Checksum, ms_clock: int, telemetry: tuple[int, int, int]).
    """
    status, payload = decode(code)
    ms_clock = payload[0] | (payload[1] << 8) | (payload[2] << 16)
    telemetry = struct.unpack("<3h", payload[3:9])  # 3x little-endian int16_t
    return status, ms_clock, telemetry
