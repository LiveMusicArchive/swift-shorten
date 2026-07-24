/*
 * Standalone Shorten (.shn) decoder.
 *
 * Ported from FFmpeg's libavcodec/shorten.c (Copyright (c) 2005 Jeff Muizelaar).
 * FFmpeg is free software licensed under the GNU Lesser General Public License
 * version 2.1 or later; this port carries the same license. See shorten_decode.h.
 *
 * The decoding algorithm (Rice/Golomb residuals, fixed and quantized-LPC
 * prediction, per-block means, bit-shift handling, WAVE/AIFF verbatim header
 * parsing) mirrors the FFmpeg decoder. The differences are structural: this
 * port owns a self-contained MSB-first bit reader instead of GetBitContext,
 * decodes one contiguous buffer instead of appended AVPackets, and writes
 * interleaved little-endian PCM instead of planar AVFrames.
 */

#include "shorten_decode.h"

#include <stdlib.h>
#include <string.h>

#define MAX_CHANNELS 8
#define MAX_BLOCKSIZE 65535

#define ULONGSIZE 2
#define WAVE_FORMAT_PCM 0x0001
#define DEFAULT_BLOCK_SIZE 256

#define TYPESIZE 4
#define CHANSIZE 0
#define LPCQSIZE 2
#define ENERGYSIZE 3
#define BITSHIFTSIZE 2

#define TYPE_U8    2
#define TYPE_S16HL 3
#define TYPE_S16LH 5

#define NWRAP 3
#define NSKIPSIZE 1

#define LPCQUANT 5
#define V2LPCQOFFSET (1 << LPCQUANT)

#define FNSIZE 2
#define FN_QUIT      4
#define FN_BLOCKSIZE 5
#define FN_BITSHIFT  6
#define FN_QLPC      7
#define FN_ZERO      8
#define FN_VERBATIM  9

static const uint8_t is_audio_command[10] = { 1, 1, 1, 1, 0, 0, 0, 1, 1, 0 };

#define VERBATIM_CKSIZE_SIZE 5
#define VERBATIM_BYTE_SIZE 8
#define CANONICAL_HEADER_SIZE 44
#define OUT_BUFFER_SIZE 16384

/* ---- helpers mirroring the libavutil macros shorten.c relies on ---- */

static inline int shn_max(int a, int b) { return a > b ? a : b; }

static inline int32_t clip_int16(int a) {
  if (a < -32768) return -32768;
  if (a > 32767) return 32767;
  return a;
}

static inline uint8_t clip_uint8(int a) {
  if (a < 0) return 0;
  if (a > 255) return 255;
  return (uint8_t)a;
}

/* floor(log2(x)) for x > 0 */
static inline int shn_log2(unsigned x) {
  int n = 0;
  while (x > 1) { x >>= 1; n++; }
  return n;
}

/* ---- MSB-first bit reader over a contiguous buffer ---- */

typedef struct {
  const uint8_t *buf;
  int64_t size_bits;
  int64_t pos; /* absolute bit index from the start of buf */
} BitReader;

static void br_init(BitReader *br, const uint8_t *buf, size_t size_bytes) {
  br->buf = buf;
  br->size_bits = (int64_t)size_bytes * 8;
  br->pos = 0;
}

static inline int64_t br_bits_left(const BitReader *br) {
  return br->size_bits - br->pos;
}

static inline unsigned get_bits1(BitReader *br) {
  int64_t p = br->pos;
  br->pos = p + 1;
  if (p >= br->size_bits) return 0; /* overread reads as zero */
  return (br->buf[p >> 3] >> (7 - (int)(p & 7))) & 1u;
}

static inline void skip_bits(BitReader *br, int n) { br->pos += n; }

/* Read n (0..32) bits MSB-first. */
static inline uint32_t get_bits_long(BitReader *br, int n) {
  uint32_t v = 0;
  for (int i = 0; i < n; i++) v = (v << 1) | get_bits1(br);
  return v;
}

/* ---- Rice/Golomb readers (shorten flavour) ---- */

/*
 * Unsigned Rice code: count leading zero bits up to the terminating 1, then
 * read k low bits. Equivalent to FFmpeg's get_ur_golomb_shorten (jpegls reader
 * with limit=INT_MAX, esc_len=0). The unary terminator bit is consumed.
 */
static inline unsigned get_ur(BitReader *br, int k) {
  unsigned i = 0;
  for (;;) {
    unsigned b = get_bits1(br);
    if (b != 0) break;                /* hit the terminating one */
    if (br_bits_left(br) <= 0) break; /* ran out of bits after a zero */
    i++;
  }
  unsigned buf = (k > 0) ? get_bits_long(br, k) : 0;
  return buf + (i << k);
}

/* Signed Rice code (zig-zag over the k+1 unsigned code). */
static inline int get_sr(BitReader *br, int k) {
  unsigned uvar = get_ur(br, k + 1);
  return (int)((uvar >> 1) ^ -(uvar & 1u));
}

/* ---- byte reader for the embedded WAVE/AIFF header ---- */

typedef struct {
  const uint8_t *buf;
  int size;
  int pos;
} ByteReader;

static void byr_init(ByteReader *g, const uint8_t *buf, int size) {
  g->buf = buf; g->size = size; g->pos = 0;
}
static int byr_left(const ByteReader *g) { return g->size - g->pos; }
static void byr_skip(ByteReader *g, int n) { g->pos += n; }
static uint32_t byr_le32(ByteReader *g) {
  uint32_t v = 0;
  if (g->pos >= 0 && g->pos + 4 <= g->size) {
    const uint8_t *p = g->buf + g->pos;
    v = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
  }
  g->pos += 4;
  return v;
}
static uint32_t byr_be32(ByteReader *g) {
  uint32_t v = 0;
  if (g->pos >= 0 && g->pos + 4 <= g->size) {
    const uint8_t *p = g->buf + g->pos;
    v = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
  }
  g->pos += 4;
  return v;
}
static uint16_t byr_le16(ByteReader *g) {
  uint16_t v = 0;
  if (g->pos >= 0 && g->pos + 2 <= g->size) {
    const uint8_t *p = g->buf + g->pos;
    v = (uint16_t)(p[0] | (p[1] << 8));
  }
  g->pos += 2;
  return v;
}
static uint16_t byr_be16(ByteReader *g) {
  uint16_t v = 0;
  if (g->pos >= 0 && g->pos + 2 <= g->size) {
    const uint8_t *p = g->buf + g->pos;
    v = (uint16_t)((p[0] << 8) | p[1]);
  }
  g->pos += 2;
  return v;
}
static uint64_t byr_be64(ByteReader *g) {
  uint64_t v = 0;
  for (int i = 0; i < 8; i++) v = (v << 8) | (g->pos + i < g->size ? g->buf[g->pos + i] : 0);
  g->pos += 8;
  return v;
}

#define MKTAG_LE(a, b, c, d) \
  ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))

/* ---- decoder state ---- */

typedef struct {
  BitReader gb;

  unsigned channels;
  int32_t *decoded[MAX_CHANNELS];
  int32_t *decoded_base[MAX_CHANNELS];
  int32_t *offset[MAX_CHANNELS];
  int *coeffs;

  int version;
  int cur_chan;
  int bitshift;
  int nmean;
  int internal_ftype;
  int nwrap;
  int blocksize;
  int32_t lpcqoffset;
  int got_quit_command;
  int swap;

  int header_size;
  uint8_t header[OUT_BUFFER_SIZE];

  int sample_rate;
  int bits_per_coded_sample;

  /* output sink */
  ShortenBlockCallback on_block;
  void *cb_ctx;
  uint8_t *block_buf;
  size_t block_cap;

  int error;
} ShortenDecoder;

/* get_uint: unsigned value with an optional golomb-coded bit count (version>0). */
static unsigned get_uint(ShortenDecoder *s, int k) {
  if (s->version != 0) {
    unsigned kk = get_ur(&s->gb, ULONGSIZE);
    if (kk > 31u) { s->error = SHORTEN_ERR_INVALID_DATA; return 0; }
    k = (int)kk;
  }
  return get_ur(&s->gb, k);
}

static int allocate_buffers(ShortenDecoder *s) {
  int nblock = shn_max(1, s->nmean);
  for (unsigned chan = 0; chan < s->channels; chan++) {
    int32_t *off = (int32_t *)realloc(s->offset[chan], sizeof(int32_t) * (size_t)nblock);
    if (!off) return SHORTEN_ERR_NOMEM;
    s->offset[chan] = off;

    size_t base_n = (size_t)s->blocksize + (size_t)s->nwrap;
    int32_t *base = (int32_t *)realloc(s->decoded_base[chan], sizeof(int32_t) * base_n);
    if (!base) return SHORTEN_ERR_NOMEM;
    s->decoded_base[chan] = base;
    for (int i = 0; i < s->nwrap; i++) s->decoded_base[chan][i] = 0;
    s->decoded[chan] = s->decoded_base[chan] + s->nwrap;
  }

  int *co = (int *)realloc(s->coeffs, sizeof(int) * (size_t)s->nwrap);
  if (!co) return SHORTEN_ERR_NOMEM;
  s->coeffs = co;
  return SHORTEN_OK;
}

static void fix_bitshift(ShortenDecoder *s, int32_t *buffer) {
  if (s->bitshift == 32) {
    for (int i = 0; i < s->blocksize; i++) buffer[i] = 0;
  } else if (s->bitshift != 0) {
    for (int i = 0; i < s->blocksize; i++) buffer[i] *= 1U << s->bitshift;
  }
}

static int init_offset(ShortenDecoder *s) {
  int32_t mean = 0;
  int nblock = shn_max(1, s->nmean);
  switch (s->internal_ftype) {
  case TYPE_U8:
    mean = 0x80;
    break;
  case TYPE_S16HL:
  case TYPE_S16LH:
    break;
  default:
    return SHORTEN_ERR_UNSUPPORTED;
  }
  for (unsigned chan = 0; chan < s->channels; chan++)
    for (int i = 0; i < nblock; i++) s->offset[chan][i] = mean;
  return SHORTEN_OK;
}

static int decode_aiff_header(ShortenDecoder *s, const uint8_t *header, int header_size) {
  ByteReader gb;
  byr_init(&gb, header, header_size);

  if (byr_le32(&gb) != MKTAG_LE('F', 'O', 'R', 'M')) return SHORTEN_ERR_INVALID_DATA;
  byr_skip(&gb, 4); /* chunk size */

  uint32_t tag = byr_le32(&gb);
  if (tag != MKTAG_LE('A', 'I', 'F', 'F') && tag != MKTAG_LE('A', 'I', 'F', 'C'))
    return SHORTEN_ERR_INVALID_DATA;

  while (byr_le32(&gb) != MKTAG_LE('C', 'O', 'M', 'M')) {
    int len = (int)byr_be32(&gb);
    if (len < 0 || byr_left(&gb) < 18 + len + (len & 1)) return SHORTEN_ERR_INVALID_DATA;
    byr_skip(&gb, len + (len & 1));
  }
  int len = (int)byr_be32(&gb);
  if (len < 18) return SHORTEN_ERR_INVALID_DATA;

  byr_skip(&gb, 6);
  int bps = byr_be16(&gb);
  s->bits_per_coded_sample = bps;
  s->swap = (tag == MKTAG_LE('A', 'I', 'F', 'C'));
  if (bps != 16 && bps != 8) return SHORTEN_ERR_UNSUPPORTED;

  int exp = byr_be16(&gb) - 16383 - 63;
  uint64_t val = byr_be64(&gb);
  if (exp < -63 || exp > 63) return SHORTEN_ERR_INVALID_DATA;
  if (exp >= 0)
    s->sample_rate = (int)(val << exp);
  else
    s->sample_rate = (int)((val + (1ULL << (-exp - 1))) >> -exp);
  return SHORTEN_OK;
}

static int decode_wave_header(ShortenDecoder *s, const uint8_t *header, int header_size) {
  ByteReader gb;
  byr_init(&gb, header, header_size);

  if (byr_le32(&gb) != MKTAG_LE('R', 'I', 'F', 'F')) return SHORTEN_ERR_INVALID_DATA;
  byr_skip(&gb, 4); /* chunk size */
  if (byr_le32(&gb) != MKTAG_LE('W', 'A', 'V', 'E')) return SHORTEN_ERR_INVALID_DATA;

  while (byr_le32(&gb) != MKTAG_LE('f', 'm', 't', ' ')) {
    int len = (int)byr_le32(&gb);
    byr_skip(&gb, len);
    if (len < 0 || byr_left(&gb) < 16) return SHORTEN_ERR_INVALID_DATA;
  }
  int len = (int)byr_le32(&gb);
  if (len < 16) return SHORTEN_ERR_INVALID_DATA;

  uint16_t wave_format = byr_le16(&gb);
  if (wave_format != WAVE_FORMAT_PCM) return SHORTEN_ERR_UNSUPPORTED;

  byr_skip(&gb, 2); /* channels (already known) */
  s->sample_rate = (int)byr_le32(&gb);
  byr_skip(&gb, 4); /* byte rate */
  byr_skip(&gb, 2); /* block align */
  int bps = byr_le16(&gb);
  s->bits_per_coded_sample = bps;
  if (bps != 16 && bps != 8) return SHORTEN_ERR_UNSUPPORTED;
  return SHORTEN_OK;
}

static const int fixed_coeffs[][3] = {
  { 0, 0, 0 },
  { 1, 0, 0 },
  { 2, -1, 0 },
  { 3, -3, 1 },
};

static int decode_subframe_lpc(ShortenDecoder *s, int command, int channel,
                               int residual_size, int32_t coffset) {
  int pred_order, qshift;
  const int *coeffs;

  if (command == FN_QLPC) {
    pred_order = (int)get_ur(&s->gb, LPCQSIZE);
    if ((unsigned)pred_order > (unsigned)s->nwrap) return SHORTEN_ERR_INVALID_DATA;
    for (int i = 0; i < pred_order; i++) s->coeffs[i] = get_sr(&s->gb, LPCQUANT);
    coeffs = s->coeffs;
    qshift = LPCQUANT;
  } else {
    pred_order = command;
    if ((size_t)pred_order >= sizeof(fixed_coeffs) / sizeof(fixed_coeffs[0]))
      return SHORTEN_ERR_INVALID_DATA;
    coeffs = fixed_coeffs[pred_order];
    qshift = 0;
  }

  if (command == FN_QLPC && coffset)
    for (int i = -pred_order; i < 0; i++)
      s->decoded[channel][i] -= (unsigned)coffset;

  int init_sum = pred_order ? (command == FN_QLPC ? s->lpcqoffset : 0) : coffset;
  for (int i = 0; i < s->blocksize; i++) {
    int sum = init_sum;
    for (int j = 0; j < pred_order; j++)
      sum += coeffs[j] * (unsigned)s->decoded[channel][i - j - 1];
    s->decoded[channel][i] = get_sr(&s->gb, residual_size) + (unsigned)(sum >> qshift);
  }

  if (command == FN_QLPC && coffset)
    for (int i = 0; i < s->blocksize; i++)
      s->decoded[channel][i] += (unsigned)coffset;

  return SHORTEN_OK;
}

static int read_header(ShortenDecoder *s) {
  int maxnlpc = 0;

  if (get_bits_long(&s->gb, 32) != MKTAG_LE('g', 'k', 'j', 'a')) /* "ajkg" big-endian */
    return SHORTEN_ERR_INVALID_DATA;

  s->lpcqoffset = 0;
  s->blocksize = DEFAULT_BLOCK_SIZE;
  s->nmean = -1;
  s->version = (int)get_bits_long(&s->gb, 8);
  s->internal_ftype = (int)get_uint(s, TYPESIZE);

  s->channels = get_uint(s, CHANSIZE);
  if (s->error) return s->error;
  if (!s->channels) return SHORTEN_ERR_INVALID_DATA;
  if (s->channels > MAX_CHANNELS) { s->channels = 0; return SHORTEN_ERR_INVALID_DATA; }

  if (s->version > 0) {
    unsigned blocksize = get_uint(s, shn_log2(DEFAULT_BLOCK_SIZE));
    if (s->error) return s->error;
    if (!blocksize || blocksize > MAX_BLOCKSIZE) return SHORTEN_ERR_INVALID_DATA;
    s->blocksize = (int)blocksize;

    maxnlpc = (int)get_uint(s, LPCQSIZE);
    if ((unsigned)maxnlpc > 1024u) return SHORTEN_ERR_INVALID_DATA;
    s->nmean = (int)get_uint(s, 0);
    if ((unsigned)s->nmean > 32768u) return SHORTEN_ERR_INVALID_DATA;

    int skip_bytes = (int)get_uint(s, NSKIPSIZE);
    if (s->error) return s->error;
    if ((unsigned)skip_bytes > (unsigned)(shn_max((int)br_bits_left(&s->gb), 0) / 8))
      return SHORTEN_ERR_INVALID_DATA;
    for (int i = 0; i < skip_bytes; i++) skip_bits(&s->gb, 8);
  }
  s->nwrap = shn_max(NWRAP, maxnlpc);

  if (s->version > 1) s->lpcqoffset = V2LPCQOFFSET;

  if (get_ur(&s->gb, FNSIZE) != FN_VERBATIM) return SHORTEN_ERR_INVALID_DATA;

  s->header_size = (int)get_ur(&s->gb, VERBATIM_CKSIZE_SIZE);
  if (s->header_size >= OUT_BUFFER_SIZE || s->header_size < CANONICAL_HEADER_SIZE)
    return SHORTEN_ERR_INVALID_DATA;

  for (int i = 0; i < s->header_size; i++)
    s->header[i] = (uint8_t)get_ur(&s->gb, VERBATIM_BYTE_SIZE);

  uint32_t htag = (uint32_t)s->header[0] | ((uint32_t)s->header[1] << 8) |
                  ((uint32_t)s->header[2] << 16) | ((uint32_t)s->header[3] << 24);
  int ret;
  if (htag == MKTAG_LE('R', 'I', 'F', 'F')) {
    if ((ret = decode_wave_header(s, s->header, s->header_size)) < 0) return ret;
  } else if (htag == MKTAG_LE('F', 'O', 'R', 'M')) {
    if ((ret = decode_aiff_header(s, s->header, s->header_size)) < 0) return ret;
  } else {
    return SHORTEN_ERR_UNSUPPORTED;
  }

  if ((ret = allocate_buffers(s)) < 0) return ret;
  if ((ret = init_offset(s)) < 0) return ret;

  s->cur_chan = 0;
  s->bitshift = 0;
  return SHORTEN_OK;
}

/* Emit one fully-decoded block (all channels) as interleaved little-endian PCM. */
static int output_block(ShortenDecoder *s) {
  int is16 = (s->internal_ftype != TYPE_U8);
  int bytes_per = is16 ? 2 : 1;
  size_t need = (size_t)s->blocksize * (size_t)s->channels * (size_t)bytes_per;

  if (need > s->block_cap) {
    uint8_t *p = (uint8_t *)realloc(s->block_buf, need);
    if (!p) return SHORTEN_ERR_NOMEM;
    s->block_buf = p;
    s->block_cap = need;
  }

  uint8_t *dst = s->block_buf;
  for (int i = 0; i < s->blocksize; i++) {
    for (unsigned chan = 0; chan < s->channels; chan++) {
      int32_t v = s->decoded[chan][i];
      if (is16) {
        uint16_t u = (uint16_t)(int16_t)clip_int16(v);
        if (s->swap) u = (uint16_t)((u >> 8) | (u << 8));
        *dst++ = (uint8_t)(u & 0xff);
        *dst++ = (uint8_t)(u >> 8);
      } else {
        *dst++ = clip_uint8(v);
      }
    }
  }

  if (s->on_block && s->on_block(s->cb_ctx, s->block_buf, need)) return SHORTEN_ERR_ABORTED;
  return SHORTEN_OK;
}

static int decode_loop(ShortenDecoder *s) {
  int ret;
  s->cur_chan = 0;

  while (!s->got_quit_command) {
    if (s->error) return s->error;
    if (br_bits_left(&s->gb) < 3 + FNSIZE) break;

    unsigned cmd = get_ur(&s->gb, FNSIZE);
    if (cmd > FN_VERBATIM) break; /* unknown function -> stop */

    if (!is_audio_command[cmd]) {
      switch (cmd) {
      case FN_VERBATIM: {
        int len = (int)get_ur(&s->gb, VERBATIM_CKSIZE_SIZE);
        if (len < 0 || len > br_bits_left(&s->gb)) return SHORTEN_ERR_INVALID_DATA;
        while (len--) get_ur(&s->gb, VERBATIM_BYTE_SIZE);
        break;
      }
      case FN_BITSHIFT: {
        unsigned bitshift = get_ur(&s->gb, BITSHIFTSIZE);
        if (bitshift > 32) return SHORTEN_ERR_INVALID_DATA;
        s->bitshift = (int)bitshift;
        break;
      }
      case FN_BLOCKSIZE: {
        unsigned blocksize = get_uint(s, shn_log2((unsigned)s->blocksize));
        if (s->error) return s->error;
        if (blocksize > (unsigned)s->blocksize) return SHORTEN_ERR_UNSUPPORTED;
        if (!blocksize || blocksize > MAX_BLOCKSIZE) return SHORTEN_ERR_INVALID_DATA;
        s->blocksize = (int)blocksize;
        break;
      }
      case FN_QUIT:
        s->got_quit_command = 1;
        break;
      }
      if (cmd == FN_QUIT) break;
    } else {
      int residual_size = 0;
      int channel = s->cur_chan;
      int32_t coffset;

      if (cmd != FN_ZERO) {
        residual_size = (int)get_ur(&s->gb, ENERGYSIZE);
        if (s->version == 0) residual_size--;
        if ((unsigned)residual_size > 30u) return SHORTEN_ERR_INVALID_DATA;
      }

      if (s->nmean == 0) {
        coffset = s->offset[channel][0];
      } else {
        int32_t sum = (s->version < 2) ? 0 : s->nmean / 2;
        for (int i = 0; i < s->nmean; i++) sum += (unsigned)s->offset[channel][i];
        coffset = sum / s->nmean;
        if (s->version >= 2)
          coffset = s->bitshift == 0 ? coffset : coffset >> (s->bitshift - 1) >> 1;
      }

      if (cmd == FN_ZERO) {
        for (int i = 0; i < s->blocksize; i++) s->decoded[channel][i] = 0;
      } else {
        if ((ret = decode_subframe_lpc(s, (int)cmd, channel, residual_size, coffset)) < 0)
          return ret;
      }

      if (s->nmean > 0) {
        int64_t sum = (s->version < 2) ? 0 : s->blocksize / 2;
        for (int i = 0; i < s->blocksize; i++) sum += s->decoded[channel][i];
        for (int i = 1; i < s->nmean; i++) s->offset[channel][i - 1] = s->offset[channel][i];
        if (s->version < 2)
          s->offset[channel][s->nmean - 1] = (int32_t)(sum / s->blocksize);
        else
          s->offset[channel][s->nmean - 1] =
            s->bitshift == 32 ? 0 : (int32_t)((sum / s->blocksize) * (1LL << s->bitshift));
      }

      for (int i = -s->nwrap; i < 0; i++)
        s->decoded[channel][i] = s->decoded[channel][i + s->blocksize];

      fix_bitshift(s, s->decoded[channel]);

      s->cur_chan++;
      if (s->cur_chan == (int)s->channels) {
        if ((ret = output_block(s)) < 0) return ret;
        s->cur_chan = 0;
      }
    }
  }
  return SHORTEN_OK;
}

static void decoder_free(ShortenDecoder *s) {
  for (int i = 0; i < MAX_CHANNELS; i++) {
    free(s->decoded_base[i]);
    free(s->offset[i]);
  }
  free(s->coeffs);
  free(s->block_buf);
}

int shorten_decode_stream(const uint8_t *data, size_t size,
                          ShortenInfoCallback on_info, ShortenBlockCallback on_block,
                          void *ctx) {
  if (!data || size < 4) return SHORTEN_ERR_INVALID_DATA;

  ShortenDecoder *s = (ShortenDecoder *)calloc(1, sizeof(ShortenDecoder));
  if (!s) return SHORTEN_ERR_NOMEM;
  br_init(&s->gb, data, size);
  s->on_block = on_block;
  s->cb_ctx = ctx;

  int ret = read_header(s);
  if (ret == SHORTEN_OK && on_info) {
    ShortenStreamInfo info = {
      .sample_rate = s->sample_rate,
      .channels = (int)s->channels,
      .bits_per_sample = (s->internal_ftype == TYPE_U8) ? 8 : 16,
    };
    if (on_info(ctx, &info)) ret = SHORTEN_ERR_ABORTED;
  }
  if (ret == SHORTEN_OK) ret = decode_loop(s);

  decoder_free(s);
  free(s);
  return ret;
}

/* ---- whole-buffer convenience wrapper ---- */

typedef struct {
  uint8_t *buf;
  size_t len;
  size_t cap;
  int oom;
} GrowBuffer;

static int grow_block_cb(void *ctx, const uint8_t *pcm, size_t n) {
  GrowBuffer *g = (GrowBuffer *)ctx;
  if (g->len + n > g->cap) {
    size_t cap = g->cap ? g->cap : (size_t)1 << 20;
    while (cap < g->len + n) cap <<= 1;
    uint8_t *p = (uint8_t *)realloc(g->buf, cap);
    if (!p) { g->oom = 1; return 1; }
    g->buf = p;
    g->cap = cap;
  }
  memcpy(g->buf + g->len, pcm, n);
  g->len += n;
  return 0;
}

typedef struct {
  ShortenStreamInfo info;
  GrowBuffer gb;
} BufferCtx;

static int buffer_info_cb(void *ctx, const ShortenStreamInfo *info) {
  ((BufferCtx *)ctx)->info = *info;
  return 0;
}
static int buffer_block_cb(void *ctx, const uint8_t *pcm, size_t n) {
  return grow_block_cb(&((BufferCtx *)ctx)->gb, pcm, n);
}

int shorten_decode_buffer(const uint8_t *data, size_t size, uint8_t **out_pcm,
                          size_t *out_size, ShortenStreamInfo *info) {
  if (out_pcm) *out_pcm = NULL;
  if (out_size) *out_size = 0;
  if (!out_pcm || !out_size) return SHORTEN_ERR_INVALID_DATA;

  BufferCtx bc = {0};
  int ret = shorten_decode_stream(data, size, buffer_info_cb, buffer_block_cb, &bc);
  if (bc.gb.oom) { free(bc.gb.buf); return SHORTEN_ERR_NOMEM; }
  if (ret != SHORTEN_OK) { free(bc.gb.buf); return ret; }

  *out_pcm = bc.gb.buf;
  *out_size = bc.gb.len;
  if (info) *info = bc.info;
  return SHORTEN_OK;
}
