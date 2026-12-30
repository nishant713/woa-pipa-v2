#include <windows.h>
#include <stdio.h>
int main(void){ const char *n[]={"adreno740_ogl.dll","adreno740_ogl_zink.dll","vulkan_a650_a64.dll"}; setvbuf(stdout,0,_IONBF,0);
 for(int i=0;i<3;i++){ HMODULE m=LoadLibraryA(n[i]); DWORD e=GetLastError(); char p[MAX_PATH]=""; if(m) GetModuleFileNameA(m,p,MAX_PATH); printf("%s %p err %lu %s\n",n[i],m,m?0:e,p);
  if(m&&i<2){ const char*f[]={"DrvValidateVersion","DrvSetCallbackProcs","DrvCreateContext","DrvDescribePixelFormat","DrvDescribeLayerPlane","DrvGetProcAddress","DrvSetPixelFormat","DrvSwapBuffers"}; for(int k=0;k<8;k++) if(!GetProcAddress(m,f[k])) printf("  missing %s\n",f[k]);
   BOOL (WINAPI*vv)(ULONG)=(void*)GetProcAddress(m,"DrvValidateVersion"); if(vv) printf("  validate(1000h) %d\n",vv(0x1000));
   int (WINAPI*dp)(HDC,int,UINT,void*)=(void*)GetProcAddress(m,"DrvDescribePixelFormat"); HDC dc=GetDC(0); if(dp){ PIXELFORMATDESCRIPTOR d; printf("  pixel formats %d\n",dp(dc,1,sizeof d,&d)); } } } return 0; }
