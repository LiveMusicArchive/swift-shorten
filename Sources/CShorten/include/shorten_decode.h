/*
 * Standalone Shorten (.shn) decoder.
 *
 * Ported from FFmpeg's libavcodec/shorten.c (Copyright (c) 2005 Jeff Muizelaar),
 * which is licensed under the GNU Lesser General Public License version 2.1 or
 * later. This port therefore carries the same LGPL-2.1-or-later license.
 *
 * The FFmpeg decoder is driven by AVPackets and emits planar AVFrames; this
 * port instead decodes a complete in-memory .shn buffer to interleaved
 * little-endian PCM, which is all the app needs (a whole track is downloaded
 * before playback).
 */

#ifndef SHORTEN_DECODE_H
#define SHORTEN_DECODE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  int sample_rate;
  int channels;
  int bits_per_sample; /* 8 or 16 */
} ShortenStreamInfo;

/* Status codes returned by the decode functions. */
#define SHORTEN_OK 0
#define SHORTEN_ERR_INVALID_DATA (-1)
#define SHORTEN_ERR_UNSUPPORTED (-2)
#define SHORTEN_ERR_NOMEM (-3)
#define SHORTEN_ERR_ABORTED (-4)

/*
 * Called once, after the header is parsed and before any samples, with the
 * decoded stream format. Return nonzero to abort the decode.
 */
typedef int (*ShortenInfoCallback)(void *ctx, const ShortenStreamInfo *info);

/*
 * Called for each decoded block with interleaved little-endian PCM bytes
 * (8-bit unsigned or 16-bit signed per the info's bits_per_sample). Return
 * nonzero to abort the decode.
 */
typedef int (*ShortenBlockCallback)(void *ctx, const uint8_t *pcm_le, size_t nbytes);

/*
 * Streaming decode: parse `data` (`size` bytes) and deliver PCM through the
 * callbacks without buffering the whole output. Either callback may be NULL.
 * Returns SHORTEN_OK on success, SHORTEN_ERR_ABORTED if a callback aborted, or
 * another negative SHORTEN_ERR_* on a malformed/unsupported stream.
 */
int shorten_decode_stream(const uint8_t *data, size_t size,
                          ShortenInfoCallback on_info, ShortenBlockCallback on_block,
                          void *ctx);

/*
 * Convenience whole-buffer decode. On success sets *out_pcm to a malloc'd
 * buffer of interleaved little-endian PCM, *out_size to its length, fills
 * *info, and returns SHORTEN_OK. The caller owns *out_pcm and must free() it.
 * On failure returns a negative SHORTEN_ERR_* code and leaves *out_pcm NULL.
 */
int shorten_decode_buffer(const uint8_t *data, size_t size, uint8_t **out_pcm,
                          size_t *out_size, ShortenStreamInfo *info);

#ifdef __cplusplus
}
#endif

#endif /* SHORTEN_DECODE_H */
