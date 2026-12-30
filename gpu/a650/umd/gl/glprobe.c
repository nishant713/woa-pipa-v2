// glprobe: OpenGL check for pipa. glprobe [seconds] -> renderer strings, pixel check, fps.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#define GL_VERTEX_SHADER 0x8B31
#define GL_FRAGMENT_SHADER 0x8B30
#define GL_COMPILE_STATUS 0x8B81
#define GL_LINK_STATUS 0x8B82
typedef HGLRC (WINAPI *PCCA)(HDC, HGLRC, const int *);
typedef BOOL (WINAPI *PSI)(int);
typedef GLuint (APIENTRY *PCS)(GLenum); typedef void (APIENTRY *PSS)(GLuint, GLsizei, const char *const *, const GLint *);
typedef void (APIENTRY *PV1)(GLuint); typedef void (APIENTRY *PIV)(GLuint, GLenum, GLint *);
typedef GLuint (APIENTRY *PCP)(void); typedef void (APIENTRY *PAT)(GLuint, GLuint); typedef GLint (APIENTRY *PUL)(GLuint, const char *);
typedef void (APIENTRY *PU1)(GLint, GLfloat); typedef void (APIENTRY *PGV)(GLsizei, GLuint *);
#define G(t, n) t n = (t)(void *)wglGetProcAddress(#n); if (!n) { printf("missing " #n "\n"); return 5; }
static LRESULT CALLBACK wp(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcW(h, m, w, l); }
static void who(const char *n) { HMODULE m = GetModuleHandleA(n); char p[MAX_PATH]; if (m && GetModuleFileNameA(m, p, MAX_PATH)) printf("  loaded %s\n", p); }
int main(int c, char **v)
{
    int secs = c > 1 ? atoi(v[1]) : 4; setvbuf(stdout, 0, _IONBF, 0);
    printf("glprobe %d-bit\n", (int)sizeof(void *) * 8);
    WNDCLASSW wc = { CS_OWNDC, wp, 0, 0, GetModuleHandleW(0), 0, LoadCursor(0, IDC_ARROW), 0, 0, L"glprobe" }; RegisterClassW(&wc);
    HWND h = CreateWindowExW(WS_EX_TOPMOST, L"glprobe", L"glprobe", WS_POPUP | WS_VISIBLE, 100, 100, 800, 600, 0, 0, wc.hInstance, 0);
    HDC dc = GetDC(h);
    PIXELFORMATDESCRIPTOR p = { sizeof(p), 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER, PFD_TYPE_RGBA, 32 };
    p.cDepthBits = 24; int pf = ChoosePixelFormat(dc, &p); DescribePixelFormat(dc, pf, sizeof(p), &p);
    printf("pixel format %d flags %08lX (generic %d)\n", pf, p.dwFlags, !!(p.dwFlags & PFD_GENERIC_FORMAT));
    if (!SetPixelFormat(dc, pf, &p)) { printf("SetPixelFormat err %lu\n", GetLastError()); return 1; }
    HGLRC rc = wglCreateContext(dc); if (!rc || !wglMakeCurrent(dc, rc)) { printf("context err %lu\n", GetLastError()); return 2; }
    printf("legacy: %s | %s | %s\n", glGetString(GL_VENDOR), glGetString(GL_RENDERER), glGetString(GL_VERSION));
    who("adreno740_ogl.dll"); who("adreno740_ogl_x86.dll"); who("adreno740_ogl_zink.dll"); who("adreno740_ogl_zink_x64.dll"); who("adreno740_ogl_zink_x86.dll");
    who("vulkan_a650_a64.dll"); who("vulkan_freedreno_x64.dll"); who("vulkan_freedreno_x86.dll");
    if (strstr((const char *)glGetString(GL_RENDERER), "GDI")) { printf("FAIL software renderer\n"); return 3; }
    PCCA wglCreateContextAttribsARB = (PCCA)(void *)wglGetProcAddress("wglCreateContextAttribsARB");
    if (wglCreateContextAttribsARB) {
        int at[] = { 0x2091, 4, 0x2092, 6, 0x9126, 1, 0 }; HGLRC r2 = wglCreateContextAttribsARB(dc, 0, at);
        if (r2) { wglMakeCurrent(dc, r2); wglDeleteContext(rc); rc = r2; printf("core 4.6: %s\n", glGetString(GL_VERSION)); } else printf("core 4.6 refused\n");
    }
    PSI wglSwapIntervalEXT = (PSI)(void *)wglGetProcAddress("wglSwapIntervalEXT");
    G(PCS, glCreateShader) G(PSS, glShaderSource) G(PV1, glCompileShader) G(PIV, glGetShaderiv) G(PCP, glCreateProgram) G(PAT, glAttachShader)
    G(PV1, glLinkProgram) G(PIV, glGetProgramiv) G(PV1, glUseProgram) G(PUL, glGetUniformLocation) G(PU1, glUniform1f) G(PGV, glGenVertexArrays) G(PV1, glBindVertexArray)
    const char *vs = "#version 430 core\nuniform float a;const vec2 p[3]=vec2[3](vec2(0,.8),vec2(-.8,-.6),vec2(.8,-.6));void main(){mat2 r=mat2(cos(a),-sin(a),sin(a),cos(a));gl_Position=vec4(r*p[gl_VertexID],0,1);}";
    const char *fs = "#version 430 core\nout vec4 o;void main(){o=vec4(1,.5,0,1);}";
    GLuint s1 = glCreateShader(GL_VERTEX_SHADER), s2 = glCreateShader(GL_FRAGMENT_SHADER), pr = glCreateProgram(), va; GLint ok;
    glShaderSource(s1, 1, &vs, 0); glCompileShader(s1); glGetShaderiv(s1, GL_COMPILE_STATUS, &ok); printf("vs %d ", ok);
    glShaderSource(s2, 1, &fs, 0); glCompileShader(s2); glGetShaderiv(s2, GL_COMPILE_STATUS, &ok); printf("fs %d ", ok);
    glAttachShader(pr, s1); glAttachShader(pr, s2); glLinkProgram(pr); glGetProgramiv(pr, GL_LINK_STATUS, &ok); printf("link %d\n", ok);
    glUseProgram(pr); GLint ua = glGetUniformLocation(pr, "a"); glGenVertexArrays(1, &va); glBindVertexArray(va); glViewport(0, 0, 800, 600);
    LARGE_INTEGER f, t0, t; QueryPerformanceFrequency(&f); int bad = 0;
    for (int pass = 0; pass < 2; pass++) {
        if (wglSwapIntervalEXT) wglSwapIntervalEXT(pass == 0);
        unsigned n = 0; double e = 0; QueryPerformanceCounter(&t0);
        do {
            MSG m; while (PeekMessageW(&m, 0, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
            glClearColor(0, 0, 1, 1); glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT); glUniform1f(ua, (float)e); glDrawArrays(GL_TRIANGLES, 0, 3);
            if (n % 60 == 0) { unsigned char a[4] = {0}, b[4] = {0}; glReadPixels(400, 300, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, a); glReadPixels(2, 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, b);
                if (n == 0) printf("centre %d,%d,%d corner %d,%d,%d\n", a[0], a[1], a[2], b[0], b[1], b[2]);
                if (a[0] < 250 || a[1] < 125 || a[1] > 130 || a[2] || b[0] || b[2] < 250) bad++; }
            if (!SwapBuffers(dc)) { printf("SwapBuffers err %lu\n", GetLastError()); bad++; break; }
            n++; QueryPerformanceCounter(&t); e = (double)(t.QuadPart - t0.QuadPart) / f.QuadPart;
        } while (e < secs);
        printf("%s: %u frames %.1f fps, gl error %x\n", pass ? "no vsync" : "vsync", n, n / e, glGetError());
    }
    wglMakeCurrent(0, 0); wglDeleteContext(rc); printf("%s\n", bad ? "FAIL pixels" : "PASS"); return bad ? 4 : 0;
}
