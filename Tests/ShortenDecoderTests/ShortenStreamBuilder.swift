import Foundation

/// Builds a minimal, valid Shorten (version 2) bitstream from known 16-bit
/// stereo samples, so the decoder can be exercised end-to-end against data whose
/// expected PCM output is known by construction — no copyrighted fixture needed.
///
/// It uses `FN_DIFF0` blocks (zero-order prediction with `nmean = 0`), so each
/// decoded sample equals the signed residual written here, and covers the header
/// parse, WAVE verbatim header, `FN_BLOCKSIZE` (short final block), Rice coding,
/// channel interleaving, and `FN_QUIT`.
struct ShortenStreamBuilder {
  // Shorten function codes / field sizes mirrored from the decoder.
  private static let ULONGSIZE = 2
  private static let ENERGYSIZE = 3
  private static let FNSIZE = 2
  private static let FN_DIFF0: UInt32 = 0
  private static let FN_QUIT: UInt32 = 4
  private static let FN_BLOCKSIZE: UInt32 = 5
  private static let FN_VERBATIM: UInt32 = 9
  private static let VERBATIM_CKSIZE_SIZE = 5
  private static let VERBATIM_BYTE_SIZE = 8

  let sampleRate: Int
  let residualSize = 12

  init(sampleRate: Int = 44_100) {
    self.sampleRate = sampleRate
  }

  /// `blocks[b][chan][i]` — samples per block, per channel. All blocks must have
  /// two channels; block lengths may differ but must be non-increasing (Shorten
  /// only allows the block size to shrink mid-stream).
  func build(blocks: [[[Int16]]]) -> Data {
    var w = BitWriter()

    // ajkg magic + version 2.
    w.writeBits(0x616a_6b67, 32)
    w.writeBits(2, 8)

    w.writeUint(3)                    // internal_ftype = TYPE_S16HL
    w.writeUint(2)                    // channels
    let firstBlockSize = UInt32(blocks[0][0].count)
    w.writeUint(firstBlockSize)       // blocksize
    w.writeUint(0)                    // maxnlpc
    w.writeUint(0)                    // nmean
    w.writeUint(0)                    // skip bytes

    // Verbatim WAVE header (44 canonical bytes).
    w.writeUr(Self.FN_VERBATIM, Self.FNSIZE)
    let wave = Self.canonicalWaveHeader(sampleRate: sampleRate)
    w.writeUr(UInt32(wave.count), Self.VERBATIM_CKSIZE_SIZE)
    for byte in wave { w.writeUr(UInt32(byte), Self.VERBATIM_BYTE_SIZE) }

    // Audio blocks.
    var currentBlockSize = Int(firstBlockSize)
    for block in blocks {
      let bs = block[0].count
      if bs != currentBlockSize {
        w.writeUr(Self.FN_BLOCKSIZE, Self.FNSIZE)
        w.writeUint(UInt32(bs))
        currentBlockSize = bs
      }
      for channel in block {
        w.writeUr(Self.FN_DIFF0, Self.FNSIZE)
        w.writeUr(UInt32(residualSize), Self.ENERGYSIZE)
        for sample in channel { w.writeSr(Int32(sample), residualSize) }
      }
    }

    w.writeUr(Self.FN_QUIT, Self.FNSIZE)
    return Data(w.finish())
  }

  /// The interleaved little-endian s16 PCM the decoder must produce for `blocks`.
  static func expectedPCM(blocks: [[[Int16]]]) -> Data {
    var d = Data()
    for block in blocks {
      let count = block[0].count
      for i in 0..<count {
        for channel in block {
          withUnsafeBytes(of: channel[i].littleEndian) { d.append(contentsOf: $0) }
        }
      }
    }
    return d
  }

  private static func canonicalWaveHeader(sampleRate: Int) -> [UInt8] {
    var d = Data()
    func str(_ s: String) { d.append(contentsOf: Array(s.utf8)) }
    func le<T: FixedWidthInteger>(_ v: T) { withUnsafeBytes(of: v.littleEndian) { d.append(contentsOf: $0) } }
    str("RIFF"); le(UInt32(36)); str("WAVE")
    str("fmt "); le(UInt32(16)); le(UInt16(1)); le(UInt16(2))
    le(UInt32(sampleRate)); le(UInt32(sampleRate * 2 * 2)); le(UInt16(4)); le(UInt16(16))
    str("data"); le(UInt32(0))
    return Array(d)
  }
}

/// MSB-first bit writer, the inverse of the decoder's bit reader.
private struct BitWriter {
  private var bytes: [UInt8] = []
  private var current: UInt8 = 0
  private var filled = 0

  mutating func writeBit(_ bit: UInt32) {
    current = (current << 1) | UInt8(bit & 1)
    filled += 1
    if filled == 8 { bytes.append(current); current = 0; filled = 0 }
  }

  mutating func writeBits(_ value: UInt32, _ count: Int) {
    var i = count - 1
    while i >= 0 { writeBit((value >> i) & 1); i -= 1 }
  }

  /// Unsigned Rice code: `value >> k` zero bits, a terminating one, then k low bits.
  mutating func writeUr(_ value: UInt32, _ k: Int) {
    var quotient = value >> k
    while quotient > 0 { writeBit(0); quotient -= 1 }
    writeBit(1)
    if k > 0 { writeBits(value & ((1 << k) - 1), k) }
  }

  /// Signed Rice code (zig-zag then unsigned Rice with k+1).
  mutating func writeSr(_ value: Int32, _ k: Int) {
    let zigzag = UInt32(bitPattern: (value << 1) ^ (value >> 31))
    writeUr(zigzag, k + 1)
  }

  /// version-2 `get_uint`: the bit count as a Rice(ULONGSIZE) code, then the value.
  mutating func writeUint(_ value: UInt32) {
    let k = value == 0 ? 0 : (32 - Int(value.leadingZeroBitCount))
    writeUr(UInt32(k), 2)
    writeUr(value, k)
  }

  mutating func finish() -> [UInt8] {
    if filled > 0 {
      current <<= (8 - filled)
      bytes.append(current)
      current = 0
      filled = 0
    }
    return bytes
  }
}
