// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Linked into a test program by windows-stress.yml: when the program crashes, writes a dump of it into the directory
// that RELOCO_CRASH_DUMPS names. Windows can do that itself, but not for what Git Bash starts on GitHub's machines.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <dbghelp.h>

#include <cstdio>
#include <cwchar>

#if defined(_MSC_VER)
#pragma comment(lib, "dbghelp.lib")
#endif

namespace {

wchar_t path[MAX_PATH + 64];
EXCEPTION_POINTERS *crash;
DWORD crashed_thread;
HANDLE begin;
HANDLE done;
volatile LONG crashes;

// A thread of its own: the one that crashed may have no stack left.
DWORD WINAPI write_dump(void *) {
  (void)::WaitForSingleObject(begin, INFINITE);
  const EXCEPTION_RECORD &what = *crash->ExceptionRecord;
  const auto base = reinterpret_cast<ULONG_PTR>(::GetModuleHandleW(nullptr));
  std::fprintf(stderr, "crash 0x%08lx at %p, the program is at %p\n", what.ExceptionCode, what.ExceptionAddress,
               reinterpret_cast<void *>(base));
  std::fflush(stderr);
  const HANDLE file = ::CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file != INVALID_HANDLE_VALUE) {
    MINIDUMP_EXCEPTION_INFORMATION about{crashed_thread, crash, FALSE};
    const auto parts = static_cast<MINIDUMP_TYPE>(MiniDumpWithDataSegs | MiniDumpWithIndirectlyReferencedMemory |
                                                  MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules);
    const BOOL ok =
        ::MiniDumpWriteDump(::GetCurrentProcess(), ::GetCurrentProcessId(), file, parts, &about, nullptr, nullptr);
    std::fprintf(stderr, "dump %s, error 0x%08lx\n", ok ? "written" : "failed", ok ? 0UL : ::GetLastError());
    std::fflush(stderr);
    ::CloseHandle(file);
  }
  (void)::SetEvent(done);
  return 0;
}

LONG WINAPI on_crash(EXCEPTION_POINTERS *what) {
  if (::InterlockedIncrement(&crashes) != 1) {
    ::Sleep(INFINITE); // another thread crashed first: its dump has this one too
  }
  crash = what;
  crashed_thread = ::GetCurrentThreadId();
  (void)::SetEvent(begin);
  (void)::WaitForSingleObject(done, 120'000);
  return EXCEPTION_EXECUTE_HANDLER; // ends the program with the code of the exception
}

const bool installed = [] {
  wchar_t directory[MAX_PATH];
  const DWORD n = ::GetEnvironmentVariableW(L"RELOCO_CRASH_DUMPS", directory, MAX_PATH);
  if (n == 0 || n >= MAX_PATH) {
    return false;
  }
  (void)std::swprintf(path, MAX_PATH + 64, L"%ls\\%lu.dmp", directory, ::GetCurrentProcessId());
  begin = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
  done = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
  const HANDLE writer = ::CreateThread(nullptr, 0, write_dump, nullptr, 0, nullptr);
  if (begin == nullptr || done == nullptr || writer == nullptr) {
    return false;
  }
  (void)::CloseHandle(writer);
  (void)::SetUnhandledExceptionFilter(on_crash);
  return true;
}();

} // namespace
