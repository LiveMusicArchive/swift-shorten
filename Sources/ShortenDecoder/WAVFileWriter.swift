// swift-shorten — Shorten (.shn) audio decoding for Swift.
// Copyright (C) 2026 Jason Buckner
//
// This package is free software; you can redistribute it and/or modify it
// under the terms of the GNU Lesser General Public License as published by
// the Free Software Foundation; either version 2.1 of the License, or (at
// your option) any later version. See LICENSE for the full text.

import Foundation
import ShortenDecoderProtocols

/// Streams interleaved little-endian PCM to a canonical 44-byte PCM WAV file.
///
/// The RIFF and data chunk sizes aren't known until every block is decoded, so
/// `begin` writes a placeholder header and `finalize` seeks back and patches the
/// two size fields once the total byte count is known.
final class WAVFileWriter {
  private let handle: FileHandle
  private var buffer = Data()
  private var dataBytes: UInt64 = 0
  private let flushThreshold = 1 << 20 // 1 MiB

  init(handle: FileHandle) {
    self.handle = handle
  }

  func begin(format: ShortenFormat) throws {
    try handle.seek(toOffset: 0)
    try handle.write(contentsOf: WAVFileWriter.header(format: format, dataBytes: 0))
  }

  func append(bytes: UnsafePointer<UInt8>, count: Int) throws {
    buffer.append(UnsafeBufferPointer(start: bytes, count: count))
    dataBytes += UInt64(count)
    if buffer.count >= flushThreshold { try flush() }
  }

  func finalize(format: ShortenFormat) throws {
    try flush()
    try handle.seek(toOffset: 0)
    try handle.write(contentsOf: WAVFileWriter.header(format: format, dataBytes: dataBytes))
    try handle.synchronize()
  }

  private func flush() throws {
    guard !buffer.isEmpty else { return }
    try handle.write(contentsOf: buffer)
    buffer.removeAll(keepingCapacity: true)
  }

  /// Build a 44-byte canonical PCM WAV header. The data length is truncated to
  /// the 32-bit RIFF size fields (a single decoded track is far under 4 GiB).
  static func header(format: ShortenFormat, dataBytes: UInt64) -> Data {
    let channels = UInt16(max(1, format.channels))
    let bits = UInt16(format.bitsPerSample)
    let sampleRate = UInt32(max(0, format.sampleRate))
    let blockAlign = channels * bits / 8
    let byteRate = sampleRate * UInt32(blockAlign)
    let dataLen = UInt32(truncatingIfNeeded: dataBytes)

    var d = Data(capacity: 44)
    func appendString(_ s: String) { d.append(contentsOf: Array(s.utf8)) }
    func appendLE<T: FixedWidthInteger>(_ v: T) { withUnsafeBytes(of: v.littleEndian) { d.append(contentsOf: $0) } }

    appendString("RIFF")
    appendLE(UInt32(36) &+ dataLen)
    appendString("WAVE")
    appendString("fmt ")
    appendLE(UInt32(16))       // PCM fmt chunk size
    appendLE(UInt16(1))        // audioFormat = PCM
    appendLE(channels)
    appendLE(sampleRate)
    appendLE(byteRate)
    appendLE(blockAlign)
    appendLE(bits)
    appendString("data")
    appendLE(dataLen)
    return d
  }
}
