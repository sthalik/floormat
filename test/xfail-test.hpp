#pragma once

namespace floormat::Test {

// Runs this executable with --run-xfail=name and aborts unless a signal kills it, or on Windows it exits with
// abort()'s 3 or an exception code.
void run_xfail_test(StringView name);
void prepare_process_for_xfail_test();

} // namespace floormat::Test
