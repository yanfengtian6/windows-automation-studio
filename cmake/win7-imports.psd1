@{
    # Reviewed import names are shared between x86 and x64; PE machine is checked separately.
    # References and scope of this list are recorded in docs/ROADMAP.md.
    'comctl32.dll' = 'InitCommonControlsEx'
    'gdi32.dll' = 'CreateFontW DeleteObject GetDeviceCaps'
    'ole32.dll' = 'CoCreateInstance CoInitializeEx CoUninitialize'
    'oleacc.dll' = 'AccessibleObjectFromWindow'
    # SysAllocString, SysFreeString, SysStringLen, VariantClear
    'oleaut32.dll' = '#2 #6 #7 #9'
    # Winsock 1 BSD socket exports plus WSAGetLastError, WSASetLastError, WSAStartup, WSACleanup.
    'ws2_32.dll' = '#1 #2 #3 #4 #6 #7 #8 #10 #13 #14 #16 #18 #19 #22 #23 #111 #112 #115 #116'
    'kernel32.dll' = @'
AcquireSRWLockExclusive AssignProcessToJobObject CancelIoEx CloseHandle CloseThreadpoolTimer
CloseThreadpoolWait CompareStringW ConnectNamedPipe CreateEventExW CreateEventW CreateFileMappingW
CreateFileW CreateJobObjectW CreateNamedPipeW CreateProcessW CreateSemaphoreExW CreateSymbolicLinkW
CreateThread CreateThreadpoolTimer CreateThreadpoolWait DecodePointer DeleteCriticalSection DuplicateHandle
EncodePointer EnterCriticalSection EnumSystemLocalesW ExitProcess ExitThread FindClose FindFirstFileExW
FindNextFileW FlsAlloc FlsFree FlsGetValue FlsSetValue FlushFileBuffers FlushProcessWriteBuffers
FormatMessageA FreeEnvironmentStringsW FreeLibrary FreeLibraryAndExitThread FreeLibraryWhenCallbackReturns
GetACP GetCommandLineA GetCommandLineW GetConsoleMode GetConsoleOutputCP GetCPInfo GetCurrentProcess
GetCurrentProcessId GetCurrentProcessorNumber GetCurrentThread GetCurrentThreadId GetDateFormatW
GetEnvironmentStringsW GetExitCodeProcess GetExitCodeThread GetFileInformationByHandleEx GetFileSizeEx
GetFileType GetLastError GetLocaleInfoEx GetLocaleInfoW GetModuleFileNameW GetModuleHandleExW GetModuleHandleW
GetNativeSystemInfo GetOEMCP GetOverlappedResult GetProcAddress GetProcessHeap GetStartupInfoW GetStdHandle
GetStringTypeW GetSystemInfo GetSystemTimeAsFileTime GetTempPathW GetTickCount64 GetTimeFormatW
GetUserDefaultLCID HeapAlloc HeapFree HeapQueryInformation HeapReAlloc HeapSize HeapValidate
InitializeCriticalSectionAndSpinCount InitializeCriticalSectionEx InitializeSListHead InitOnceExecuteOnce
InterlockedFlushSList InterlockedPushEntrySList IsDebuggerPresent IsProcessInJob IsProcessorFeaturePresent
IsThreadAFiber IsValidCodePage IsValidLocale LCMapStringW LeaveCriticalSection LoadLibraryExW LocalFree
MapViewOfFile MulDiv MultiByteToWideChar OpenFileMappingW OpenProcess OutputDebugStringW
QueryPerformanceCounter QueryPerformanceFrequency RaiseException RaiseFailFastException ReadConsoleW
ReadFile ReleaseSRWLockExclusive ResumeThread RtlCaptureContext RtlLookupFunctionEntry RtlPcToFileHeader
RtlUnwind RtlUnwindEx RtlVirtualUnwind SetConsoleCtrlHandler SetEnvironmentVariableW SetErrorMode
SetFileInformationByHandle SetFilePointerEx SetInformationJobObject SetLastError SetNamedPipeHandleState
SetStdHandle SetThreadpoolTimer SetThreadpoolWait SetUnhandledExceptionFilter Sleep SleepConditionVariableSRW
SwitchToThread TerminateJobObject TerminateProcess TlsAlloc TlsFree TlsGetValue TlsSetValue
TryAcquireSRWLockExclusive UnhandledExceptionFilter UnmapViewOfFile VirtualProtect VirtualQuery
WaitForSingleObject WaitForSingleObjectEx WaitForThreadpoolTimerCallbacks WaitNamedPipeW
WakeAllConditionVariable WakeConditionVariable WideCharToMultiByte WriteConsoleW WriteFile
InitializeProcThreadAttributeList DeleteProcThreadAttributeList UpdateProcThreadAttribute QueryInformationJobObject
'@
    'user32.dll' = @'
AdjustWindowRectEx AllowSetForegroundWindow AppendMenuW CheckRadioButton ClientToScreen CloseDesktop
CreateAcceleratorTableW CreateMenu CreatePopupMenu CreateWindowExW DefWindowProcW DestroyAcceleratorTable
DestroyMenu DestroyWindow DispatchMessageW EnumChildWindows EnumDisplayMonitors EnumWindows GetAncestor
GetAsyncKeyState GetClassNameW GetClientRect GetCursorPos GetDC GetDlgCtrlID GetDlgItem GetDlgItemTextW
GetDoubleClickTime GetForegroundWindow GetGUIThreadInfo GetMenu GetMenuItemID GetMessageW GetMonitorInfoW
GetSubMenu GetSysColorBrush GetSystemMetrics GetThreadDesktop GetUserObjectInformationW GetWindow
GetWindowLongPtrW GetWindowLongW GetWindowRect GetWindowThreadProcessId IsDlgButtonChecked IsWindowEnabled
IsWindowVisible KillTimer LoadCursorW MessageBoxW MonitorFromWindow MoveWindow OpenInputDesktop PostMessageW
PostQuitMessage RegisterClassW ReleaseDC ScreenToClient SendDlgItemMessageW SendInput SendMessageTimeoutW
SendMessageW SetForegroundWindow SetMenu SetTimer SetWindowLongPtrW SetWindowLongW SetWindowPos
SetWindowTextW ShowWindow TranslateAcceleratorW TranslateMessage UpdateWindow WaitForInputIdle WindowFromPoint
'@
}
