# swift-shorten

A Swift package that decodes [Shorten](https://en.wikipedia.org/wiki/Shorten_(file_format))
(`.shn`) audio to PCM WAV.

Shorten is a lossless audio codec from the mid-90s. It's long obsolete, but a
big slice of the live-taping world is still stored as `.shn` and was never
re-derived to anything else — the Internet Archive's
[Live Music Archive](https://archive.org/details/etree) especially. AVFoundation
can't decode it and there was no maintained Swift decoder, so those recordings
were effectively unplayable on Apple platforms.

This package fixes that. It was built for the
[Live Music Archive iOS app](https://livemusicarchive.app), where it makes a
long tail of otherwise-hidden shows playable.

## Install

```swift
.package(url: "https://github.com/LiveMusicArchive/swift-shorten", from: "1.0.0")
```

## Use

```swift
import ShortenDecoder

let format = try ShortenDecoder().decodeToWAV(
  sourceURL: shnURL,
  destinationURL: wavURL
)
print(format.sampleRate, format.channels, format.bitsPerSample)
```

`decodeToWAV` is synchronous and CPU-bound, so call it off the main thread. It
memory-maps the source and streams decoded blocks straight out to the
destination, so peak memory stays flat no matter how long the track is. (A
decoded CD-quality WAV runs about 10 MB per minute, so you want it on disk, not
in memory.)

Depend on `ShortenDecoding` (in `ShortenDecoderProtocols`) if you want to inject
or mock the decoder.

Errors come back as `ShortenDecodeError`: `.invalidData` for something that
isn't Shorten, `.unsupported` for a Shorten feature this decoder doesn't
implement, `.outOfMemory`, and `.io` for file problems.

### Playing it

Shorten can't be streamed progressively — you need the whole file decoded before
playback. Decode to a file first, then hand that to `AVPlayer` / `AVAudioFile`
like any other WAV.

## What works

Shorten versions 1–3, 8- and 16-bit PCM, mono and multichannel, with both WAVE
and AIFF verbatim headers. That covers the whole etree catalog, which in
practice is uniformly version 2, 44.1 kHz, 16-bit stereo.

`Sources/CShorten` is a port of FFmpeg's `libavcodec/shorten.c`, restructured to
decode one in-memory buffer through streaming callbacks instead of being driven
by `AVPacket`s and emitting planar `AVFrame`s.

Correctness was checked by decoding real etree recordings (Grateful Dead, Jerry
Garcia Band, Umphrey's McGee, moe., Gavin DeGraw, Jason Mraz) with both this
decoder and FFmpeg's and comparing the PCM byte for byte. Every file matched
exactly. The tests round-trip a synthetic stream whose expected output is known
by construction, so there's no copyrighted audio committed here.

## Layout

- `CShorten` — the decoder, in C.
- `ShortenDecoder` — the Swift API (`ShortenDecoding.decodeToWAV`).
- `ShortenDecoderProtocols` — protocol and value types, for injection/mocking.

## License

**LGPL-2.1-or-later.**

`Sources/CShorten` is derived from FFmpeg's `libavcodec/shorten.c`, copyright ©
2005 Jeff Muizelaar, which is LGPL-2.1-or-later. That carries over to this
package as a whole. Full text in [LICENSE](LICENSE).

It's LGPL rather than GPL, so you can link this into a closed-source app —
that's what the "Lesser" is for. In return: say you use it, pass along this
license, make the source (including any changes you make to it) available to
your users, and don't prevent them from relinking against a modified version.
