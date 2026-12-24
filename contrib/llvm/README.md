# LLVM patches

Each file starts with a description of the problem it fixes. The file name ends with the LLVM versions it applies to.

- `lld-icf-mingw-section-suffix` lets `--icf=all` merge identical MinGW functions. Floormat's Windows Clang release builds use it.
- `libcxx-thread-fp-control` makes Windows threads inherit FTZ, DAZ and the x87 precision from the thread that creates them.
- `x86-dllimport-libcalls` adds the option that Floormat's Windows Clang builds use to call `memcpy`, `memmove` and `memset` without import thunks.
- `lldb-mcp-program-output` returns the debugged program's output through `lldb-mcp`.
- `lldb-python-loader-posix` fixes LLDB's Python scripting on FreeBSD.
- `lldb-server-detach` stops LLDB from killing the target on Windows when it detaches.

Apply them from the `llvm-project` source root with `git apply` or `patch -p1`. Other LLVM revisions may need adjustments.
