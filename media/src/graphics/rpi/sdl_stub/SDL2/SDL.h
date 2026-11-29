// Compile-only stand-in so media/src/graphics/rpi/renderer.cpp can build.
// Renderer::draw(SDL_Surface*) is the old host hook. The Pi present path does
// not call it and does not link libSDL. These functions are inline so a
// dropped draw() does not pull in a library.
#pragma once
#include <stdint.h>
typedef struct SDL_Surface {
  void *pixels;
  int pitch;
  int w;
  int h;
} SDL_Surface;
static inline int SDL_LockSurface(SDL_Surface *) { return 0; }
static inline void SDL_UnlockSurface(SDL_Surface *) {}
