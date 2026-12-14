// pipa (Claude, 13 Dec 2026): Chromium's GPU stack (Electron = same ANGLE/Skia as Edge) on the Adreno UMD.
// Writes C:\elish\electron_gpu_<tag>.json: GPU info before any window (GL strings, extensions, ANGLE
// device), feature status, then opens a window and records whether the GPU process survives.
const { app, BrowserWindow } = require('electron');
const fs = require('fs');
const tag = process.env.PIPA_TAG || 'default';
const out = `C:\\elish\\electron_gpu_${tag}.json`;
const res = { tag, argv: process.argv, events: [] };
const save = () => { try { fs.writeFileSync(out, JSON.stringify(res, null, 1)); } catch (e) {} };
const ev = (s, x) => { res.events.push({ t: Date.now(), s, x }); save(); };
app.on('child-process-gone', (e, d) => ev('child-process-gone', d));
app.on('render-process-gone', (e, w, d) => ev('render-process-gone', d));
app.on('gpu-info-update', () => ev('gpu-info-update', app.getGPUFeatureStatus()));
app.whenReady().then(async () => {
  try { res.basic = await app.getGPUInfo('basic'); } catch (e) { res.basic_err = String(e); }
  save();
  try { res.complete = await app.getGPUInfo('complete'); } catch (e) { res.complete_err = String(e); }
  res.featureStatus = app.getGPUFeatureStatus();
  save();
  const w = new BrowserWindow({ width: 900, height: 700, show: true, webPreferences: { offscreen: false } });
  w.loadURL('data:text/html,<html><body style="background:linear-gradient(red,blue)"><h1>pipa GPU test</h1><canvas id=c width=300 height=200></canvas><script>const g=document.getElementById("c").getContext("webgl");document.title=g?("webgl "+g.getParameter(g.RENDERER)):"no webgl";if(g){g.clearColor(0,1,0,1);g.clear(g.COLOR_BUFFER_BIT);}</script></body></html>');
  setTimeout(async () => {
    try { res.title = w.getTitle(); } catch (e) {}
    res.featureStatusAfter = app.getGPUFeatureStatus();
    try { res.completeAfter = await app.getGPUInfo('complete'); } catch (e) { res.completeAfter_err = String(e); }
    ev('done', null);
    app.quit();
  }, 15000);
});
