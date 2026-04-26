// swift-tools-version: 6.0
import PackageDescription

// PoC manifest for the Linux port of Clarc.
//
// Goal: validate that the existing macOS design can be reproduced with
// libadwaita widgets while keeping the Swift service layer (subprocess
// management, NDJSON streaming) intact.
//
// Two GUI bindings are pinned as alternatives so the PoC author can swap
// them without touching the service code:
//   - Adwaita (AparokshaUI/Adwaita)  -> primary, libadwaita look
//   - SwiftCrossUI (stackotter)      -> fallback if Adwaita gaps block us
//
// Only one is built at a time via the `Adwaita` / `CrossUI` traits below.
let package = Package(
    name: "ClarcLinux",
    platforms: [
        .macOS(.v14)
    ],
    products: [
        .executable(name: "clarc-linux", targets: ["ClarcLinux"]),
    ],
    dependencies: [
        // Primary GUI binding: libadwaita Swift wrapper.
        // Pin to a tag once the PoC is verified to compile.
        .package(url: "https://github.com/AparokshaUI/Adwaita", branch: "main"),

        // Fallback GUI binding (uncomment if Adwaita is blocked):
        // .package(url: "https://github.com/stackotter/swift-cross-ui", branch: "main"),
    ],
    targets: [
        .executableTarget(
            name: "ClarcLinux",
            dependencies: [
                .product(name: "Adwaita", package: "Adwaita"),
            ],
            resources: [
                .copy("../../Resources/style.css"),
            ]
        ),
    ]
)
