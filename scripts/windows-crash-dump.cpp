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

wchar_t path[MAX_PATH + 64]; // not on the stack, of which there may be little left

LONG WINAPI write_dump(EXCEPTION_POINTERS *what) {
  const HANDLE file = ::CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file != INVALID_HANDLE_VALUE) {
    MINIDUMP_EXCEPTION_INFORMATION about{::GetCurrentThreadId(), what, FALSE};
    const auto parts = static_cast<MINIDUMP_TYPE>(MiniDumpWithDataSegs | MiniDumpWithIndirectlyReferencedMemory |
                                                  MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules);
    const BOOL ok =
        ::MiniDumpWriteDump(::GetCurrentProcess(), ::GetCurrentProcessId(), file, parts, &about, nullptr, nullptr);
    ::CloseHandle(file);
    std::fprintf(stderr, "crash 0x%08lx, dump %s\n", what->ExceptionRecord->ExceptionCode, ok ? "written" : "failed");
    std::fflush(stderr);
  }
  return EXCEPTION_EXECUTE_HANDLER; // ends the program with the code of the exception
}

const bool installed = [] {
  wchar_t directory[MAX_PATH];
  const DWORD n = ::GetEnvironmentVariableW(L"RELOCO_CRASH_DUMPS", directory, MAX_PATH);
  if (n == 0 || n >= MAX_PATH) {
    return false;
  }
  (void)std::swprintf(path, MAX_PATH + 64, L"%ls\\%lu.dmp", directory, ::GetCurrentProcessId());
  (void)::SetUnhandledExceptionFilter(write_dump);
  return true;
}();

} // namespace
