// The tsugumi of the app icon (docs/assets/tsugumi-icon.svg #tsugumi-bird), polygon
// by polygon in icon units, part by part so its wing, head and tail can move.
// The Mac app's one copy of the bird: TsugumiBird draws the same polygons.
import CoreGraphics

struct BirdPolygon { let points: [CGPoint]; let color: (Double, Double, Double); let opacity: Double }

enum BirdArt {
  private static func poly(_ points: String, _ hex: UInt32) -> BirdPolygon {
    let pts = points.split(separator: " ").map { pair -> CGPoint in
      let v = pair.split(separator: ",").compactMap { Double($0) }
      return CGPoint(x: v[0], y: v[1])
    }
    let c = { (shift: UInt32) in Double(hex >> shift & 0xff) / 255 }
    return BirdPolygon(points: pts, color: (c(16), c(8), c(0)), opacity: 1)
  }

  static let feet = CGPoint(x: 507, y: 704)
  /// Where the wing turns when it flaps.
  static let shoulder = CGPoint(x: 508, y: 399)
  /// Where the tail turns when it flicks.
  static let tailBase = CGPoint(x: 324, y: 564)
  static let eyeCenter = CGPoint(x: 585, y: 352)

  static let legs = [poly("472,612 490,612 484,704 470,704", 0xc08d68), poly("530,606 548,606 544,702 530,702", 0xb07c58)]
  static let tail = [poly("310,513 338,615 227,706 171,700", 0x3f2a1a)]
  /// The pale chest and throat.
  static let body = [poly("385,419 584,349 649,374 668,470 559,601 474,635 338,615 310,513", 0xefe0c3)]
  static let spots = [poly("573,449 610,454 585,485", 0x3b2718), poly("601,494 638,496 617,528", 0x3b2718),
                      poly("537,534 574,538 552,570", 0x3b2718)]
  /// The dark head and back, the ear patch and the pale supercilium.
  static let head = [poly("471,333 535,289 612,297 647,328 584,349 625,429 385,419", 0x6f4a2c),
                     poly("584,349 647,328 649,374", 0x3b2718), poly("523,329 611,310 620,325 544,344", 0xf1e2c4)]
  static let eye = [poly("581,333 598,340 602,358 587,370 570,364 567,345", 0x16100b)]
  static let beak = [poly("649,374 647,328 734,351 685,350", 0x2e2117), poly("649,374 685,350 734,351", 0xd9a441)]
  static let wing = [poly("508,399 408,433 293,598 393,580 509,521 540,463", 0x9a5526),
                     poly("508,399 437,511 509,521 540,463", 0xc97d3d)]
}
