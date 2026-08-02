// swift-tools-version: 6.0
import PackageDescription

let package = Package(
    name: "QJSISample",
    platforms: [.iOS(.v13)],
    dependencies: [
        .package(path: "../../ios"),
    ],
    targets: [
        .executableTarget(
            name: "QJSISample",
            dependencies: [
                .product(name: "QJSI", package: "ios"),
            ]
        ),
    ],
    swiftLanguageModes: [.v5]
)
