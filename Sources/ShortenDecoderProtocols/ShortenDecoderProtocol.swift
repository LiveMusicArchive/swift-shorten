// swift-shorten — Shorten (.shn) audio decoding for Swift.
// Copyright (C) 2026 Jason Buckner
//
// This package is free software; you can redistribute it and/or modify it
// under the terms of the GNU Lesser General Public License as published by
// the Free Software Foundation; either version 2.1 of the License, or (at
// your option) any later version. See LICENSE for the full text.

import Foundation

/// The PCM format recovered from a decoded Shorten stream.
public struct ShortenFormat: Equatable, Sendable {
  public let sampleRate: Int
  public let channels: Int
  public let bitsPerSample: Int

  public init(sampleRate: Int, channels: Int, bitsPerSample: Int) {
    self.sampleRate = sampleRate
    self.channels = channels
    self.bitsPerSample = bitsPerSample
  }
}

/// Errors surfaced while decoding a Shorten (`.shn`) file.
public enum ShortenDecodeError: Error, Equatable, Sendable {
  /// The bitstream isn't valid Shorten (bad magic, truncated, malformed).
  case invalidData
  /// A Shorten feature this decoder doesn't implement (e.g. a non-PCM WAVE
  /// wrapper or an out-of-range sample type).
  case unsupported
  /// Ran out of memory building the decoded output.
  case outOfMemory
  /// Reading the source file or writing the decoded file failed.
  case io(String)
}

/// Decodes Shorten (`.shn`) audio, which AVFoundation can't play natively, into
/// a plain PCM WAV the rest of the app can hand to `AVURLAsset`.
public protocol ShortenDecoding: Sendable {
  /// Decode the Shorten file at `sourceURL` into a PCM WAV file written to
  /// `destinationURL`, returning the decoded format. Runs synchronously and is
  /// CPU-bound; call it off the main thread.
  @discardableResult
  func decodeToWAV(sourceURL: URL, destinationURL: URL) throws -> ShortenFormat
}
