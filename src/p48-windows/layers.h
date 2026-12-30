// The part that draws the layer trees of programs of 10.13 to 27: QuartzCore's render server inside this process.
// The server takes it in where a later form is installed; without it such windows stay empty.
#ifndef P48_LAYERS_H
#define P48_LAYERS_H
#include <stddef.h>
#include <stdint.h>
int layers_start(const char *service, void (*changed)(uint32_t tree)); // 0 or an error; changed is called on QuartzCore's threads
int layers_profile(const char *icc_file);                              // the display's colours, sRGB without it
int layers_watch(uint32_t tree);                                       // 0, or ENOENT when the tree is not there yet
uint32_t layers_seed(uint32_t tree);                                   // grows with every change of the tree the server has taken
int layers_draw(uint32_t tree, int width, int height, uint32_t *points); // 32-bit words A, R, G, B, colours times alpha
#endif
