/* Observe first-chance memory faults in the fixed PE32 test. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <stdint.h>
#include <stdio.h>

static const char fixture[] =
    "original-case\\corpus\\windows-eh\\msvc\\vs2019\\x86\\native\\no-gs\\o0\\"
    "windows-seh-tests\\xcpt4-msvc-x86-native-no-gs-o0.exe";

int main(void) {
  STARTUPINFOA startup = {0};
  PROCESS_INFORMATION process = {0};
  startup.cb = sizeof(startup);
  startup.dwFlags = STARTF_USESTDHANDLES;
  startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  startup.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
  startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
  if (!CreateProcessA(fixture, NULL, NULL, NULL, TRUE, DEBUG_ONLY_THIS_PROCESS,
                      NULL, NULL, &startup, &process)) {
    fprintf(stderr, "CreateProcess failed (%lu)\n", GetLastError());
    return 1;
  }
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  uintptr_t image = 0;
  DWORD result = 1;
  int loader_break = 0, wow64_break = 0;
  for (;;) {
    DEBUG_EVENT event;
    if (!WaitForDebugEvent(&event, 60000)) {
      fprintf(stderr, "WaitForDebugEvent failed (%lu)\n", GetLastError());
      return 1;
    }
    DWORD disposition = DBG_CONTINUE;
    switch (event.dwDebugEventCode) {
    case CREATE_PROCESS_DEBUG_EVENT:
      image = (uintptr_t)event.u.CreateProcessInfo.lpBaseOfImage;
      if (event.u.CreateProcessInfo.hFile)
        CloseHandle(event.u.CreateProcessInfo.hFile);
      break;
    case LOAD_DLL_DEBUG_EVENT:
      if (event.u.LoadDll.hFile)
        CloseHandle(event.u.LoadDll.hFile);
      break;
    case EXCEPTION_DEBUG_EVENT: {
      const EXCEPTION_DEBUG_INFO *info = &event.u.Exception;
      const EXCEPTION_RECORD *record = &info->ExceptionRecord;
      uintptr_t address = (uintptr_t)record->ExceptionAddress;
      int in_image = image && address >= image && address - image < 0xe000;
      disposition = DBG_EXCEPTION_NOT_HANDLED;
      /* Only consume the initial debugger notification of each loader. */
      if (!in_image && info->dwFirstChance) {
        if (record->ExceptionCode == EXCEPTION_BREAKPOINT && !loader_break) {
          loader_break = 1;
          disposition = DBG_CONTINUE;
        } else if (record->ExceptionCode == 0x4000001f && !wow64_break) {
          wow64_break = 1;
          disposition = DBG_CONTINUE;
        }
      }
      if (in_image && record->ExceptionCode == EXCEPTION_ACCESS_VIOLATION) {
        uintptr_t rva = address - image;
        if ((0x4650 <= rva && rva < 0x473b) ||
            (0x58d0 <= rva && rva < 0x59a0) || rva == 0x5c45 ||
            rva == 0x5f1a) {
          if (record->NumberParameters < 2)
            return 1;
          fprintf(stderr, "XCPT4_FAULT %lx %lu %lu %d\n", (unsigned long)rva,
                  info->dwFirstChance, (unsigned long)record->ExceptionInformation[0],
                  record->ExceptionInformation[1] == 0);
        }
      }
      break;
    }
    case EXIT_PROCESS_DEBUG_EVENT:
      result = event.u.ExitProcess.dwExitCode;
      break;
    }
    if (!ContinueDebugEvent(event.dwProcessId, event.dwThreadId, disposition)) {
      fprintf(stderr, "ContinueDebugEvent failed (%lu)\n", GetLastError());
      return 1;
    }
    if (event.dwDebugEventCode == EXIT_PROCESS_DEBUG_EVENT)
      return (int)result;
  }
}
