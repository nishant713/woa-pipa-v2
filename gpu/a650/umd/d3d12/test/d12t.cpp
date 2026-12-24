#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <d3dcompiler.h>
#include <psapi.h>
#include <stdio.h>
#define CK(x) do{ HRESULT h_=(x); printf("%s -> 0x%08lx\n", #x, (unsigned long)h_); if(FAILED(h_)) { if(dev) printf("removed reason 0x%08lx\n",(unsigned long)dev->GetDeviceRemovedReason()); ExitProcess(2);} }while(0)
static ID3D12Device *dev; static ID3D12CommandQueue *q; static ID3D12Fence *fen; static HANDLE ev; static UINT64 val;
static void wait(){ q->Signal(fen,++val); fen->SetEventOnCompletion(val,ev); if(WaitForSingleObject(ev,8000)){ printf("GPU WAIT TIMEOUT removed=0x%08lx\n",(unsigned long)dev->GetDeviceRemovedReason()); ExitProcess(3);} }
static void barrier(ID3D12GraphicsCommandList*c, ID3D12Resource*r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b){ D3D12_RESOURCE_BARRIER x={}; x.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; x.Transition.pResource=r; x.Transition.Subresource=0; x.Transition.StateBefore=a; x.Transition.StateAfter=b; c->ResourceBarrier(1,&x); }
static const char *HL="float4 vs(uint i:SV_VertexID):SV_Position{float2 p[3]={float2(0,.8),float2(.8,-.8),float2(-.8,-.8)};return float4(p[i],0,1);} float4 ps():SV_Target{return float4(0,1,0,1);}";
static LRESULT CALLBACK wp(HWND h,UINT m,WPARAM w,LPARAM l){ return DefWindowProcA(h,m,w,l); }
int main(int argc,char**argv){
  setvbuf(stdout,NULL,_IONBF,0);
  IDXGIFactory4 *fac=0; CK(CreateDXGIFactory1(IID_PPV_ARGS(&fac)));
  IDXGIAdapter1 *ad=0; if(argc>1){ CK(fac->EnumWarpAdapter(IID_PPV_ARGS(&ad))); } else CK(fac->EnumAdapters1(0,&ad)); DXGI_ADAPTER_DESC1 d; ad->GetDesc1(&d); printf("adapter: %ls\n",d.Description);
  CK(D3D12CreateDevice(ad,D3D_FEATURE_LEVEL_11_0,IID_PPV_ARGS(&dev)));
  HMODULE mods[512]; DWORD n=0; EnumProcessModules(GetCurrentProcess(),mods,sizeof mods,&n);
  for(DWORD i=0;i<n/sizeof(HMODULE);i++){ char p[MAX_PATH]; GetModuleFileNameA(mods[i],p,sizeof p); if(strstr(p,"adreno")||strstr(p,"vulkan")||strstr(p,"d3d10warp")||strstr(p,"D3D10Warp")) printf("module %s\n",p); }
  D3D12_FEATURE_DATA_SHADER_MODEL sm={D3D_SHADER_MODEL_6_6}; dev->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL,&sm,sizeof sm); printf("shader model 0x%x env=%s\n",sm.HighestShaderModel, getenv("PIPA_D3D12_SM6")?getenv("PIPA_D3D12_SM6"):"(unset)");
  D3D12_COMMAND_QUEUE_DESC qd={}; CK(dev->CreateCommandQueue(&qd,IID_PPV_ARGS(&q)));
  CK(dev->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&fen))); ev=CreateEventA(0,0,0,0); wait(); printf("fence ok\n");
  ID3D12CommandAllocator *al; CK(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,IID_PPV_ARGS(&al)));
  ID3D12GraphicsCommandList *cl; CK(dev->CreateCommandList(0,D3D12_COMMAND_LIST_TYPE_DIRECT,al,0,IID_PPV_ARGS(&cl)));
  D3D12_ROOT_SIGNATURE_DESC rsd={}; ID3DBlob *sb=0,*err=0; CK(D3D12SerializeRootSignature(&rsd,D3D_ROOT_SIGNATURE_VERSION_1,&sb,&err));
  ID3D12RootSignature *rs; CK(dev->CreateRootSignature(0,sb->GetBufferPointer(),sb->GetBufferSize(),IID_PPV_ARGS(&rs)));
  ID3DBlob *vs,*ps; CK(D3DCompile(HL,strlen(HL),0,0,0,"vs","vs_5_0",0,0,&vs,&err)); CK(D3DCompile(HL,strlen(HL),0,0,0,"ps","ps_5_0",0,0,&ps,&err));
  D3D12_GRAPHICS_PIPELINE_STATE_DESC g={}; g.pRootSignature=rs; g.VS={vs->GetBufferPointer(),vs->GetBufferSize()}; g.PS={ps->GetBufferPointer(),ps->GetBufferSize()};
  g.BlendState.RenderTarget[0].RenderTargetWriteMask=15; g.SampleMask=~0u; g.RasterizerState.FillMode=D3D12_FILL_MODE_SOLID; g.RasterizerState.CullMode=D3D12_CULL_MODE_NONE;
  g.PrimitiveTopologyType=D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE; g.NumRenderTargets=1; g.RTVFormats[0]=DXGI_FORMAT_R8G8B8A8_UNORM; g.SampleDesc.Count=1;
  ID3D12PipelineState *pso; CK(dev->CreateGraphicsPipelineState(&g,IID_PPV_ARGS(&pso)));
  D3D12_DESCRIPTOR_HEAP_DESC hd={}; hd.Type=D3D12_DESCRIPTOR_HEAP_TYPE_RTV; hd.NumDescriptors=4; ID3D12DescriptorHeap *rh; CK(dev->CreateDescriptorHeap(&hd,IID_PPV_ARGS(&rh)));
  UINT inc=dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV); D3D12_CPU_DESCRIPTOR_HANDLE h0=rh->GetCPUDescriptorHandleForHeapStart();
  D3D12_HEAP_PROPERTIES hdef={D3D12_HEAP_TYPE_DEFAULT}, hrb={D3D12_HEAP_TYPE_READBACK};
  D3D12_RESOURCE_DESC td={}; td.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D; td.Width=256; td.Height=256; td.DepthOrArraySize=1; td.MipLevels=1; td.Format=DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count=1; td.Flags=D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
  ID3D12Resource *rt,*rb; CK(dev->CreateCommittedResource(&hdef,D3D12_HEAP_FLAG_NONE,&td,D3D12_RESOURCE_STATE_RENDER_TARGET,0,IID_PPV_ARGS(&rt)));
  D3D12_RESOURCE_DESC bd={}; bd.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER; bd.Width=256*256*4; bd.Height=1; bd.DepthOrArraySize=1; bd.MipLevels=1; bd.SampleDesc.Count=1; bd.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  CK(dev->CreateCommittedResource(&hrb,D3D12_HEAP_FLAG_NONE,&bd,D3D12_RESOURCE_STATE_COPY_DEST,0,IID_PPV_ARGS(&rb)));
  dev->CreateRenderTargetView(rt,0,h0);
  auto draw=[&](D3D12_CPU_DESCRIPTOR_HANDLE h,int W,int H,float red){ float c[4]={red,0,1,1}; D3D12_VIEWPORT v={0,0,(float)W,(float)H,0,1}; D3D12_RECT sc={0,0,W,H};
    cl->OMSetRenderTargets(1,&h,FALSE,0); cl->ClearRenderTargetView(h,c,0,0); cl->SetGraphicsRootSignature(rs); cl->SetPipelineState(pso); cl->RSSetViewports(1,&v); cl->RSSetScissorRects(1,&sc); cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST); cl->DrawInstanced(3,1,0,0); };
  draw(h0,256,256,0);
  barrier(cl,rt,D3D12_RESOURCE_STATE_RENDER_TARGET,D3D12_RESOURCE_STATE_COPY_SOURCE);
  D3D12_TEXTURE_COPY_LOCATION dst={},src={}; dst.pResource=rb; dst.Type=D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; dst.PlacedFootprint.Footprint={DXGI_FORMAT_R8G8B8A8_UNORM,256,256,1,1024}; src.pResource=rt; src.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
  cl->CopyTextureRegion(&dst,0,0,0,&src,0); CK(cl->Close()); ID3D12CommandList *l[]={cl}; q->ExecuteCommandLists(1,l); wait();
  unsigned *px=0; CK(rb->Map(0,0,(void**)&px)); unsigned mid=px[128*256+128], corner=px[5*256+5];
  printf("OFFSCREEN centre=%08x (want ff00ff00) corner=%08x (want ffff0000) %s\n",mid,corner,(mid==0xff00ff00&&corner==0xffff0000)?"PASS":"FAIL");
  WNDCLASSA wc={}; wc.lpfnWndProc=wp; wc.lpszClassName="d12t"; wc.hInstance=GetModuleHandleA(0); RegisterClassA(&wc);
  HWND w=CreateWindowExA(WS_EX_TOPMOST,"d12t","DX12 test",WS_OVERLAPPEDWINDOW|WS_VISIBLE,100,100,816,639,0,0,wc.hInstance,0);
  DXGI_SWAP_CHAIN_DESC1 s={}; s.Width=800; s.Height=600; s.Format=DXGI_FORMAT_R8G8B8A8_UNORM; s.SampleDesc.Count=1; s.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT; s.BufferCount=2; s.SwapEffect=DXGI_SWAP_EFFECT_FLIP_DISCARD;
  IDXGISwapChain1 *s1=0; CK(fac->CreateSwapChainForHwnd(q,w,&s,0,0,&s1)); IDXGISwapChain3 *sc=0; CK(s1->QueryInterface(IID_PPV_ARGS(&sc)));
  ID3D12Resource *bb[2]; for(int i=0;i<2;i++){ CK(sc->GetBuffer(i,IID_PPV_ARGS(&bb[i]))); D3D12_CPU_DESCRIPTOR_HANDLE h={h0.ptr+(SIZE_T)(i+1)*inc}; dev->CreateRenderTargetView(bb[i],0,h); }
  DWORD t0=GetTickCount(); int f;
  for(f=0;f<600 && GetTickCount()-t0<10000;f++){ MSG m; while(PeekMessageA(&m,0,0,0,PM_REMOVE)) DispatchMessageA(&m);
    UINT i=sc->GetCurrentBackBufferIndex(); al->Reset(); cl->Reset(al,0); barrier(cl,bb[i],D3D12_RESOURCE_STATE_PRESENT,D3D12_RESOURCE_STATE_RENDER_TARGET);
    D3D12_CPU_DESCRIPTOR_HANDLE h={h0.ptr+(SIZE_T)(i+1)*inc}; draw(h,800,600,(f%120)/120.f); barrier(cl,bb[i],D3D12_RESOURCE_STATE_RENDER_TARGET,D3D12_RESOURCE_STATE_PRESENT); cl->Close(); q->ExecuteCommandLists(1,l);
    HRESULT hr=sc->Present(1,0); if(FAILED(hr)){ printf("Present 0x%08lx removed 0x%08lx at frame %d\n",(unsigned long)hr,(unsigned long)dev->GetDeviceRemovedReason(),f); return 4; }
    wait(); if(f==0) printf("first present ok\n"); }
  DWORD t=GetTickCount()-t0; printf("WINDOW %d frames in %lu ms = %.1f fps removed=0x%08lx\n",f,(unsigned long)t,f*1000.0/t,(unsigned long)dev->GetDeviceRemovedReason());
  printf("done\n"); return 0;
}
