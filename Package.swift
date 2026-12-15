// swift-tools-version:6.0
import PackageDescription

let package = Package(
    name: "ohos-vz",
    platforms: [.macOS(.v14)],
    targets: [
        .executableTarget(name: "ohvz", path: "Sources/ohvz")
    ],
    swiftLanguageModes: [.v5]
)
