// swift-tools-version: 5.9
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
                .product(name: "QJSI", package: "QJSI"),
            ],
            path: ".",
            exclude: ["Package.swift"]
        ),
    ]
)
