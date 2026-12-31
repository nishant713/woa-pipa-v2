#!/usr/bin/env python3
"""Turnip on WDDM: never bind to an indirect display adapter (Miracast, USB or remote displays).

While such a display is connected, dxgkrnl lists a second adapter that is paired with the Adreno: it answers the driver
private escape, so the old "first adapter that says msm" loop took it and Vulkan / Direct3D then found no usable GPU in any
program started meanwhile. Skip adapters with IndirectDisplayDevice set; if more than one still matches, take the lowest LUID
(the real GPU starts before any virtual one). Usage: fix_idd_adapter.py <mesa source dir>
"""
import sys
p = sys.argv[1] + '/src/freedreno/drm/wddm/fd_wddm.c'
s = open(p, encoding='utf-8').read()
if 'fd_wddm_adapter_is_indirect' in s:
    print('already patched'); sys.exit(0)
def rep(a, b):
    global s
    assert s.count(a) == 1, (s.count(a), a[:80]); s = s.replace(a, b)
rep("int\nfd_wddm_open_kmt(void)\n{", """/* KMTQAITYPE_ADAPTERTYPE = 15, D3DKMT_ADAPTERTYPE bit 6 = IndirectDisplayDevice */
static bool
fd_wddm_adapter_is_indirect(HMODULE gdi32, D3DKMT_HANDLE hAdapter)
{
   typedef struct { D3DKMT_HANDLE hAdapter; UINT Type; VOID *pData; UINT DataSize; } qai_t;
   typedef LONG (APIENTRY *pfn_qai_t)(qai_t *);
   pfn_qai_t pfn = (pfn_qai_t)(void *)GetProcAddress(gdi32, "D3DKMTQueryAdapterInfo");
   UINT type = 0;
   qai_t q = { hAdapter, 15, &type, sizeof(type) };
   return pfn && pfn(&q) >= 0 && (type & (1u << 6));
}

static bool
fd_wddm_luid_less(const LUID *a, const LUID *b)
{
   return a->HighPart != b->HighPart ? a->HighPart < b->HighPart : a->LowPart < b->LowPart;
}

int
fd_wddm_open_kmt(void)
{""")
rep("""                  if (!matchedAdapter) {
                     D3DKMT_CREATEDEVICE cd;""", """                  if (!fd_wddm_adapter_is_indirect(gdi32, ha) &&
                      (!matchedAdapter || fd_wddm_luid_less(&infos[i].AdapterLuid, &luid))) {
                     D3DKMT_CREATEDEVICE cd;""")
rep("""                        if (fd_wddm_probe_adapter(pfnEscape, ha, cd.hDevice)) {
                           matchedAdapter = ha;
                           luid = infos[i].AdapterLuid;""", """                        if (fd_wddm_probe_adapter(pfnEscape, ha, cd.hDevice)) {
                           if (matchedAdapter) {
                              D3DKMT_DESTROYDEVICE od = { matchedDevice };
                              pfnDestroyDev(&od);
                              D3DKMT_CLOSEADAPTER oc = { matchedAdapter };
                              pfnCloseAdapter(&oc);
                           }
                           matchedAdapter = ha;
                           luid = infos[i].AdapterLuid;""")
open(p, 'w', encoding='utf-8').write(s); print('patched', p)
