/*
 * pipavcam_setup.exe - add / remove the "pipa front camera" virtual camera (Claude, 14 Dec 2026).
 *   pipavcam_setup.exe            install (register C:\Windows\System32\pipavcam.dll + MFCreateVirtualCamera, system-wide)
 *   pipavcam_setup.exe remove     remove the virtual camera and unregister the DLL
 * Run as administrator.  Result: message box + C:\elish\pipavcam_setup.txt
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <stdio.h>

/* IMFVirtualCamera vtable (Windows SDK mfvirtualcamera.h): IUnknown(3) + IMFAttributes(30), then
 * AddDeviceSourceInfo, AddProperty, AddRegistryEntry, Start, Stop, Remove, GetMediaSource, ... */
struct IMFVirtualCameraV : public IMFAttributes {
   virtual HRESULT STDMETHODCALLTYPE AddDeviceSourceInfo(LPCWSTR) = 0;
   virtual HRESULT STDMETHODCALLTYPE AddProperty(const void *, ULONG, const BYTE *, ULONG) = 0;
   virtual HRESULT STDMETHODCALLTYPE AddRegistryEntry(LPCWSTR, LPCWSTR, DWORD, const BYTE *, ULONG) = 0;
   virtual HRESULT STDMETHODCALLTYPE Start(IMFAsyncCallback *) = 0;
   virtual HRESULT STDMETHODCALLTYPE Stop(void) = 0;
   virtual HRESULT STDMETHODCALLTYPE Remove(void) = 0;
   virtual HRESULT STDMETHODCALLTYPE GetMediaSource(IMFMediaSource **) = 0;
};
typedef HRESULT (WINAPI *PFN_MFCreateVirtualCamera)(int type, int lifetime, int access, LPCWSTR name, LPCWSTR sourceId,
                                                   const GUID *cats, ULONG ncats, IMFVirtualCameraV **out);

static FILE *g_out;
static char g_msg[2048];
static void P(const char *fmt, ...)
{
   va_list ap;
   char l[512];
   va_start(ap, fmt);
   vsnprintf(l, sizeof l, fmt, ap);
   va_end(ap);
   if (g_out) { fputs(l, g_out); fputc('\n', g_out); fflush(g_out); }
   strncat(g_msg, l, sizeof g_msg - strlen(g_msg) - 2);
   strcat(g_msg, "\n");
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
   (void)inst; (void)prev; (void)show;
   bool remove = cmd && strstr(cmd, "remove");
   CreateDirectoryA("C:\\elish", NULL);
   CreateDirectoryA("C:\\ProgramData\\pipacam", NULL);
   /* the Frame Server runs as LOCAL SERVICE: let every account write the camera log there */
   {
      STARTUPINFOA si = { sizeof si };
      PROCESS_INFORMATION pi;
      char cmdl[] = "icacls.exe C:\\ProgramData\\pipacam /grant *S-1-1-0:(OI)(CI)M *S-1-5-19:(OI)(CI)M /T /C /Q";
      si.dwFlags = STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
      if (CreateProcessA(NULL, cmdl, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
         WaitForSingleObject(pi.hProcess, 10000);
         CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
      }
   }
   g_out = fopen("C:\\elish\\pipavcam_setup.txt", "a");
   SYSTEMTIME t; GetLocalTime(&t);
   P("== pipavcam_setup %s %04u-%02u-%02u %02u:%02u:%02u", remove ? "remove" : "install", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);

   HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
   hr = MFStartup(MF_VERSION, MFSTARTUP_FULL);
   P("MFStartup 0x%08lx", hr);

   const wchar_t *dllPath = L"C:\\Windows\\System32\\pipavcam.dll";
   HMODULE dll = LoadLibraryW(dllPath);
   P("LoadLibrary pipavcam.dll -> %p (err %lu)", dll, dll ? 0 : GetLastError());
   if (dll && !remove) {
      HRESULT (WINAPI *reg)(void) = (HRESULT (WINAPI *)(void))GetProcAddress(dll, "DllRegisterServer");
      P("DllRegisterServer 0x%08lx", reg ? reg() : E_FAIL);
   }

   HMODULE sg = LoadLibraryW(L"mfsensorgroup.dll");
   PFN_MFCreateVirtualCamera create = sg ? (PFN_MFCreateVirtualCamera)GetProcAddress(sg, "MFCreateVirtualCamera") : NULL;
   P("mfsensorgroup %p MFCreateVirtualCamera %p", sg, create);
   if (create) {
      IMFVirtualCameraV *vc = NULL;
      /* SoftwareCameraSource, Lifetime_System, Access_AllUsers */
      hr = create(0, 1, 1, L"pipa front camera", L"{6E3B1C1A-7C1F-4B8C-9A51-50495041564D}", NULL, 0, &vc);
      P("MFCreateVirtualCamera 0x%08lx", hr);
      if (SUCCEEDED(hr) && vc) {
         if (remove) {
            hr = vc->Remove();
            P("Remove 0x%08lx", hr);
         } else {
            hr = vc->Start(NULL);
            P("Start 0x%08lx", hr);
            if (SUCCEEDED(hr)) P("OK: 'pipa front camera' should now be listed in the Camera app / Settings > Cameras.");
         }
         vc->Release();
      }
   }
   if (remove && dll) {
      HRESULT (WINAPI *unreg)(void) = (HRESULT (WINAPI *)(void))GetProcAddress(dll, "DllUnregisterServer");
      P("DllUnregisterServer 0x%08lx", unreg ? unreg() : E_FAIL);
   }
   MFShutdown();
   if (g_out) fclose(g_out);
   MessageBoxA(NULL, g_msg, "pipavcam setup", MB_OK);
   return 0;
}
