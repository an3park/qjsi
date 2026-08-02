# QJSI

QJSI is a small, standalone JavaScript runtime for iOS and Android. It embeds
[QuickJS-NG 0.15.1](https://github.com/quickjs-ng/quickjs/releases/tag/v0.15.1)
behind a stable C API inspired by React Native JSI, without depending on React
Native or C++.

## Features

- Root runtime execution on the iOS/Android UI thread by default
- Isolated dedicated-thread runtimes through `new Worker("script.js")`
- Synchronous evaluation and native task dispatch
- Reference-counted values, host functions, and host objects
- Promises, `queueMicrotask`, `setTimeout`, and `setInterval`
- iOS 13+ XCFramework with a Swift wrapper
- Android API 24+ AAR with a Kotlin/JNI wrapper
- `arm64` iOS devices, `arm64`/`x86_64` simulators, and Android
  `arm64-v8a`/`x86_64`

ES module loading, networking, and filesystem APIs are intentionally deferred.
Evaluated code and worker sources run as classic scripts. Worker names are
resolved by an embedder callback rather than read from the network or disk.

## Build the portable core

```sh
git submodule update --init --recursive
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

The public C header is [`core/include/qjsi/qjsi.h`](core/include/qjsi/qjsi.h).
The default C runtime is owned by its creating thread. That thread must pump
asynchronous work with `qjsi_runtime_pump`; iOS and Android wrappers do this
automatically on their main event loops. Dedicated runtimes remain available
through `QJSI_THREADING_DEDICATED`.

## iOS

On macOS with Xcode installed:

```sh
./scripts/build-xcframework.sh
(cd ios && xcodebuild -scheme QJSI \
  -destination "generic/platform=iOS Simulator" build)
```

This creates `ios/Artifacts/QJSI.xcframework`. Add the local `ios` Swift
package to an application and import `QJSI`.

```swift
let runtime = try QJSIRuntime { name in
    name == "double.js"
        ? "onmessage = e => postMessage(e.data * 2)"
        : nil
}
try runtime.installFunction("nativeLog") { values in
    print(try values[0].string())
    return nil
}
let answer = try runtime.evaluate("nativeLog('ready'); 6 * 7")
print(try answer.number())
```

## Android

Use JDK 17+, Android SDK 36, NDK `28.2.13676358`, CMake 3.22.1, and Gradle
9.5.0:

```sh
gradle -p android :qjsi:assembleRelease :sample:assembleDebug
```

The AAR is written to
`android/qjsi/build/outputs/aar/qjsi-release.aar`.

```kotlin
QJSIRuntime { name ->
    if (name == "double.js") "onmessage = e => postMessage(e.data * 2)" else null
}.use { runtime ->
    runtime.installFunction("nativeLog") { message ->
        println(message)
        null
    }
    println(runtime.evaluate("nativeLog('ready'); 6 * 7"))
}
```

See [the architecture guide](docs/architecture.md) for threading and ownership,
and [the API guide](docs/api.md) for embedding details.
