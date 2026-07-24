// swift-tools-version: 6.0

import PackageDescription

let package = Package(
  name: "ShortenDecoder",
  platforms: [
    .iOS(.v16),
    .macOS(.v13),
  ],
  products: [
    .library(name: "ShortenDecoder", targets: ["ShortenDecoder"]),
    .library(name: "ShortenDecoderProtocols", targets: ["ShortenDecoderProtocols"]),
  ],
  targets: [
    // Vendored C decoder, ported from FFmpeg's libavcodec/shorten.c (LGPL-2.1).
    .target(
      name: "CShorten"
    ),
    .target(
      name: "ShortenDecoderProtocols"
    ),
    .target(
      name: "ShortenDecoder",
      dependencies: [
        "CShorten",
        "ShortenDecoderProtocols",
      ]
    ),
    .testTarget(
      name: "ShortenDecoderTests",
      dependencies: ["ShortenDecoder"]
    ),
  ]
)
