// Streams small texture updates through a pixel buffer. GoldSrc rewrites
// lightmap strips of a texture the GPU is still drawing with (every muzzle
// flash), and a plain glTexSubImage2D then blocks until that work is done.
// Reading the pixels from a buffer object makes the copy asynchronous; the
// texture, its contents and the order of commands stay the same.
// Changes of light maps go through the GL queue where they can (gl_lightmaps.c).
// MAC32_GL_STREAM_UPLOADS=1 enables both.
#include "thunks.h"
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <pthread.h>
#include <string.h>

enum { BUFFERS = 64, MAX_BYTES = 256 * 1024 };
static CGLContextObj known;		// the context the state below describes
static GLint bound, alignment, other;	// other: any nonzero row length, skip or byte order
static GLuint buffers[BUFFERS];
static unsigned next;

static int enabled(void)
{
	static int on = -1;
	if (on < 0) { const char *e = getenv("MAC32_GL_STREAM_UPLOADS"); on = e && !strcmp(e, "1"); }
	return on;
}

static void learn(CGLContextObj context)
{
	static const GLenum names[] = { GL_UNPACK_ROW_LENGTH, GL_UNPACK_SKIP_ROWS, GL_UNPACK_SKIP_PIXELS, GL_UNPACK_SWAP_BYTES, GL_UNPACK_LSB_FIRST };
	static CGLContextObj owner;	// buffer names belong to a context
	other = 0;
	for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++) {
		GLint v = 0;
		glGetIntegerv(names[i], &v);
		other |= v;
	}
	glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
	glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &bound);
	if (owner != context) { glGenBuffers(BUFFERS, buffers); owner = context; }
	known = context;
}

// Makes data the source of the next uploads, whose pointers count from its start. NULL: no more
void gl_upload_buffer(const void *data, uint32_t size)
{
	glBindBuffer(GL_PIXEL_UNPACK_BUFFER, data ? buffers[next++ % BUFFERS] : 0);
	if (data) glBufferData(GL_PIXEL_UNPACK_BUFFER, size, data, GL_STREAM_DRAW);
}

static void t_glTexSubImage2D(uint32_t *args, struct hres *r)
{
	(void)r;
	GLsizei width = (GLsizei)A(4), height = (GLsizei)A(5);
	const void *pixels = G2H(A(8));
	int texel = A(7) != GL_UNSIGNED_BYTE ? 0 : A(6) == GL_RGBA || A(6) == GL_BGRA ? 4 : A(6) == GL_RGB || A(6) == GL_BGR ? 3 : 0;
	int stream = 0;
	if (enabled() && texel && A(8) && pthread_main_np() && width > 0 && height > 0 &&
	    width <= 1024 && height <= 1024 && width * height * texel <= MAX_BYTES) {
		CGLContextObj context = CGLGetCurrentContext();
		if (context && context != known) learn(context);
		stream = context && !bound && !other && width * texel % alignment == 0;
	}
	if (stream && alignment <= 4 && gl_batch_queue_upload(args)) return;
	gl_batch_before("_glTexSubImage2D");	// the queue comes first after all
	if (stream) {
		gl_upload_buffer(pixels, (uint32_t)(width * height * texel));
		glTexSubImage2D(A(0), (GLint)A(1), (GLint)A(2), (GLint)A(3), width, height, A(6), A(7), NULL);
		gl_upload_buffer(NULL, 0);
	} else glTexSubImage2D(A(0), (GLint)A(1), (GLint)A(2), (GLint)A(3), width, height, A(6), A(7), pixels);
	gl_batch_texture_changed();
}

// Calls that can change unpack state make the next upload look it up again.
static void t_glPixelStorei(uint32_t *args, struct hres *r) { (void)r; known = NULL; glPixelStorei(A(0), (GLint)A(1)); }
static void t_glPixelStoref(uint32_t *args, struct hres *r) { (void)r; float v; memcpy(&v, args + 1, 4); known = NULL; glPixelStoref(A(0), v); }
static void t_glPopClientAttrib(uint32_t *args, struct hres *r) { (void)args; (void)r; known = NULL; glPopClientAttrib(); }
static void t_glBindBuffer(uint32_t *args, struct hres *r) { (void)r; if (A(0) == GL_PIXEL_UNPACK_BUFFER) known = NULL; glBindBuffer(A(0), A(1)); }

static struct hfn uploads[] = {
	R("_glTexSubImage2D", t_glTexSubImage2D), R("_glTexSubImage2DEXT", t_glTexSubImage2D),
	R("_glPixelStorei", t_glPixelStorei), R("_glPixelStoref", t_glPixelStoref),
	R("_glPopClientAttrib", t_glPopClientAttrib),
	R("_glBindBuffer", t_glBindBuffer), R("_glBindBufferARB", t_glBindBuffer),
};
void thunks_gl_upload_init(void) { REGISTER(uploads); }
