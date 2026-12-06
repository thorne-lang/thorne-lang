# Thorne Language

![C++20](https://img.shields.io/badge/C%2B%2B-20-blue?logo=cplusplus)
![LLVM](https://img.shields.io/badge/LLVM-Native%20code-orange?logo=llvm)
![License](https://img.shields.io/badge/License-BSD%203--Clause-green)
![Status](https://img.shields.io/badge/Status-Active-brightgreen)
![Platform](https://img.shields.io/badge/Platform-Cross--Platform-lightgrey)

**Thorne** is a statically typed, modern programming language designed for clarity, predictability, memory safety, and clean syntax. Drawing inspiration from C++, C#, Java, Rust, and TypeScript, Thorne combines explicit type declarations with an unambiguous grammar and strong safety guarantees, compiled to native code through LLVM.

---

## Design Philosophy

Thorne is built around three core principles:

1. **Clarity** - Code should read the way it executes.
2. **Predictability** - No hidden behavior; the compiler tells you exactly what happens.
3. **Safety** - Memory safety and strong typing are defaults, not afterthoughts.

---

### Prerequisites

- A C++20-compliant compiler (GCC 11+, Clang 14+, or MSVC 2022+)
- LLVM (version 15 or later)
- CMake 3.16+

### Build Steps

```bash
git clone https://github.com/your-org/thorne.git
cd thorne
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build