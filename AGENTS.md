# AGENTS.md

## Cursor Cloud specific instructions

QJSI is an embeddable JavaScript runtime (QuickJS-NG behind a C API) shipped for
Linux/macOS (core library + `qjsi` CLI), iOS (XCFramework/Swift), and Android
(AAR/Kotlin). There are no long-running services, databases, or web servers; all
"running" is building native artifacts and running the `qjsi` CLI. Standard
build/test/run commands live in `README.md` and `.github/workflows/core.yml` —
prefer those instead of re-deriving them.

### Scope on this Linux VM
- Buildable/runnable here: the **C core library**, the **`qjsi` CLI**, and the
  **CTest** suite. This is the primary development surface.
- **iOS** targets require macOS + Xcode and cannot be built on this Linux VM.
- **Android** (Gradle/NDK/SDK) is not provisioned by the update script; it is out
  of scope unless you explicitly install that toolchain.

### Non-obvious gotchas
- The `third_party/quickjs-ng` git submodule **must** be initialized before any
  CMake configure, or the build fails. The update script handles this
  (`git submodule update --init --recursive`). Note the nested `test262`
  submodule is intentionally skipped by upstream `.gitmodules` config and is not
  needed for the build.
- The CMake build dir (`build/`) is gitignored. It is created during setup but is
  not part of the update script; run the configure/build commands from the README
  after the submodule is present.
- Warnings are errors: core/CLI/tests compile with `-Wall -Wextra -Wpedantic
  -Werror`. There is no separate linter — a clean compile is the lint gate. The
  `qjsi_abi_symbols` CTest additionally validates the exported ABI symbol set.
- The `qjsi` CLI is not a server: it evaluates the entry file as an ES module,
  pumps the event loop for timers/workers, then exits.

### Quick reference (from README / CI)
- Configure + build: `cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build --parallel`
- Test: `ctest --test-dir build --output-on-failure`
- Run: `./build/cli/qjsi samples/cli/main.js` or `./build/cli/qjsi -e 'import c from "./modules/console/console.js"; c.log(1+1)'`
