#!/usr/bin/env python3
"""D3D11 UMD: create the kernel context together with the device, not at the first present.

Windows' IDXGIDevice::GetGPUThreadPriority asks the runtime's kernel context and returns E_INVALIDARG when there is none. Windows'
Miracast driver (MiraDisp, CSwapChainStream::SetD3DManager) calls it on a fresh device and gives up. Usage: fix_early_context.py <umd dir>
"""
import sys
d = sys.argv[1]
def edit(f, pairs):
    p = d + '/' + f; s = open(p, encoding='utf-8').read()
    if 'a740_create_km_context' in s: print('already patched', f); return
    for a, b in pairs:
        assert s.count(a) == 1, (f, s.count(a), a[:70]); s = s.replace(a, b)
    open(p, 'w', encoding='utf-8').write(s); print('patched', f)
edit('a740_dxgi.c', [("""/* =========================================================================
 * Thread-Safe GPU-Done Fence Synchronization""", """void a740_create_km_context(A740D11Device *device) {
    EnterCriticalSection(&device->base.kmCtxLock);
    (void)a740_ensure_km_context_locked(device); /* not fatal: present tries again */
    LeaveCriticalSection(&device->base.kmCtxLock);
}

/* =========================================================================
 * Thread-Safe GPU-Done Fence Synchronization""")])
edit('a740_device.c', [("""    device->retire_lock_init = TRUE;

    A740_INFO("CreateDevice:""", """    device->retire_lock_init = TRUE;

    extern void a740_create_km_context(A740D11Device *);
    a740_create_km_context(device);

    A740_INFO("CreateDevice:""")])
