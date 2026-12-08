/* 8-bit bytes over a 7-bit channel, and their CRC (pkt7.h). */
#include "pkt7.h"

uint16_t pkt7_crc16(uint16_t crc, const uint8_t *p, size_t n)
{
	while (n--) {
		crc ^= (uint16_t)((uint16_t)*p++ << 8);
		for (unsigned b = 0; b < 8u; b++)
			crc = (uint16_t)(crc & 0x8000u ? ((unsigned)crc << 1) ^ 0x1021u : (unsigned)crc << 1);
	}
	return crc;
}

size_t pkt7_pack(const uint8_t *in, size_t n, uint8_t *out)
{
	size_t o = 0;

	for (size_t i = 0; i < n; i += 7u) {
		size_t g = n - i < 7u ? n - i : 7u;
		uint8_t msb = 0;

		for (size_t k = 0; k < g; k++)
			msb |= (uint8_t)((in[i + k] >> 7) << k);
		out[o++] = msb;
		for (size_t k = 0; k < g; k++)
			out[o++] = in[i + k] & 0x7Fu;
	}
	return o;
}

bool pkt7_rx_sym(pkt7_rx_t *u, uint8_t sym, uint8_t *byte)
{
	if (u->k == 0) {
		u->msb = sym;
		u->k = 1;
		return false;
	}
	*byte = (uint8_t)(sym | (((u->msb >> (u->k - 1u)) & 1u) << 7));
	u->k = u->k == 7u ? 0u : (uint8_t)(u->k + 1u);
	return true;
}
