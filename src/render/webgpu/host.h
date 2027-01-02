#ifndef TAK_WEBGPU_HOST_H
#define TAK_WEBGPU_HOST_H
#include "tak_gl3d.h"
#include <webgpu/webgpu.h>

WGPUDevice WgHost_Device(void);
WGPUTextureFormat WgHost_Format(void);
WGPUTextureView WgHost_Frame(int width, int height);
GL3D_Texture *WgHost_Texture(SDL_Texture *source);
SDL_Renderer *WgHost_Init(SDL_Window *window, int vsync);
void WgHost_Shutdown(void);
void WgHost_Resize(int w, int h);
int WgHost_SetCanvas(SDL_Surface *canvas);
int WgHost_HasCanvas(void);
void WgHost_Present(void);
void WgHost_Register(SDL_Texture *tex, const uint32_t *pixels, int w, int h);
void WgHost_Forget(SDL_Texture *tex);
int WgHost_Capture(SDL_Surface *dest);
#endif
