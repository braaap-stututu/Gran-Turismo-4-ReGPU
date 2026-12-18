// GS renderer (src/host/gs_renderer.cpp): draws the GS back end's last frame and presents it.
#pragma once
void GsRendererFrame();
// The targets' whole-number scale: render_scale, or for native the window's picture width over 640 (1 to 8)
unsigned GsRendererScale();
