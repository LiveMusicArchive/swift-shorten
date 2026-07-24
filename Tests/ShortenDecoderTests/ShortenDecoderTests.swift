import Foundation
import Testing

@testable import ShortenDecoder
import ShortenDecoderProtocols

@Suite("ShortenDecoder")
struct ShortenDecoderTests {
  /// Deterministic 16-bit sample, well within range so nothing clips.
  private static func sample(channel: Int, index: Int) -> Int16 {
    Int16((index * (channel + 1) * 37) % 4001 - 2000)
  }

  /// Three stereo blocks: two full (64) and a short final one (30), which forces
  /// an `FN_BLOCKSIZE` command mid-stream.
  private static func makeBlocks() -> [[[Int16]]] {
    let blockSizes = [64, 64, 30]
    var blocks: [[[Int16]]] = []
    var globalIndex = 0
    for size in blockSizes {
      var channels: [[Int16]] = [[], []]
      for i in 0..<size {
        channels[0].append(sample(channel: 0, index: globalIndex + i))
        channels[1].append(sample(channel: 1, index: globalIndex + i))
      }
      blocks.append(channels)
      globalIndex += size
    }
    return blocks
  }

  private func tempURL(_ ext: String) -> URL {
    FileManager.default.temporaryDirectory
      .appendingPathComponent(UUID().uuidString)
      .appendingPathExtension(ext)
  }

  @Test("decodes a synthetic stream to the expected interleaved PCM")
  func decodesSyntheticStream() throws {
    let blocks = Self.makeBlocks()
    let shn = ShortenStreamBuilder(sampleRate: 44_100).build(blocks: blocks)
    let expected = ShortenStreamBuilder.expectedPCM(blocks: blocks)

    let shnURL = tempURL("shn")
    let wavURL = tempURL("wav")
    defer { try? FileManager.default.removeItem(at: shnURL); try? FileManager.default.removeItem(at: wavURL) }
    try shn.write(to: shnURL)

    let format = try ShortenDecoder().decodeToWAV(sourceURL: shnURL, destinationURL: wavURL)

    #expect(format == ShortenFormat(sampleRate: 44_100, channels: 2, bitsPerSample: 16))

    let wav = try Data(contentsOf: wavURL)
    #expect(wav.count == 44 + expected.count)

    // Header carries the right format and data length.
    #expect(wav.prefix(4) == Data("RIFF".utf8))
    #expect(Data(wav[8..<12]) == Data("WAVE".utf8))
    #expect(le32(wav, at: 24) == 44_100)           // sample rate
    #expect(le16(wav, at: 22) == 2)                // channels
    #expect(le16(wav, at: 34) == 16)               // bits per sample
    #expect(le32(wav, at: 40) == UInt32(expected.count)) // data chunk size

    // PCM payload matches sample-for-sample.
    #expect(Data(wav[44...]) == expected)
  }

  @Test("rejects data that isn't Shorten")
  func rejectsInvalidMagic() {
    let junk = Data([0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77])
    let shnURL = tempURL("shn")
    let wavURL = tempURL("wav")
    defer { try? FileManager.default.removeItem(at: shnURL); try? FileManager.default.removeItem(at: wavURL) }
    try? junk.write(to: shnURL)

    #expect(throws: ShortenDecodeError.invalidData) {
      try ShortenDecoder().decodeToWAV(sourceURL: shnURL, destinationURL: wavURL)
    }
  }

  @Test("reports an IO error for a missing source file")
  func reportsMissingSource() {
    let shnURL = tempURL("shn") // never created
    let wavURL = tempURL("wav")
    #expect(throws: ShortenDecodeError.self) {
      try ShortenDecoder().decodeToWAV(sourceURL: shnURL, destinationURL: wavURL)
    }
  }

  private func le16(_ d: Data, at offset: Int) -> UInt16 {
    UInt16(d[d.startIndex + offset]) | (UInt16(d[d.startIndex + offset + 1]) << 8)
  }

  private func le32(_ d: Data, at offset: Int) -> UInt32 {
    var v: UInt32 = 0
    for i in 0..<4 { v |= UInt32(d[d.startIndex + offset + i]) << (8 * i) }
    return v
  }
}
