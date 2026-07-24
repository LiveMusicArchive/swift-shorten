// swift-shorten — Shorten (.shn) audio decoding for Swift.
// Copyright (C) 2026 Jason Buckner
//
// This package is free software; you can redistribute it and/or modify it
// under the terms of the GNU Lesser General Public License as published by
// the Free Software Foundation; either version 2.1 of the License, or (at
// your option) any later version. See LICENSE for the full text.

import CShorten
import Foundation
import ShortenDecoderProtocols

/// Decodes Shorten (`.shn`) audio into a plain PCM WAV file.
///
/// The heavy lifting lives in the vendored C decoder (`CShorten`, ported from
/// FFmpeg's `libavcodec/shorten.c`). This wrapper memory-maps the source file,
/// drives the C decoder's streaming callbacks, and writes the result straight to
/// a WAV file so the whole PCM stream never has to sit in memory at once.
public struct ShortenDecoder: ShortenDecoding {
  public init() {}

  @discardableResult
  public func decodeToWAV(sourceURL: URL, destinationURL: URL) throws -> ShortenFormat {
    let data: Data
    do {
      data = try Data(contentsOf: sourceURL, options: .mappedIfSafe)
    } catch {
      throw ShortenDecodeError.io("read source: \(error.localizedDescription)")
    }

    guard FileManager.default.createFile(atPath: destinationURL.path, contents: nil) else {
      throw ShortenDecodeError.io("create destination")
    }
    let handle: FileHandle
    do {
      handle = try FileHandle(forWritingTo: destinationURL)
    } catch {
      throw ShortenDecodeError.io("open destination: \(error.localizedDescription)")
    }
    defer { try? handle.close() }

    let context = DecodeContext(writer: WAVFileWriter(handle: handle))
    let contextPtr = Unmanaged.passUnretained(context).toOpaque()

    let ret: Int32 = data.withUnsafeBytes { raw in
      shorten_decode_stream(
        raw.bindMemory(to: UInt8.self).baseAddress,
        raw.count,
        shortenInfoCallback,
        shortenBlockCallback,
        contextPtr
      )
    }

    if let error = context.error { throw error }
    guard ret == SHORTEN_OK else { throw mapDecodeError(ret) }
    guard let format = context.format else { throw ShortenDecodeError.invalidData }

    do {
      try context.writer.finalize(format: format)
    } catch {
      throw ShortenDecodeError.io("finalize: \(error.localizedDescription)")
    }
    return format
  }
}

/// Mutable state shared with the C decoder through an opaque context pointer.
/// Only ever touched synchronously on the decoding thread.
private final class DecodeContext {
  let writer: WAVFileWriter
  var format: ShortenFormat?
  var error: ShortenDecodeError?

  init(writer: WAVFileWriter) {
    self.writer = writer
  }
}

private func mapDecodeError(_ ret: Int32) -> ShortenDecodeError {
  switch ret {
  case SHORTEN_ERR_UNSUPPORTED: return .unsupported
  case SHORTEN_ERR_NOMEM: return .outOfMemory
  default: return .invalidData
  }
}

private func shortenInfoCallback(
  _ ctx: UnsafeMutableRawPointer?,
  _ infoPtr: UnsafePointer<ShortenStreamInfo>?
) -> Int32 {
  guard let ctx, let info = infoPtr?.pointee else { return 1 }
  let context = Unmanaged<DecodeContext>.fromOpaque(ctx).takeUnretainedValue()
  let format = ShortenFormat(
    sampleRate: Int(info.sample_rate),
    channels: Int(info.channels),
    bitsPerSample: Int(info.bits_per_sample)
  )
  context.format = format
  do {
    try context.writer.begin(format: format)
    return 0
  } catch {
    context.error = .io("begin: \(error.localizedDescription)")
    return 1
  }
}

private func shortenBlockCallback(
  _ ctx: UnsafeMutableRawPointer?,
  _ pcm: UnsafePointer<UInt8>?,
  _ count: Int
) -> Int32 {
  guard let ctx else { return 1 }
  guard let pcm, count > 0 else { return 0 }
  let context = Unmanaged<DecodeContext>.fromOpaque(ctx).takeUnretainedValue()
  do {
    try context.writer.append(bytes: pcm, count: count)
    return 0
  } catch {
    context.error = .io("write: \(error.localizedDescription)")
    return 1
  }
}
