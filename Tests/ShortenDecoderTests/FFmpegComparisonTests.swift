// swift-shorten — Shorten (.shn) audio decoding for Swift.
// Copyright (C) 2026 Jason Buckner
//
// This package is free software; you can redistribute it and/or modify it
// under the terms of the GNU Lesser General Public License as published by
// the Free Software Foundation; either version 2.1 of the License, or (at
// your option) any later version. See LICENSE for the full text.

import Foundation
import Testing

import ShortenDecoder

/// Decodes real Shorten files and checks the PCM byte-for-byte against ffmpeg's
/// own decoder — the reference this port was derived from.
///
/// The synthetic round-trip in `ShortenDecoderTests` proves the decoder is
/// self-consistent. This proves it agrees with the reference implementation on
/// real-world files, which is the property that actually matters and the one
/// that would catch a subtle porting error.
///
/// Off by default: it needs network access and an `ffmpeg` binary, and it pulls
/// a few MB from archive.org. Enable with `SHORTEN_FFMPEG_TESTS=1 swift test`.
/// CI runs it on every push.
@Suite(
  "Matches ffmpeg",
  .enabled(if: ProcessInfo.processInfo.environment["SHORTEN_FFMPEG_TESTS"] != nil)
)
struct FFmpegComparisonTests {
  /// Small tracks from a spread of etree uploaders, eras, and source types, so a
  /// regression in one code path (fixed vs. quantized LPC, block-size changes,
  /// bit shifts) is likely to show up in at least one.
  static let fixtures: [(item: String, file: String)] = [
    ("zwan2002-12-17.shnf", "zwan2002-12-17d1t01.shn"),
    ("gd86-06-28.aud.eD.13059.sbeok.shnf", "gd86-06-28d2t04.shn"),
    ("moe1995-03-17mdnk.sbd.shn", "moe1995-03-17d1t08.shn"),
    ("jmraz2003-11-09.at831.shnf", "Disc1/jmraz2003-11-09.at831d1t01.shn"),
  ]

  @Test("decoded PCM is identical to ffmpeg's", arguments: fixtures)
  func matchesFFmpeg(fixture: (item: String, file: String)) async throws {
    let tmp = FileManager.default.temporaryDirectory
      .appendingPathComponent("shorten-ffmpeg-\(UUID().uuidString)", isDirectory: true)
    try FileManager.default.createDirectory(at: tmp, withIntermediateDirectories: true)
    defer { try? FileManager.default.removeItem(at: tmp) }

    let shn = tmp.appendingPathComponent("input.shn")
    let encodedFile =
      fixture.file.addingPercentEncoding(withAllowedCharacters: .urlPathAllowed) ?? fixture.file
    let url = try #require(
      URL(string: "https://archive.org/download/\(fixture.item)/\(encodedFile)"))
    let (downloaded, response) = try await URLSession.shared.download(from: url)
    if let http = response as? HTTPURLResponse {
      try #require(
        (200...299).contains(http.statusCode),
        "archive.org returned HTTP \(http.statusCode) for \(fixture.file)")
    }
    try FileManager.default.moveItem(at: downloaded, to: shn)

    // Ours: decode to WAV, then drop the 44-byte canonical header to get raw PCM.
    let ourWAV = tmp.appendingPathComponent("ours.wav")
    let format = try ShortenDecoder().decodeToWAV(sourceURL: shn, destinationURL: ourWAV)
    let ourPCM = try Data(contentsOf: ourWAV).dropFirst(44)

    // ffmpeg's: decode straight to raw little-endian 16-bit PCM.
    let refPCM = tmp.appendingPathComponent("ref.pcm")
    try runFFmpeg([
      "-hide_banner", "-loglevel", "error",
      "-i", shn.path,
      "-f", "s16le", "-acodec", "pcm_s16le",
      refPCM.path,
    ])
    let reference = try Data(contentsOf: refPCM)

    #expect(format.bitsPerSample == 16, "fixture should be 16-bit: \(fixture.file)")
    #expect(
      ourPCM.count == reference.count,
      "PCM length differs for \(fixture.file): ours \(ourPCM.count), ffmpeg \(reference.count)")
    #expect(ourPCM == reference, "PCM differs from ffmpeg for \(fixture.file)")
  }

  private func runFFmpeg(_ arguments: [String]) throws {
    let process = Process()
    process.executableURL = URL(fileURLWithPath: "/usr/bin/env")
    process.arguments = ["ffmpeg"] + arguments
    let stderr = Pipe()
    process.standardError = stderr
    try process.run()
    let errorOutput = stderr.fileHandleForReading.readDataToEndOfFile()
    process.waitUntilExit()
    try #require(
      process.terminationStatus == 0,
      "ffmpeg failed: \(String(data: errorOutput, encoding: .utf8) ?? "")")
  }
}
