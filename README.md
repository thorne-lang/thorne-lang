# Thorne Language

Thorne is a statically typed, experimental programming language that compiles
to native code through LLVM. It supports explicit references, raw pointers and
C interop; this is not a memory-safety guarantee or a sandbox.

## Installing a release

Download the archive for your platform and extract it. You can run
`bin/thc --version` without installing anything. On Linux and macOS, the
optional `install.sh` copies the distribution to `~/.thorne`, adds its
`bin` directory to your shell PATH and, if `code` is available, installs the
bundled VS Code extension. Without the `code` command, use VS Code's
**Extensions: Install from VSIX…** and select the file under `vscode/`.
Keep `LICENSE` and `THIRD_PARTY_NOTICES` when redistributing the binary.

The macOS packaging workflow targets **Apple Silicon (arm64), macOS 15+**.
The archive includes the required non-system dynamic libraries; keep
`bin/` intact. These changes apply to an archive **built from this version**;
they do not retroactively fix the published v1.0.0 archive. Intel Macs need
a native build. Packages use ad-hoc signatures, not Developer ID notarization.
For native linking you need the platform toolchain: Apple's Command Line
Tools on macOS, or an available Clang/GCC toolchain on Linux or MinGW Windows.
No Homebrew LLVM, LLD or Z3 installation is required just to use a corrected
macOS release.

## Building from source

Use a C++20 compiler, CMake 3.16+ (3.21+ for packaging), and the LLVM
development package. CI targets LLVM 19 on Linux and LLVM 22 on macOS; LLVM
versions below 19 are not supported. For a macOS development build, install
the LLVM 22 development tools first and add
`-DLLVM_DIR="$(brew --prefix llvm@22)/lib/cmake/llvm"` when configuring.

```sh
git clone https://github.com/thorne-lang/thorne-lang.git
cd thorne-lang
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
./build/thc --version
```

Compile and run a minimal program:

```sh
printf 'func main() i32 { return 0; }\n' > hello.th
./build/thc hello.th -o hello
./hello
```

For text LLVM IR, use `./build/thc hello.th --emit-llvm -o hello.ll`. For
editor integration, the extension starts `thc --lsp` over standard I/O.
