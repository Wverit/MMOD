// Does nothing: the "Inject a DLL" tests load it into the practice program and check it's there.
#include <windows.h>

extern "C" __declspec(dllexport) int mmod_test_dll_answer() { return 42; }

BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }
