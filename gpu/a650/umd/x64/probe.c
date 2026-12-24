#include <windows.h>
#include <stdio.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
static void mod(void *p){HMODULE m=0;char n[MAX_PATH]="?";if(GetModuleHandleExA(6,(LPCSTR)p,&m))GetModuleFileNameA(m,n,MAX_PATH);printf("   in %s\n",n);}
int main(int c,char**v){
 setvbuf(stdout,0,_IONBF,0); char d[MAX_PATH],p[MAX_PATH];GetModuleFileNameA(0,d,MAX_PATH);*strrchr(d,'\\')=0;
 snprintf(p,sizeof p,"%s\\adreno740_d3d11umd.dll",d);
 HMODULE h=LoadLibraryExA(p,0,LOAD_WITH_ALTERED_SEARCH_PATH);printf("umd load %p err %lu\n",(void*)h,h?0:GetLastError());
 if(h){void*f=(void*)GetProcAddress(h,"OpenAdapter10_2");printf("OpenAdapter10_2 %p\n",f);if(f)mod(f);}
 if(c<2)return 0;
 snprintf(p,sizeof p,"%s\\%s",d,v[1]);
 h=LoadLibraryExA(p,0,LOAD_WITH_ALTERED_SEARCH_PATH);printf("icd load %p err %lu\n",(void*)h,h?0:GetLastError());if(!h)return 1;
 PFN_vkGetInstanceProcAddr g=(PFN_vkGetInstanceProcAddr)(void*)GetProcAddress(h,"vk_icdGetInstanceProcAddr");
 PFN_vkCreateInstance ci=(PFN_vkCreateInstance)g(0,"vkCreateInstance");
 VkApplicationInfo a={VK_STRUCTURE_TYPE_APPLICATION_INFO};a.apiVersion=VK_API_VERSION_1_3;
 VkInstanceCreateInfo i={VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};i.pApplicationInfo=&a;VkInstance in;
 VkResult r=ci(&i,0,&in);printf("instance %d\n",r);if(r)return 1;
 PFN_vkEnumeratePhysicalDevices en=(PFN_vkEnumeratePhysicalDevices)g(in,"vkEnumeratePhysicalDevices");
 VkPhysicalDevice pd;uint32_t n=1;r=en(in,&n,&pd);printf("enum %d count %u\n",r,n);if(!n)return 1;
 PFN_vkGetPhysicalDeviceProperties gp=(PFN_vkGetPhysicalDeviceProperties)g(in,"vkGetPhysicalDeviceProperties");
 VkPhysicalDeviceProperties pr;gp(pd,&pr);printf("device %s api %u.%u\n",pr.deviceName,VK_API_VERSION_MAJOR(pr.apiVersion),VK_API_VERSION_MINOR(pr.apiVersion));
 float pri=1;VkDeviceQueueCreateInfo q={VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};q.queueCount=1;q.pQueuePriorities=&pri;
 VkDeviceCreateInfo dc={VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};dc.queueCreateInfoCount=1;dc.pQueueCreateInfos=&q;VkDevice dev;
 PFN_vkCreateDevice cd=(PFN_vkCreateDevice)g(in,"vkCreateDevice");r=cd(pd,&dc,0,&dev);printf("vkCreateDevice %d\n",r);
 if(!r){PFN_vkDestroyDevice dd=(PFN_vkDestroyDevice)g(in,"vkDestroyDevice");dd(dev,0);}
 ((PFN_vkDestroyInstance)g(in,"vkDestroyInstance"))(in,0);puts("done");return 0;}
