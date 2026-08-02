// swift-tools-version: 5.9
import PackageDescription

let package = Package(
    name: "QJSI",
    platforms: [.iOS(.v13)],
    products: [
        .library(name: "QJSI", targets: ["QJSI"]),
    ],
    targets: [
        .binaryTarget(
            name: "CQJSI",
            path: "Artifacts/QJSI.xcframework"
        ),
        .target(
            name: "QJSI",
            dependencies: ["CQJSI"],
            path: "Sources/QJSI"
        ),
    ]
)
