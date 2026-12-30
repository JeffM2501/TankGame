#include "core/CrashReport.h"

#include "core/Paths.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <stdexcept>
#include <system_error>
#include <thread>

#ifdef _WIN32
#include <windows.h>
// After windows.h:
#include <dbghelp.h>
#include <intrin.h>
#elif !defined(__EMSCRIPTEN__)
#include <execinfo.h>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace tg::crash
{

namespace
{

// Everything a crash needs is made ready by Install(): the heap, and most of
// the standard library, can't be trusted once something has gone wrong.
char g_heading[512];
char g_reason[512];
[[maybe_unused]] std::atomic<bool> g_crashing{false}; // (not in a browser)

void SetReason(const char* text)
{
    std::snprintf(g_reason, sizeof g_reason, "%s", text);
}

// For std::terminate and abort(): the exception on its way, if there is one.
void SetReasonFromException(const char* otherwise)
{
    const std::exception_ptr e = std::current_exception();
    if (!e)
    {
        SetReason(otherwise);
        return;
    }
    try
    {
        std::rethrow_exception(e);
    }
    catch (const std::exception& ex)
    {
        std::snprintf(g_reason, sizeof g_reason, "uncaught exception: %s", ex.what());
    }
    catch (...)
    {
        SetReason("uncaught exception (not a std::exception)");
    }
}

#ifdef _WIN32

constexpr DWORD CPP_EXCEPTION = 0xE06D7363;
constexpr DWORD OWN_EXCEPTION = 0xE0545443; // abort() and the like, which raise none
constexpr DWORD WRITE_TIMEOUT_MS = 20000;

char g_reportText[2048]; // the report's name in UTF-8
wchar_t g_reportFile[1024];
wchar_t g_dumpFile[1024];
HANDLE g_crashed = nullptr; // set by the crashing thread
HANDLE g_written = nullptr; // set by the writer thread
EXCEPTION_POINTERS* g_exception = nullptr;
DWORD g_thread = 0;

// dbghelp.dll is loaded ahead of time, and only on Windows' own path.
struct DbgHelp
{
    decltype(&::MiniDumpWriteDump) writeDump = nullptr;
    decltype(&::SymSetOptions) setOptions = nullptr;
    decltype(&::SymInitializeW) initialize = nullptr;
    decltype(&::StackWalk64) walk = nullptr;
    decltype(&::SymFunctionTableAccess64) functionTable = nullptr;
    decltype(&::SymGetModuleBase64) moduleBase = nullptr;
    decltype(&::SymFromAddr) fromAddress = nullptr;
    decltype(&::SymGetLineFromAddr64) line = nullptr;
} g_dbg;

void LoadDbgHelp()
{
    const HMODULE dll = LoadLibraryExW(L"dbghelp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll)
    {
        return;
    }
    const auto get = [&](auto& function, const char* name)
    {
        function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(
            reinterpret_cast<void*>(GetProcAddress(dll, name)));
    };
    get(g_dbg.writeDump, "MiniDumpWriteDump");
    get(g_dbg.setOptions, "SymSetOptions");
    get(g_dbg.initialize, "SymInitializeW");
    get(g_dbg.walk, "StackWalk64");
    get(g_dbg.functionTable, "SymFunctionTableAccess64");
    get(g_dbg.moduleBase, "SymGetModuleBase64");
    get(g_dbg.fromAddress, "SymFromAddr");
    get(g_dbg.line, "SymGetLineFromAddr64");
}

template <class... Args>
void Print(HANDLE file, const char* format, Args... args)
{
    char line[1400];
    const int n = std::snprintf(line, sizeof line, format, args...);
    DWORD written = 0;
    if (n > 0)
    {
        WriteFile(file, line, static_cast<DWORD>(std::min<std::size_t>(static_cast<std::size_t>(n), sizeof line - 1)),
                  &written, nullptr);
    }
}

// "client.exe+0x1a2b3", and the function and line where the .pdb is at hand.
void PrintAddress(HANDLE file, DWORD64 address, bool symbols)
{
    HMODULE module = nullptr;
    wchar_t path[MAX_PATH] = L"?";
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(address), &module))
    {
        GetModuleFileNameW(module, path, MAX_PATH);
    }
    const wchar_t* slash = std::wcsrchr(path, L'\\');
    Print(file, "  %ls+0x%llx", slash ? slash + 1 : path, address - reinterpret_cast<DWORD64>(module));
    if (symbols && g_dbg.fromAddress)
    {
        alignas(SYMBOL_INFO) char buffer[sizeof(SYMBOL_INFO) + 512] = {};
        auto* symbol = reinterpret_cast<SYMBOL_INFO*>(buffer);
        symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
        symbol->MaxNameLen = 511;
        DWORD64 offset = 0;
        if (g_dbg.fromAddress(GetCurrentProcess(), address, &offset, symbol))
        {
            Print(file, "  %s", symbol->Name);
        }
        IMAGEHLP_LINE64 line{};
        line.SizeOfStruct = sizeof line;
        DWORD column = 0;
        if (g_dbg.line && g_dbg.line(GetCurrentProcess(), address, &column, &line))
        {
            const char* name = std::strrchr(line.FileName, '\\');
            Print(file, " (%s:%lu)", name ? name + 1 : line.FileName, line.LineNumber);
        }
    }
    Print(file, "\r\n");
}

void WriteStack(HANDLE file)
{
    if (!g_dbg.walk || !g_dbg.initialize || !g_dbg.functionTable || !g_dbg.moduleBase)
    {
        return;
    }
    const HANDLE process = GetCurrentProcess();
    if (g_dbg.setOptions)
    {
        g_dbg.setOptions(SYMOPT_DEFERRED_LOADS | SYMOPT_UNDNAME | SYMOPT_LOAD_LINES | SYMOPT_FAIL_CRITICAL_ERRORS);
    }
    const bool symbols = g_dbg.initialize(process, nullptr, TRUE) != FALSE;
    const HANDLE thread = OpenThread(THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, g_thread);
    CONTEXT context = *g_exception->ContextRecord; // the walk changes it
    STACKFRAME64 frame{};
    frame.AddrPC = {context.Rip, 0, AddrModeFlat};
    frame.AddrFrame = {context.Rbp, 0, AddrModeFlat};
    frame.AddrStack = {context.Rsp, 0, AddrModeFlat};
    Print(file, "\r\nCall stack (newest first):\r\n");
    for (int i = 0; i < 64; ++i)
    {
        if (!g_dbg.walk(IMAGE_FILE_MACHINE_AMD64, process, thread, &frame, &context, nullptr, g_dbg.functionTable,
                        g_dbg.moduleBase, nullptr) ||
            frame.AddrPC.Offset == 0)
        {
            break;
        }
        PrintAddress(file, frame.AddrPC.Offset, symbols);
    }
    if (thread)
    {
        CloseHandle(thread);
    }
}

void WriteReport()
{
    const EXCEPTION_RECORD& e = *g_exception->ExceptionRecord;
    SYSTEMTIME now{};
    GetLocalTime(&now);
    const HANDLE file = CreateFileW(g_reportFile, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE)
    {
        Print(file, "%s\r\nCrashed %04d-%02d-%02d %02d:%02d:%02d: %s\r\n", g_heading, now.wYear, now.wMonth, now.wDay,
              now.wHour, now.wMinute, now.wSecond, g_reason);
        Print(file, "Code 0x%08lx, thread %lu, at\r\n", e.ExceptionCode, g_thread);
        PrintAddress(file, reinterpret_cast<DWORD64>(e.ExceptionAddress), false);
        FlushFileBuffers(file);
    }
    // The dump before the stack: walking it is likelier to go wrong. Stacks
    // and registers only, not the memory they point at: it is small, and holds little of the player's.
    if (g_dbg.writeDump)
    {
        const HANDLE dump =
            CreateFileW(g_dumpFile, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (dump != INVALID_HANDLE_VALUE)
        {
            MINIDUMP_EXCEPTION_INFORMATION info{g_thread, g_exception, FALSE};
            const auto type = static_cast<MINIDUMP_TYPE>(MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules);
            const BOOL ok =
                g_dbg.writeDump(GetCurrentProcess(), GetCurrentProcessId(), dump, type, &info, nullptr, nullptr);
            const DWORD why = GetLastError();
            CloseHandle(dump);
            if (!ok)
            {
                DeleteFileW(g_dumpFile);
                if (file != INVALID_HANDLE_VALUE)
                {
                    Print(file, "No minidump: error 0x%08lx\r\n", why);
                }
            }
        }
    }
    if (file != INVALID_HANDLE_VALUE)
    {
        WriteStack(file);
        CloseHandle(file);
        std::fprintf(stderr, "\nCrashed: %s\nA report was saved: %s\n", g_reason, g_reportText);
        std::fflush(stderr);
    }
}

// The report is written by a thread kept for it, so it works after a stack overflow too.
DWORD WINAPI Writer(void*)
{
    WaitForSingleObject(g_crashed, INFINITE);
    WriteReport();
    SetEvent(g_written);
    return 0;
}

// The text of a C++ exception from its raised form (nothing has caught it, so
// std::current_exception() doesn't have it): the thrown object, if one of the
// types it can be caught as is std::exception.
const char* WhatOf(const EXCEPTION_RECORD& e)
{
    if (e.NumberParameters < 4 || !e.ExceptionInformation[1] || !e.ExceptionInformation[2])
    {
        return nullptr;
    }
    struct Catchable
    {
        std::uint32_t flags;
        std::int32_t type; // offsets from the module's base
        std::int32_t memberOffset;
    };
    const auto base = static_cast<std::uintptr_t>(e.ExceptionInformation[3]);
    const auto* info = reinterpret_cast<const std::int32_t*>(e.ExceptionInformation[2]);
    const auto* types = reinterpret_cast<const std::int32_t*>(base + static_cast<std::uintptr_t>(info[3]));
    for (std::int32_t i = 0; i < types[0]; ++i)
    {
        const auto* c = reinterpret_cast<const Catchable*>(base + static_cast<std::uintptr_t>(types[1 + i]));
        // A type descriptor: two pointers, then the decorated name.
        const char* name =
            reinterpret_cast<const char*>(base + static_cast<std::uintptr_t>(c->type)) + 2 * sizeof(void*);
        if (std::strcmp(name, ".?AVexception@std@@") == 0)
        {
            const auto* object = reinterpret_cast<const char*>(e.ExceptionInformation[1]) + c->memberOffset;
            return reinterpret_cast<const std::exception*>(object)->what();
        }
    }
    return nullptr;
}

void Describe(const EXCEPTION_RECORD& e)
{
    switch (e.ExceptionCode)
    {
    case OWN_EXCEPTION:
        return; // said already
    case CPP_EXCEPTION:
    {
        const char* what = WhatOf(e);
        std::snprintf(g_reason, sizeof g_reason, "uncaught exception: %s", what ? what : "not a std::exception");
        return;
    }
    case EXCEPTION_ACCESS_VIOLATION:
    case EXCEPTION_IN_PAGE_ERROR:
        std::snprintf(g_reason, sizeof g_reason, "bad memory access (%s 0x%llx)",
                      e.ExceptionInformation[0] == 0   ? "reading"
                      : e.ExceptionInformation[0] == 1 ? "writing"
                                                       : "running",
                      static_cast<unsigned long long>(e.ExceptionInformation[1]));
        return;
    case EXCEPTION_STACK_OVERFLOW:
        return SetReason("stack overflow");
    case EXCEPTION_INT_DIVIDE_BY_ZERO:
        return SetReason("division by zero");
    case EXCEPTION_ILLEGAL_INSTRUCTION:
        return SetReason("illegal instruction");
    default:
        std::snprintf(g_reason, sizeof g_reason, "exception 0x%08lx", e.ExceptionCode);
    }
}

LONG WINAPI OnException(EXCEPTION_POINTERS* e)
{
    if (g_crashing.exchange(true))
    {
        if (GetCurrentThreadId() == g_thread)
        {
            TerminateProcess(GetCurrentProcess(), 3); // crashed while describing the crash
        }
        Sleep(INFINITE); // another thread's crash is being written
    }
    g_thread = GetCurrentThreadId();
    g_exception = e;
    Describe(*e->ExceptionRecord);
    SetEvent(g_crashed);
    WaitForSingleObject(g_written, WRITE_TIMEOUT_MS);
    TerminateProcess(GetCurrentProcess(), e->ExceptionRecord->ExceptionCode);
    return EXCEPTION_EXECUTE_HANDLER;
}

// For the ways to stop that raise no exception. g_reason is set.
[[noreturn]] void CrashHere()
{
    CONTEXT context{};
    RtlCaptureContext(&context);
    EXCEPTION_RECORD record{};
    record.ExceptionCode = OWN_EXCEPTION;
    record.ExceptionAddress = _ReturnAddress();
    EXCEPTION_POINTERS pointers{&record, &context};
    OnException(&pointers);
    std::_Exit(3);
}

void OnInvalidParameter(const wchar_t*, const wchar_t*, const wchar_t*, unsigned int, std::uintptr_t)
{
    SetReason("invalid argument to a C library function");
    CrashHere();
}

void OnPureCall()
{
    SetReason("pure virtual function called");
    CrashHere();
}

void OnAbort(int)
{
    // Threads other than the main one get here from std::terminate too.
    SetReasonFromException("abort() called");
    CrashHere();
}

[[noreturn]] void OnTerminate()
{
    SetReasonFromException("std::terminate called");
    CrashHere();
}

void InstallHandlers(const std::filesystem::path& base)
{
    const std::wstring report = base.wstring() + std::filesystem::path(REPORT_SUFFIX).wstring();
    const std::wstring dump = base.wstring() + std::filesystem::path(DUMP_SUFFIX).wstring();
    if (report.size() >= std::size(g_reportFile) || dump.size() >= std::size(g_dumpFile))
    {
        return;
    }
    std::copy_n(report.c_str(), report.size() + 1, g_reportFile);
    std::copy_n(dump.c_str(), dump.size() + 1, g_dumpFile);
    std::snprintf(g_reportText, sizeof g_reportText, "%s", PathText(report).c_str());
    LoadDbgHelp();
    g_crashed = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_written = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    const HANDLE writer =
        CreateThread(nullptr, 256 * 1024, Writer, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (!g_crashed || !g_written || !writer)
    {
        return;
    }
    CloseHandle(writer);
    ULONG reserve = 32 * 1024; // for the handler itself, after a stack overflow
    SetThreadStackGuarantee(&reserve);
    SetUnhandledExceptionFilter(OnException);
    std::set_terminate(OnTerminate);
    std::signal(SIGABRT, OnAbort);
    _set_abort_behavior(0, _CALL_REPORTFAULT | _WRITE_ABORT_MSG);
    _set_invalid_parameter_handler(OnInvalidParameter);
    _set_purecall_handler(OnPureCall);
}

#elif defined(__EMSCRIPTEN__)

// No signals or call stacks from inside a browser, whose own console has the
// stack: only the reason, for an exception nothing caught.
[[noreturn]] void OnTerminate()
{
    SetReasonFromException("std::terminate called");
    std::fprintf(stderr, "%s\nCrashed: %s\n", g_heading, g_reason);
    std::abort();
}

void InstallHandlers(const std::filesystem::path&)
{
    std::set_terminate(OnTerminate);
}

#else

char g_reportFile[4096];
alignas(16) char g_signalStack[128 * 1024]; // the main thread's own may be used up

void Write(int file, const char* text)
{
    [[maybe_unused]] const auto n = ::write(file, text, std::strlen(text));
}

// Only what is safe in a signal handler (backtrace() is, once it has been called).
void OnSignal(int signal, siginfo_t* info, void*)
{
    if (!g_crashing.exchange(true))
    {
        const char* name = signal == SIGSEGV  ? "bad memory access"
                           : signal == SIGBUS ? "bus error"
                           : signal == SIGFPE ? "arithmetic error (division by zero)"
                           : signal == SIGILL ? "illegal instruction"
                                              : "abort() called";
        const char* reason = g_reason[0] ? g_reason : name;
        const int file = ::open(g_reportFile, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (file >= 0)
        {
            Write(file, g_heading);
            Write(file, "\nCrashed: ");
            Write(file, reason);
            if (signal == SIGSEGV || signal == SIGBUS)
            {
                char address[] = " at 0x0000000000000000";
                auto value = reinterpret_cast<std::uintptr_t>(info->si_addr);
                for (std::size_t i = sizeof address - 2; value != 0; --i, value >>= 4)
                {
                    address[i] = "0123456789abcdef"[value & 15];
                }
                Write(file, address);
            }
            Write(file, "\n\nCall stack (newest first; addr2line -Cfe PROGRAM 0xOFFSET names a line):\n");
            void* frames[64];
            backtrace_symbols_fd(frames, backtrace(frames, 64), file);
            ::close(file);
            Write(STDERR_FILENO, "\nCrashed: ");
            Write(STDERR_FILENO, reason);
            Write(STDERR_FILENO, "\nA report was saved: ");
            Write(STDERR_FILENO, g_reportFile);
            Write(STDERR_FILENO, "\n");
        }
    }
    // The default then ends the program (and dumps core, where that is on).
    std::signal(signal, SIG_DFL);
    ::raise(signal);
}

[[noreturn]] void OnTerminate()
{
    SetReasonFromException("std::terminate called");
    std::abort();
}

void InstallHandlers(const std::filesystem::path& base)
{
    const std::string report = base.string() + REPORT_SUFFIX;
    if (report.size() >= sizeof g_reportFile)
    {
        return;
    }
    std::memcpy(g_reportFile, report.c_str(), report.size() + 1);
    void* frame[1];
    backtrace(frame, 1); // loads what it needs now, not in a handler
    stack_t stack{};
    stack.ss_sp = g_signalStack;
    stack.ss_size = sizeof g_signalStack;
    ::sigaltstack(&stack, nullptr);
    std::set_terminate(OnTerminate);
    struct sigaction action{};
    action.sa_sigaction = OnSignal;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    ::sigemptyset(&action.sa_mask);
    for (const int signal : {SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT})
    {
        ::sigaction(signal, &action, nullptr);
    }
}

#endif

volatile bool g_deeper = true; // always; volatile, so no compiler sees that Overflow() never ends

int Overflow(volatile int* from)
{
    volatile int here[256];
    here[0] = from ? from[0] + 1 : 0;
    return g_deeper ? Overflow(here) + here[0] : 0;
}

} // namespace

void Install(const std::filesystem::path& base, std::string_view heading)
{
    std::snprintf(g_heading, sizeof g_heading, "%.*s", static_cast<int>(heading.size()), heading.data());
    InstallHandlers(base);
}

std::optional<std::filesystem::path> NewestReport(const std::filesystem::path& dir, std::string_view appName)
{
    // Names sort by time (see core/Log.h).
    std::optional<std::filesystem::path> newest;
    std::error_code ec;
    const std::string prefix = std::string(appName) + "-";
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
    {
        const auto u8 = it->path().filename().u8string();
        const std::string name(u8.begin(), u8.end());
        if (name.starts_with(prefix) && name.ends_with(REPORT_SUFFIX) &&
            (!newest || it->path().filename() > newest->filename()))
        {
            newest = it->path();
        }
    }
    return newest;
}

void OnPurpose(std::string_view kind)
{
    if (kind == "access")
    {
        volatile int* volatile nowhere = nullptr;
        *nowhere = 1;
    }
    else if (kind == "throw")
    {
        throw std::runtime_error("a test crash");
    }
    else if (kind == "abort")
    {
        std::abort();
    }
    else if (kind == "overflow")
    {
        std::exit(Overflow(nullptr));
    }
    else if (kind == "thread")
    {
        std::thread(
            []
            {
                throw std::runtime_error("a test crash on a thread");
            })
            .join();
    }
}

} // namespace tg::crash
