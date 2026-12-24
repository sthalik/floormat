#include "xfail-test.hpp"
#include "compat/assert.hpp"
#include "compat/defs.hpp"
#include "compat/path.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cr/Array.h>
#include <cr/StringView.h>
#ifdef _WIN32
#include <csignal>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <sys/wait.h>
#include <unistd.h>
#include <cr/Optional.h>
#include <cr/String.h>
#ifdef __APPLE__
#include <mach/mach.h>
#endif
#endif
#if fm_ASAN || fm_TSAN
#include <sanitizer/common_interface_defs.h>
#endif

#ifndef _WIN32
extern char** environ;
#endif

namespace floormat::Test {

namespace {

struct child_output
{
    char text[4096];
    u32 size = 0;
};

void append(child_output& out, const char* data, u32 size)
{
    const u32 n = size < sizeof out.text - out.size ? size : (u32)sizeof out.text - out.size;
    std::memcpy(out.text + out.size, data, n);
    out.size += n;
}

[[noreturn]] void abort_with_child_output(StringView name, const child_output& out, const char* exit_status_kind,
                                          long exit_status)
{
    std::fflush(stdout);
    std::fwrite(out.text, 1, out.size, stderr);
    fm_abort("xfail test %.*s exited with %s %ld instead of failing",
             (int)name.size(), name.data(), exit_status_kind, exit_status);
}

#if fm_ASAN || fm_TSAN
[[noreturn]] void abort_on_sanitizer_report()
{
    std::abort();
}
#endif

} // namespace

void prepare_process_for_xfail_test()
{
#ifdef _WIN32
    // abort() exits with 3 instead of failing fast, and a crash opens no Windows Error Reporting dialog.
    // msvcrt.dll, which MinGW links unless it targets UCRT, has no _set_abort_behavior.
#if !defined __MINGW32__ || defined _UCRT
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    SetErrorMode(GetErrorMode() | SEM_NOGPFAULTERRORBOX);
    // Without a handler, abort() runs thread_local destructors, which deadlock on a lock the failed code holds.
    std::signal(SIGABRT, [](int) { TerminateProcess(GetCurrentProcess(), 3); });
#endif
#if fm_ASAN || fm_TSAN
    // CLion sets log_path and shows every report written there as an error.
    __sanitizer_set_report_path("stderr");
    // Without this, a fatal report exits with 1 under ASan and 66 under TSan unless abort_on_error=1 is set.
    __sanitizer_set_death_callback(abort_on_sanitizer_report);
#endif
}

void run_xfail_test(StringView name)
{
    finish_xfail_test(start_xfail_test(name), name);
}

#ifdef _WIN32

xfail_test_process start_xfail_test(StringView name)
{
    constexpr DWORD max_path_chars = 32768;
    constexpr auto option = " --run-xfail="_s;
    Array<wchar_t> cmdline{NoInit, max_path_chars + option.size() + name.size() + 3};
    wchar_t* p = cmdline.data();
    *p++ = L'"';
    const DWORD path_size = GetModuleFileNameW(nullptr, p, max_path_chars);
    fm_assert(path_size > 0 && path_size < max_path_chars);
    p += path_size;
    *p++ = L'"';
    for (char c : option)
        *p++ = (wchar_t)c;
    for (char c : name.exceptPrefix("test_"_s))
        *p++ = (wchar_t)c;
    *p = L'\0';

    SECURITY_ATTRIBUTES sa{ .nLength = sizeof sa, .lpSecurityDescriptor = nullptr, .bInheritHandle = TRUE };
    HANDLE read_end, write_end;
    fm_assert(CreatePipe(&read_end, &write_end, &sa, 0));
    fm_assert(SetHandleInformation(read_end, HANDLE_FLAG_INHERIT, 0));
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = write_end;
    si.hStdError = write_end;
    PROCESS_INFORMATION pi;
    fm_assert(CreateProcessW(nullptr, cmdline.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi));
    CloseHandle(write_end);
    CloseHandle(pi.hThread);
    return { .process = pi.hProcess, .read_end = read_end };
}

void finish_xfail_test(const xfail_test_process& p, StringView name)
{
    child_output out;
    char buf[512];
    DWORD size;
    while (ReadFile(p.read_end, buf, sizeof buf, &size, nullptr) && size)
        append(out, buf, size);
    CloseHandle(p.read_end);
    WaitForSingleObject(p.process, INFINITE);
    DWORD exit_code;
    fm_assert(GetExitCodeProcess(p.process, &exit_code));
    CloseHandle(p.process);
    // Exception codes are NTSTATUS values with the error or warning severity, which set the top bit.
    if (exit_code != 3 && !(exit_code & 0x80000000u))
        abort_with_child_output(name, out, "code", (long)exit_code);
}

#else

xfail_test_process start_xfail_test(StringView name)
{
    const Optional<String> path = Path::executableLocation();
    fm_assert(path);
    const String option = "--run-xfail="_s + name.exceptPrefix("test_"_s);
    const char* argv[4];
    u32 argc = 0;
    // qemu-user passes execve() to the host kernel, which can't run a guest binary.
    const char* const wrapper = std::getenv("FLOORMAT_EXECUTABLE_WRAPPER");
    const bool has_wrapper = wrapper && *wrapper;
    if (has_wrapper)
        argv[argc++] = wrapper;
    argv[argc++] = path->data();
    argv[argc++] = option.data();
    argv[argc] = nullptr;
    // The wrapper runs on the host, and the guest's LD_LIBRARY_PATH names guest libraries.
    Array<char*> env;
    if (has_wrapper)
    {
        u32 env_size = 0;
        while (environ[env_size])
            env_size++;
        env = Array<char*>{NoInit, env_size + 1};
        u32 n = 0;
        for (u32 i = 0; i < env_size; i++)
            if (!StringView{environ[i]}.hasPrefix("LD_LIBRARY_PATH="_s))
                env[n++] = environ[i];
        env[n] = nullptr;
    }
    int fds[2];
    fm_assert(pipe(fds) == 0);
    const pid_t pid = fork();
    fm_assert(pid != -1);
    if (pid == 0)
    {
        dup2(fds[1], STDOUT_FILENO);
        dup2(fds[1], STDERR_FILENO);
        close(fds[0]);
        close(fds[1]);
#ifdef __APPLE__
        // fork() copies the task exception ports, so a crash would reach the parent's debugger, such as CI's lldb.
        task_set_exception_ports(mach_task_self(), EXC_MASK_ALL, MACH_PORT_NULL, EXCEPTION_DEFAULT,
                                 THREAD_STATE_NONE);
#endif
        // A GL driver's threads may live in the parent, so the child may only make async-signal-safe calls.
        if (has_wrapper)
            environ = env.data();
        execvp(argv[0], const_cast<char* const*>(argv));
        std::_Exit(127);
    }
    close(fds[1]);
    return { .pid = pid, .read_end = fds[0] };
}

void finish_xfail_test(const xfail_test_process& p, StringView name)
{
    child_output out;
    char buf[512];
    for (;;)
    {
        const ssize_t size = read(p.read_end, buf, sizeof buf);
        if (size > 0)
            append(out, buf, (u32)size);
        else if (size == 0 || errno != EINTR)
            break;
    }
    close(p.read_end);
    int status;
    while (waitpid(p.pid, &status, 0) == -1)
        fm_assert(errno == EINTR);
    if (!WIFSIGNALED(status))
        abort_with_child_output(name, out, "status", WEXITSTATUS(status));
}

#endif

} // namespace floormat::Test
