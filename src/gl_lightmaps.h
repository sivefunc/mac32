#pragma once
// Light maps the game changes while it draws the walls (gl_lightmaps.c).
#include <OpenGL/gl.h>
#include <stdint.h>
#include "thunks.h"

// A queued change of a light map: width texels from left in the rows [row, row + rows).
struct strip { uint8_t row, rows, left, width; uint32_t format, pixels, unused; };

int lightmaps_take(const uint32_t *args, struct strip *strip);	// keeps what glTexSubImage2D was given, or 0
void lightmaps_send(const struct strip *strip);			// does it, for the texture now bound

// Working through a queue before it is drawn: which texels the draws use, and which
// changes can go ahead of all of them.
void lightmaps_begin(void);
void lightmaps_used(GLuint texture, float s0, float t0, float s1, float t1);
void lightmaps_all_used(GLuint texture);
int lightmaps_change(GLuint texture, struct strip *strip);	// 1: goes ahead; 0: strip is what is left to send
void lightmaps_unknown_change(void);				// of a texture we cannot name
int lightmaps_end(void);					// 1 if anything goes ahead
void lightmaps_send_ahead(void);				// binds textures
void lightmaps_done(void);					// the queue is empty again

// What else happens to textures
void lightmaps_sized(GLuint texture, int width, int height);
void lightmaps_source(g32 at, uint32_t size);			// where the engine keeps them
void lightmaps_made(GLuint texture, g32 from, GLenum format);	// by glTexImage2D
void lightmaps_forget(GLuint texture);				// 0: all of them
