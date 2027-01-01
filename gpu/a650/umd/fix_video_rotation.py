#!/usr/bin/env python3
# DXVK's video processor ignores VideoProcessorSetStreamRotation, although the driver offers it (VP_GetCaps). Windows' media
# player element uses it on a rotated screen: camera and video came out turned by 90 degrees and squeezed. usage: DXVK_DIR
import sys
p = sys.argv[1] + '/src/d3d11/d3d11_video.cpp'
s = open(p, newline='').read()
a = '      uboData.srcRect = srcRect;\n'
b = '''      /* turned clockwise by 90, 180 or 270 degrees: where in the source a point (u, v) of the target comes from */
      if (cStreamState.rotationEnabled && cStreamState.rotation != D3D11_VIDEO_PROCESSOR_ROTATION_IDENTITY) {
        const float sx = uboData.coordMatrix[0][0], sy = uboData.coordMatrix[1][1];
        const float ox = uboData.coordMatrix[2][0], oy = uboData.coordMatrix[2][1];
        switch (cStreamState.rotation) {
          case D3D11_VIDEO_PROCESSOR_ROTATION_90:   /* x = v, y = 1 - u */
            uboData.coordMatrix[0][0] = 0.0f; uboData.coordMatrix[0][1] = -sy;
            uboData.coordMatrix[1][0] = sx;   uboData.coordMatrix[1][1] = 0.0f;
            uboData.coordMatrix[2][0] = ox;   uboData.coordMatrix[2][1] = oy + sy;
            break;
          case D3D11_VIDEO_PROCESSOR_ROTATION_180:  /* x = 1 - u, y = 1 - v */
            uboData.coordMatrix[0][0] = -sx;  uboData.coordMatrix[1][1] = -sy;
            uboData.coordMatrix[2][0] = ox + sx; uboData.coordMatrix[2][1] = oy + sy;
            break;
          case D3D11_VIDEO_PROCESSOR_ROTATION_270:  /* x = 1 - v, y = u */
            uboData.coordMatrix[0][0] = 0.0f; uboData.coordMatrix[0][1] = sy;
            uboData.coordMatrix[1][0] = -sx;  uboData.coordMatrix[1][1] = 0.0f;
            uboData.coordMatrix[2][0] = ox + sx; uboData.coordMatrix[2][1] = oy;
            break;
          default: break;
        }
      }
'''
if 'turned clockwise by 90' in s: sys.exit('already there')
assert s.count(a) == 1
s = s.replace(a, b + a)
e = '''
    if (Enable && Rotation != D3D11_VIDEO_PROCESSOR_ROTATION_IDENTITY)
      Logger::err(str::format("D3D11VideoContext: Unsupported rotation: ", Rotation));
'''
assert s.count(e) == 1
open(p, 'w', newline='').write(s.replace(e, ''))
