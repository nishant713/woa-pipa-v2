/* pipa (Claude, 13 Dec 2026): what Edge's own ANGLE (libEGL/libGLESv2 from the Edge folder) makes of the
 * Adreno UMD.  Edge dies with Skia "backend_format.isValid()=0" for RGBA8 = its GL context has no usable
 * RGBA8 render format.  This prints EGL/GL strings, extensions, and whether RGBA8/BGRA8 framebuffers are
 * complete.  Output: C:\elish\angletest.txt.  Double-click; no admin needed. */
#include <windows.h>
#include <stdio.h>
#include <string.h>

typedef void *EGLDisplay; typedef void *EGLConfig; typedef void *EGLSurface; typedef void *EGLContext;
typedef int EGLint; typedef unsigned EGLBoolean; typedef unsigned EGLenum;
typedef unsigned GLenum; typedef unsigned GLuint; typedef int GLint; typedef int GLsizei;

#define EGL_PLATFORM_ANGLE_ANGLE 0x3202
#define EGL_PLATFORM_ANGLE_TYPE_ANGLE 0x3203
#define EGL_PLATFORM_ANGLE_TYPE_D3D11_ANGLE 0x3208
#define EGL_PLATFORM_ANGLE_DEVICE_TYPE_ANGLE 0x3209
#define EGL_PLATFORM_ANGLE_DEVICE_TYPE_HARDWARE_ANGLE 0x322A
#define EGL_NONE 0x3038
#define EGL_VENDOR 0x3053
#define EGL_VERSION 0x3054
#define EGL_EXTENSIONS 0x3055
#define EGL_RED_SIZE 0x3024
#define EGL_GREEN_SIZE 0x3023
#define EGL_BLUE_SIZE 0x3022
#define EGL_ALPHA_SIZE 0x3021
#define EGL_SURFACE_TYPE 0x3033
#define EGL_PBUFFER_BIT 0x0001
#define EGL_RENDERABLE_TYPE 0x3040
#define EGL_OPENGL_ES2_BIT 0x0004
#define EGL_WIDTH 0x3057
#define EGL_HEIGHT 0x3056
#define EGL_CONTEXT_CLIENT_VERSION 0x3098
#define EGL_CONTEXT_MINOR_VERSION 0x30FB
#define EGL_DEVICE_EXT 0x322C
#define EGL_D3D11_DEVICE_ANGLE 0x33A1

#define GL_VENDOR 0x1F00
#define GL_RENDERER 0x1F01
#define GL_VERSION 0x1F02
#define GL_EXTENSIONS 0x1F03
#define GL_SHADING_LANGUAGE_VERSION 0x8B8C
#define GL_TEXTURE_2D 0x0DE1
#define GL_RGBA 0x1908
#define GL_RGBA8 0x8058
#define GL_BGRA_EXT 0x80E1
#define GL_BGRA8_EXT 0x93A1
#define GL_UNSIGNED_BYTE 0x1401
#define GL_FRAMEBUFFER 0x8D40
#define GL_RENDERBUFFER 0x8D41
#define GL_COLOR_ATTACHMENT0 0x8CE0
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#define GL_MAX_TEXTURE_SIZE 0x0D33
#define GL_MAX_RENDERBUFFER_SIZE 0x84E8
#define GL_NUM_EXTENSIONS 0x821D

static FILE *o;
#define P(...) do { fprintf(o, __VA_ARGS__); fflush(o); } while (0)

static EGLDisplay (WINAPI *p_eglGetPlatformDisplayEXT)(EGLenum, void *, const EGLint *);
static EGLBoolean (WINAPI *p_eglInitialize)(EGLDisplay, EGLint *, EGLint *);
static const char *(WINAPI *p_eglQueryString)(EGLDisplay, EGLint);
static EGLint (WINAPI *p_eglGetError)(void);
static EGLBoolean (WINAPI *p_eglChooseConfig)(EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *);
static EGLSurface (WINAPI *p_eglCreatePbufferSurface)(EGLDisplay, EGLConfig, const EGLint *);
static EGLContext (WINAPI *p_eglCreateContext)(EGLDisplay, EGLConfig, EGLContext, const EGLint *);
static EGLBoolean (WINAPI *p_eglMakeCurrent)(EGLDisplay, EGLSurface, EGLSurface, EGLContext);
static EGLBoolean (WINAPI *p_eglQueryDisplayAttribEXT)(EGLDisplay, EGLint, void **);
static EGLBoolean (WINAPI *p_eglQueryDeviceAttribEXT)(void *, EGLint, void **);
static const unsigned char *(WINAPI *p_glGetString)(GLenum);
static const unsigned char *(WINAPI *p_glGetStringi)(GLenum, GLuint);
static void (WINAPI *p_glGetIntegerv)(GLenum, GLint *);
static GLenum (WINAPI *p_glGetError)(void);
static void (WINAPI *p_glGenTextures)(GLsizei, GLuint *);
static void (WINAPI *p_glBindTexture)(GLenum, GLuint);
static void (WINAPI *p_glTexImage2D)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *);
static void (WINAPI *p_glTexStorage2D)(GLenum, GLsizei, GLenum, GLsizei, GLsizei);
static void (WINAPI *p_glGenFramebuffers)(GLsizei, GLuint *);
static void (WINAPI *p_glBindFramebuffer)(GLenum, GLuint);
static void (WINAPI *p_glFramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint);
static GLenum (WINAPI *p_glCheckFramebufferStatus)(GLenum);
static void (WINAPI *p_glGenRenderbuffers)(GLsizei, GLuint *);
static void (WINAPI *p_glBindRenderbuffer)(GLenum, GLuint);
static void (WINAPI *p_glRenderbufferStorage)(GLenum, GLenum, GLsizei, GLsizei);
static void (WINAPI *p_glFramebufferRenderbuffer)(GLenum, GLenum, GLenum, GLuint);
static void (WINAPI *p_glClearColor)(float, float, float, float);
static void (WINAPI *p_glClear)(unsigned);
static void (WINAPI *p_glReadPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *);
static void (WINAPI *p_glFinish)(void);

static void fbtest(const char *what, int storage, GLenum ifmt, GLenum fmt)
{
   GLuint t = 0, fb = 0;
   while (p_glGetError()) {}
   p_glGenTextures(1, &t); p_glBindTexture(GL_TEXTURE_2D, t);
   if (storage && p_glTexStorage2D) p_glTexStorage2D(GL_TEXTURE_2D, 1, ifmt, 64, 64);
   else p_glTexImage2D(GL_TEXTURE_2D, 0, ifmt, 64, 64, 0, fmt, GL_UNSIGNED_BYTE, NULL);
   GLenum e1 = p_glGetError();
   p_glGenFramebuffers(1, &fb); p_glBindFramebuffer(GL_FRAMEBUFFER, fb);
   p_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0);
   GLenum st = p_glCheckFramebufferStatus(GL_FRAMEBUFFER);
   unsigned px = 0;
   if (st == GL_FRAMEBUFFER_COMPLETE) {
      p_glClearColor(0.25f, 0.5f, 0.75f, 1.0f); p_glClear(0x4000);
      p_glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &px); p_glFinish();
   }
   P("  %-34s teximage err 0x%x  fbo 0x%x %s  pixel %08x  glerr 0x%x\n", what, e1, st,
     st == GL_FRAMEBUFFER_COMPLETE ? "COMPLETE" : "INCOMPLETE", px, p_glGetError());
   p_glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

static int run(const char *dir, int ver)
{
   char p[MAX_PATH * 2];
   SetDllDirectoryA(dir);
   snprintf(p, sizeof p, "%s\\libEGL.dll", dir);
   HMODULE egl = LoadLibraryA(p);
   snprintf(p, sizeof p, "%s\\libGLESv2.dll", dir);
   HMODULE gl = LoadLibraryA(p);
   P("libEGL %p libGLESv2 %p (err %lu)\n", egl, gl, GetLastError());
   if (!egl || !gl) return 1;
   void *(WINAPI *gpa)(const char *) = (void *(WINAPI *)(const char *))GetProcAddress(egl, "eglGetProcAddress");
#define L(n) do { *(void **)&p_##n = (void *)GetProcAddress(egl, #n); if (!p_##n) *(void **)&p_##n = (void *)GetProcAddress(gl, #n); if (!p_##n && gpa) *(void **)&p_##n = gpa(#n); } while (0)
   L(eglGetPlatformDisplayEXT); L(eglInitialize); L(eglQueryString); L(eglGetError); L(eglChooseConfig);
   L(eglCreatePbufferSurface); L(eglCreateContext); L(eglMakeCurrent); L(eglQueryDisplayAttribEXT); L(eglQueryDeviceAttribEXT);
   L(glGetString); L(glGetStringi); L(glGetIntegerv); L(glGetError); L(glGenTextures); L(glBindTexture); L(glTexImage2D);
   L(glTexStorage2D); L(glGenFramebuffers); L(glBindFramebuffer); L(glFramebufferTexture2D); L(glCheckFramebufferStatus);
   L(glGenRenderbuffers); L(glBindRenderbuffer); L(glRenderbufferStorage); L(glFramebufferRenderbuffer);
   L(glClearColor); L(glClear); L(glReadPixels); L(glFinish);
   if (!p_eglGetPlatformDisplayEXT) { P("no eglGetPlatformDisplayEXT\n"); return 1; }

   EGLint da[] = { EGL_PLATFORM_ANGLE_TYPE_ANGLE, EGL_PLATFORM_ANGLE_TYPE_D3D11_ANGLE,
                   EGL_PLATFORM_ANGLE_DEVICE_TYPE_ANGLE, EGL_PLATFORM_ANGLE_DEVICE_TYPE_HARDWARE_ANGLE, EGL_NONE };
   EGLDisplay d = p_eglGetPlatformDisplayEXT(EGL_PLATFORM_ANGLE_ANGLE, (void *)0 /* EGL_DEFAULT_DISPLAY */, da);
   EGLint maj = 0, min = 0;
   EGLBoolean ok = d ? p_eglInitialize(d, &maj, &min) : 0;
   P("eglInitialize(D3D11 hardware) = %u, EGL %d.%d, eglGetError 0x%x\n", ok, maj, min, p_eglGetError());
   if (!ok) return 1;
   P("EGL_VENDOR  : %s\nEGL_VERSION : %s\nEGL_EXTENSIONS: %s\n", p_eglQueryString(d, EGL_VENDOR),
     p_eglQueryString(d, EGL_VERSION), p_eglQueryString(d, EGL_EXTENSIONS));
   EGLint ca[] = { EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
                   EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_NONE };
   EGLConfig cfg = 0; EGLint n = 0;
   ok = p_eglChooseConfig(d, ca, &cfg, 1, &n);
   P("eglChooseConfig = %u n %d err 0x%x\n", ok, n, p_eglGetError());
   if (!n) return 1;
   EGLint sa[] = { EGL_WIDTH, 64, EGL_HEIGHT, 64, EGL_NONE };
   EGLSurface s = p_eglCreatePbufferSurface(d, cfg, sa);
   P("pbuffer %p err 0x%x\n", s, p_eglGetError());
   for (int v = ver; v >= 2; v--) {
      EGLint xa[] = { EGL_CONTEXT_CLIENT_VERSION, v, EGL_NONE };
      EGLContext c = p_eglCreateContext(d, cfg, 0, xa);
      P("\n== eglCreateContext(ES %d) = %p err 0x%x\n", v, c, p_eglGetError());
      if (!c) continue;
      ok = p_eglMakeCurrent(d, s, s, c);
      P("eglMakeCurrent = %u err 0x%x\n", ok, p_eglGetError());
      if (!ok) continue;
      P("GL_VENDOR   : %s\nGL_RENDERER : %s\nGL_VERSION  : %s\nGLSL        : %s\n", p_glGetString(GL_VENDOR),
        p_glGetString(GL_RENDERER), p_glGetString(GL_VERSION), p_glGetString(GL_SHADING_LANGUAGE_VERSION));
      GLint mt = 0, mr = 0, ne = 0;
      p_glGetIntegerv(GL_MAX_TEXTURE_SIZE, &mt); p_glGetIntegerv(GL_MAX_RENDERBUFFER_SIZE, &mr);
      P("max texture %d, max renderbuffer %d\n", mt, mr);
      const char *ext = (const char *)p_glGetString(GL_EXTENSIONS);
      P("GL_EXTENSIONS: %s\n", ext ? ext : "(null)");
      fbtest("RGBA8 TexImage2D(RGBA)", 0, GL_RGBA, GL_RGBA);
      fbtest("RGBA8 TexStorage2D(RGBA8)", 1, GL_RGBA8, GL_RGBA);
      fbtest("BGRA TexImage2D(BGRA_EXT)", 0, GL_BGRA_EXT, GL_BGRA_EXT);
      fbtest("BGRA8 TexStorage2D(BGRA8_EXT)", 1, GL_BGRA8_EXT, GL_BGRA_EXT);
      if (p_eglQueryDisplayAttribEXT && p_eglQueryDeviceAttribEXT) {
         void *dev = 0, *d3d = 0;
         if (p_eglQueryDisplayAttribEXT(d, EGL_DEVICE_EXT, &dev) && p_eglQueryDeviceAttribEXT(dev, EGL_D3D11_DEVICE_ANGLE, &d3d))
            P("ANGLE D3D11 device %p\n", d3d);
      }
      p_eglMakeCurrent(d, 0, 0, 0);
   }
   return 0;
}

static void find_gles(const char *d, int depth, char *out)
{
   char pat[MAX_PATH * 2]; WIN32_FIND_DATAA fd;
   snprintf(pat, sizeof pat, "%s\\libGLESv2.dll", d);
   if (GetFileAttributesA(pat) != INVALID_FILE_ATTRIBUTES) {
      P("  found %s\n", pat);
      if (!out[0] || strstr(d, "\\Edge\\") ) strcpy(out, d);   /* prefer the Edge browser folder */
   }
   if (depth >= 4) return;
   snprintf(pat, sizeof pat, "%s\\*", d);
   HANDLE h = FindFirstFileA(pat, &fd);
   if (h == INVALID_HANDLE_VALUE) return;
   do {
      if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == '.') continue;
      if (depth == 0 && _strnicmp(fd.cFileName, "Edge", 4)) continue;   /* only Microsoft\Edge* */
      char sub[MAX_PATH * 2]; snprintf(sub, sizeof sub, "%s\\%s", d, fd.cFileName);
      if (depth == 2) P("  dir %s\n", sub);
      find_gles(sub, depth + 1, out);
   } while (FindNextFileA(h, &fd));
   FindClose(h);
}

int main(void)
{
   SetEnvironmentVariableA("ELISH_UMD", "1");
   SetEnvironmentVariableA("ELISH_TRACE", "1");
   CreateDirectoryA("C:\\elish", NULL);
   o = fopen("C:\\elish\\angletest.txt", "w");
   if (!o) return 2;
   SYSTEMTIME st; GetLocalTime(&st);
   P("angletest %04u-%02u-%02u %02u:%02u:%02u\n", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
   /* find libGLESv2.dll: Edge, then EdgeWebView / EdgeCore (Program Files and Program Files (x86)), max depth 3 */
   char dir[MAX_PATH] = "";
   const char *roots[] = { "C:\\Program Files (x86)\\Microsoft", "C:\\Program Files\\Microsoft" };
   for (int r = 0; r < 2 && !dir[0]; r++) find_gles(roots[r], 0, dir);
   if (!dir[0]) { P("no libGLESv2.dll found under Program Files\\Microsoft\n"); fclose(o);
      MessageBoxA(NULL, "No libGLESv2.dll found - see C:\\elish\\angletest.txt", "angletest", MB_OK); return 1; }
   P("ANGLE from %s\n", dir);
   run(dir, 3);
   P("\nRESULT: DONE\n");
   fclose(o);
   MessageBoxA(NULL, "Done - result in C:\\elish\\angletest.txt", "angletest", MB_OK);
   return 0;
}
