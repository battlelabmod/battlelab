// A small inflate (raw deflate) and CRC-32, with no outside library: the setup unpacks its payload with it (installer.c
// UnzipTo), the launcher the zips Import takes (zipread.h). Both build the same code, so the launcher check's damaged
// zips test the setup's inflate too.
#pragma once
#include <windows.h>
#include <string.h>

typedef struct {
	const unsigned char* in;
	size_t inLen, inPos;
	unsigned bitBuf;
	int bitCnt;
	unsigned char* out;
	size_t outLen, outPos;
	int err;
} inf_t;
typedef struct { short count[16], symbol[288]; } huff_t;

static int Bits(inf_t* s, int need)
{
	unsigned v = s->bitBuf;
	while (s->bitCnt < need) {
		if (s->inPos >= s->inLen) { s->err = 1; return 0; }
		v |= (unsigned)s->in[s->inPos++] << s->bitCnt;
		s->bitCnt += 8;
	}
	s->bitBuf = v >> need;
	s->bitCnt -= need;
	return (int)(v & ((1u << need) - 1));
}

static int Decode(inf_t* s, const huff_t* h)
{
	int code = 0, first = 0, index = 0;
	for (int len = 1; len <= 15; len++) {
		code |= Bits(s, 1);
		if (s->err) return -1;
		int count = h->count[len];
		if (code - count < first) return h->symbol[index + (code - first)];
		index += count;
		first += count;
		first <<= 1;
		code <<= 1;
	}
	return -1;
}

// Canonical Huffman table from code lengths. 0 = complete, > 0 = incomplete, < 0 = over-subscribed.
static int Construct(huff_t* h, const short* length, int n)
{
	short offs[16];
	int left = 1;
	for (int len = 0; len <= 15; len++) h->count[len] = 0;
	for (int sym = 0; sym < n; sym++) h->count[length[sym]]++;
	if (h->count[0] == n) return 0;
	for (int len = 1; len <= 15; len++) {
		left <<= 1;
		left -= h->count[len];
		if (left < 0) return left;
	}
	offs[1] = 0;
	for (int len = 1; len < 15; len++) offs[len + 1] = offs[len] + h->count[len];
	for (int sym = 0; sym < n; sym++)
		if (length[sym]) h->symbol[offs[length[sym]]++] = (short)sym;
	return left;
}

static BOOL Codes(inf_t* s, const huff_t* lencode, const huff_t* distcode)
{
	static const short lens[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
	static const short lext[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
	static const short dists[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
	static const short dext[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };
	for (;;) {
		int sym = Decode(s, lencode);
		if (sym < 0) return FALSE;
		if (sym < 256) {
			if (s->outPos >= s->outLen) return FALSE;
			s->out[s->outPos++] = (unsigned char)sym;
		}
		else if (sym == 256) return TRUE;
		else {
			sym -= 257;
			if (sym >= 29) return FALSE;
			size_t len = (size_t)lens[sym] + Bits(s, lext[sym]);
			sym = Decode(s, distcode);
			if (sym < 0 || sym >= 30) return FALSE;
			size_t dist = (size_t)dists[sym] + Bits(s, dext[sym]);
			if (s->err || dist > s->outPos || len > s->outLen - s->outPos) return FALSE;
			while (len--) { s->out[s->outPos] = s->out[s->outPos - dist]; s->outPos++; }
		}
	}
}

// Raw deflate: exactly outLen bytes must come out.
static BOOL Inflate(const unsigned char* in, size_t inLen, unsigned char* out, size_t outLen)
{
	static const short order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
	inf_t s = { in, inLen, 0, 0, 0, out, outLen, 0, 0 };
	huff_t lencode, distcode;
	short lengths[320];
	int last;
	do {
		last = Bits(&s, 1);
		int type = Bits(&s, 2);
		if (s.err) return FALSE;
		if (type == 0) {
			s.bitBuf = 0;
			s.bitCnt = 0;
			if (s.inLen - s.inPos < 4) return FALSE;
			unsigned len = s.in[s.inPos] | (s.in[s.inPos + 1] << 8), nlen = s.in[s.inPos + 2] | (s.in[s.inPos + 3] << 8);
			s.inPos += 4;
			if (len != (~nlen & 0xFFFF) || len > s.inLen - s.inPos || len > s.outLen - s.outPos) return FALSE;
			memcpy(s.out + s.outPos, s.in + s.inPos, len);
			s.inPos += len;
			s.outPos += len;
		}
		else if (type == 1) {
			int i = 0;
			for (; i < 144; i++) lengths[i] = 8;
			for (; i < 256; i++) lengths[i] = 9;
			for (; i < 280; i++) lengths[i] = 7;
			for (; i < 288; i++) lengths[i] = 8;
			Construct(&lencode, lengths, 288);
			for (i = 0; i < 30; i++) lengths[i] = 5;
			Construct(&distcode, lengths, 30);
			if (!Codes(&s, &lencode, &distcode)) return FALSE;
		}
		else if (type == 2) {
			int nlen = Bits(&s, 5) + 257, ndist = Bits(&s, 5) + 1, ncode = Bits(&s, 4) + 4, index = 0;
			if (s.err || nlen > 286 || ndist > 30) return FALSE;
			for (; index < ncode; index++) lengths[order[index]] = (short)Bits(&s, 3);
			for (; index < 19; index++) lengths[order[index]] = 0;
			if (s.err || Construct(&lencode, lengths, 19) != 0) return FALSE;
			index = 0;
			while (index < nlen + ndist) {
				int sym = Decode(&s, &lencode);
				if (sym < 0) return FALSE;
				if (sym < 16) lengths[index++] = (short)sym;
				else {
					short len = 0;
					int rep;
					if (sym == 16) {
						if (index == 0) return FALSE;
						len = lengths[index - 1];
						rep = 3 + Bits(&s, 2);
					}
					else if (sym == 17) rep = 3 + Bits(&s, 3);
					else rep = 11 + Bits(&s, 7);
					if (s.err || index + rep > nlen + ndist) return FALSE;
					while (rep--) lengths[index++] = len;
				}
			}
			if (lengths[256] == 0) return FALSE;
			int e = Construct(&lencode, lengths, nlen);
			if (e < 0 || (e > 0 && nlen - lencode.count[0] != 1)) return FALSE;
			e = Construct(&distcode, lengths + nlen, ndist);
			if (e < 0 || (e > 0 && ndist - distcode.count[0] != 1)) return FALSE;
			if (!Codes(&s, &lencode, &distcode)) return FALSE;
		}
		else return FALSE;
	} while (!last);
	return s.outPos == s.outLen;
}

static unsigned Crc32(const unsigned char* p, size_t n)
{
	static unsigned table[256];
	if (!table[1])
		for (unsigned i = 0; i < 256; i++) {
			unsigned c = i;
			for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
			table[i] = c;
		}
	unsigned c = 0xFFFFFFFFu;
	while (n--) c = table[(c ^ *p++) & 0xFF] ^ (c >> 8);
	return ~c;
}

static unsigned Le16(const unsigned char* p) { return p[0] | (p[1] << 8); }
static unsigned Le32(const unsigned char* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((unsigned)p[3] << 24); }
