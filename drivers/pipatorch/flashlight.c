// Flashlight.exe: each start switches the rear light on or off. Optional argument: off, or a current in mA (5-200). "status" prints.
#include <windows.h>
#include <stdlib.h>
#include <wchar.h>
int WINAPI wWinMain(HINSTANCE i, HINSTANCE p, LPWSTR cmd, int show)
{
    DWORD in = 0xFFFFFFFF, n = 0; struct { DWORD ma; BYTE r[8]; } o = {0}; WCHAR m[200];
    HANDLE h = CreateFileW(L"\\\\.\\PipaTorch", 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    BOOL status = !_wcsicmp(cmd, L"status"), ok; DWORD e;
    if (!_wcsicmp(cmd, L"off")) in = 0; else if (*cmd && !status) in = wcstoul(cmd, NULL, 10);
    ok = h != INVALID_HANDLE_VALUE && DeviceIoControl(h, 0x222000, status ? NULL : &in, status ? 0 : 4, &o, sizeof o, &n, NULL);
    e = ok ? 0 : GetLastError();
    if (status) {
        HANDLE f = GetStdHandle(STD_OUTPUT_HANDLE); char a[200];
        int l = wsprintfA(a, "err %u, %u mA, regs %02X %02X %02X %02X %02X %02X %02X %02X\r\n", e, o.ma, o.r[0], o.r[1], o.r[2], o.r[3], o.r[4], o.r[5], o.r[6], o.r[7]);
        WriteFile(f, a, l, &n, NULL);
    } else if (!ok) { wsprintfW(m, L"The flashlight did not answer (error %u).", e); MessageBoxW(NULL, m, L"Flashlight", MB_ICONWARNING); }
    return (int)e;
}
