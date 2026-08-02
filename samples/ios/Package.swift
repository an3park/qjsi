// swift-tools-version: 6.0
import PackageDescription

let package = Package(
    name: "QJSISample",
    platforms: [.iOS(.v13)],
    dependencies: [
        .package(name: "qjsi-sdk", path: "../../ios"),
    ],
    targets: [
        .executableTarget(
            name: "QJSISample",
            dependencies: [
                .product(name: "QJSI", package: "qjsi-sdk"),
            ]
        ),
    ],
    swiftLanguageModes: [.v5]
)
