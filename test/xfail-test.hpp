#pragma once

namespace floormat::Test {

struct xfail_test_process
{
#ifdef _WIN32
    void *process, *read_end;
#else
    int pid, read_end;
#endif
};

// Starts this executable with --run-xfail=name. Every returned process must go to finish_xfail_test().
xfail_test_process start_xfail_test(StringView name);
// Waits for p to exit and aborts unless a signal killed it, or on Windows it exited with abort()'s 3 or an
// exception code.
void finish_xfail_test(const xfail_test_process& p, StringView name);
void run_xfail_test(StringView name);
void prepare_process_for_xfail_test();

} // namespace floormat::Test
