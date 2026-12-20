// Opt-in immediate-mode/state command recording in guest code. Hot stubs stay
// in i386 mode; calls we do not record flush the queue through the normal bridge.
#include "thunks.h"
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <pthread.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <sys/mman.h>
#include <stdatomic.h>
#include <time.h>

enum { CAPACITY = 65536 };
struct command { uint32_t op, a[4]; };
struct recorder {
	_Atomic uint32_t active;
	g32 stack_lo, stack_hi, write;
	struct command commands[CAPACITY];
};
static struct recorder *rec;
static int have_owner, compiling_list, compiling_executes;
static CGLContextObj context;
static g32 rec_base;

/* A context switch loses knowledge; an observed end re-establishes the
   outside state even if the preceding begin was not observed. */
struct primitive_watch { CGLContextObj context; int active; };
static _Thread_local struct primitive_watch replay_primitive;

static void primitive_watch_step(struct primitive_watch *s, CGLContextObj ctx,
	int begin, unsigned mode, int uncertain)
{
	if (s->context != ctx) { s->context = ctx; s->active = -1; }
	if (!ctx || uncertain) { s->active = -1; return; }
	if (!begin) { s->active = 0; return; }
	if (mode <= GL_POLYGON && s->active == 0) s->active = 1;
}

_Static_assert(offsetof(struct recorder, active) == 0 &&
               offsetof(struct recorder, stack_lo) == 4 &&
               offsetof(struct recorder, stack_hi) == 8 &&
               offsetof(struct recorder, write) == 12 &&
               sizeof(struct command) == 20,
               "particle queue guest layout");

enum {
	OP_VERTEX3F, OP_VERTEX3FV, OP_TEXCOORD2F, OP_TEXCOORD2FV,
	OP_MULTITEXCOORD2FARB, OP_MULTITEXCOORD2F,
	OP_COLOR4F, OP_COLOR4FV, OP_COLOR3F, OP_COLOR3FV,
	OP_NORMAL3F, OP_NORMAL3FV, OP_VERTEX2F, OP_VERTEX2FV,
	OP_COLOR4UB, OP_COLOR4UBV, OP_COLOR3UBV,
	OP_BEGIN, OP_END, OP_ENABLE, OP_DISABLE, OP_ENABLE_CLIENT_STATE, OP_DISABLE_CLIENT_STATE,
	OP_BIND_TEXTURE, OP_ACTIVE_TEXTURE_ARB, OP_ACTIVE_TEXTURE, OP_TEX_ENVF, OP_TEX_ENVI,
	OP_MATRIX_MODE, OP_LOAD_IDENTITY, OP_PUSH_MATRIX, OP_POP_MATRIX,
	OP_TRANSLATEF, OP_ROTATEF, OP_SCALEF,
	OP_DEPTH_MASK, OP_COLOR_MASK, OP_ALPHA_FUNC, OP_BLEND_FUNC,
	OP_DEPTH_FUNC, OP_CULL_FACE, OP_FRONT_FACE, OP_POLYGON_MODE,
	OP_SHADE_MODEL, OP_HINT, OP_LINE_WIDTH, OP_POINT_SIZE, OP_POLYGON_OFFSET,
	OP_TEX_PARAMETERI, OP_TEX_PARAMETERF, OP_FOGF, OP_FOGI,
	OP_VERTEX_POINTER, OP_TEXCOORD_POINTER, NOPS, OP_PARTICLE_TRIANGLE = NOPS
};
struct operation { const char *name; uint8_t words, vector, bytes; };
static const struct operation ops[NOPS] = {
	[OP_VERTEX3F]={"_glVertex3f",3}, [OP_VERTEX3FV]={"_glVertex3fv",3,1},
	[OP_TEXCOORD2F]={"_glTexCoord2f",2}, [OP_TEXCOORD2FV]={"_glTexCoord2fv",2,1},
	[OP_MULTITEXCOORD2FARB]={"_glMultiTexCoord2fARB",3}, [OP_MULTITEXCOORD2F]={"_glMultiTexCoord2f",3},
	[OP_COLOR4F]={"_glColor4f",4}, [OP_COLOR4FV]={"_glColor4fv",4,1},
	[OP_COLOR3F]={"_glColor3f",3}, [OP_COLOR3FV]={"_glColor3fv",3,1},
	[OP_NORMAL3F]={"_glNormal3f",3}, [OP_NORMAL3FV]={"_glNormal3fv",3,1},
	[OP_VERTEX2F]={"_glVertex2f",2}, [OP_VERTEX2FV]={"_glVertex2fv",2,1},
	[OP_COLOR4UB]={"_glColor4ub",4}, [OP_COLOR4UBV]={"_glColor4ubv",1,1},
	[OP_COLOR3UBV]={"_glColor3ubv",0,1,3},
	[OP_BEGIN]={"_glBegin",1}, [OP_END]={"_glEnd",0},
	[OP_ENABLE]={"_glEnable",1}, [OP_DISABLE]={"_glDisable",1},
	[OP_ENABLE_CLIENT_STATE]={"_glEnableClientState",1}, [OP_DISABLE_CLIENT_STATE]={"_glDisableClientState",1},
	[OP_BIND_TEXTURE]={"_glBindTexture",2}, [OP_ACTIVE_TEXTURE_ARB]={"_glActiveTextureARB",1},
	[OP_ACTIVE_TEXTURE]={"_glActiveTexture",1}, [OP_TEX_ENVF]={"_glTexEnvf",3}, [OP_TEX_ENVI]={"_glTexEnvi",3},
	[OP_MATRIX_MODE]={"_glMatrixMode",1}, [OP_LOAD_IDENTITY]={"_glLoadIdentity",0},
	[OP_PUSH_MATRIX]={"_glPushMatrix",0}, [OP_POP_MATRIX]={"_glPopMatrix",0},
	[OP_TRANSLATEF]={"_glTranslatef",3}, [OP_ROTATEF]={"_glRotatef",4}, [OP_SCALEF]={"_glScalef",3},
	[OP_DEPTH_MASK]={"_glDepthMask",1}, [OP_COLOR_MASK]={"_glColorMask",4},
	[OP_ALPHA_FUNC]={"_glAlphaFunc",2}, [OP_BLEND_FUNC]={"_glBlendFunc",2},
	[OP_DEPTH_FUNC]={"_glDepthFunc",1}, [OP_CULL_FACE]={"_glCullFace",1},
	[OP_FRONT_FACE]={"_glFrontFace",1}, [OP_POLYGON_MODE]={"_glPolygonMode",2},
	[OP_SHADE_MODEL]={"_glShadeModel",1}, [OP_HINT]={"_glHint",2},
	[OP_LINE_WIDTH]={"_glLineWidth",1}, [OP_POINT_SIZE]={"_glPointSize",1},
	[OP_POLYGON_OFFSET]={"_glPolygonOffset",2}, [OP_TEX_PARAMETERI]={"_glTexParameteri",3},
	[OP_TEX_PARAMETERF]={"_glTexParameterf",3}, [OP_FOGF]={"_glFogf",2}, [OP_FOGI]={"_glFogi",2},
	[OP_VERTEX_POINTER]={"_glVertexPointer",4}, [OP_TEXCOORD_POINTER]={"_glTexCoordPointer",4},
};

// Last query answers, maintained from host calls and replayed commands.
// Matrix stacks are shadowed so repeated engine queries avoid GL round-trips.
static int fog_valid, fog_value;
static CGLContextObj cache_context;
static float fbits(uint32_t v) { float f; memcpy(&f,&v,4); return f; }
static double dbits(uint32_t lo,uint32_t hi) { uint64_t u=(uint64_t)lo|(uint64_t)hi<<32; double d; memcpy(&d,&u,8); return d; }
static void invalidate_fog(void) { fog_valid=0; }

// Client-side shadow of the modelview and projection matrix stacks. Each
// stack entry is valid only after a host query snapshots it or a load/identity
// sets it exactly; every supported update is mirrored while it is valid.
#define MAT_DEPTH 64
struct matstack { float m[MAT_DEPTH][16]; uint8_t valid[MAT_DEPTH]; int top; };
static struct matstack mvstack, pjstack;
static GLenum matrix_mode;
static void mat_reset(void)
{
	memset(&mvstack,0,sizeof mvstack);
	memset(&pjstack,0,sizeof pjstack);
	matrix_mode=0;
}
static struct matstack *mat_active(void)
{
	if(matrix_mode==GL_MODELVIEW)return &mvstack;
	if(matrix_mode==GL_PROJECTION)return &pjstack;
	return NULL;
}
static void mat_invalidate_active(void)
{
	if(!matrix_mode) { mvstack.valid[mvstack.top]=0; pjstack.valid[pjstack.top]=0; return; }
	struct matstack *s=mat_active();
	if(s)s->valid[s->top]=0;
}
static void mat_identity(void)
{
	struct matstack *s=mat_active();
	if(!s) { mat_invalidate_active(); return; }
	float *m=s->m[s->top]; memset(m,0,16*sizeof(float));
	m[0]=m[5]=m[10]=m[15]=1;
	s->valid[s->top]=1;
}
static void mat_load(const float *v)
{
	struct matstack *s=mat_active();
	if(!s) { mat_invalidate_active(); return; }
	memcpy(s->m[s->top],v,16*sizeof(float));
	s->valid[s->top]=1;
}
static void mat_mul(const float *b)
{
	struct matstack *s=mat_active();
	if(!s) { mat_invalidate_active(); return; }
	if(!s->valid[s->top])return;
	const float *a=s->m[s->top]; float out[16];
	for(int c=0;c<4;c++)for(int r=0;r<4;r++) {
		double v=0;
		for(int k=0;k<4;k++)v+=(double)a[k*4+r]*(double)b[c*4+k];
		out[c*4+r]=(float)v;
	}
	memcpy(s->m[s->top],out,16*sizeof(float));
}
static void mat_translate(float x,float y,float z)
{
	struct matstack *s=mat_active();
	if(!s) { mat_invalidate_active(); return; }
	if(!s->valid[s->top])return;
	float *m=s->m[s->top]; float c[4];
	for(int r=0;r<4;r++)c[r]=m[12+r]+x*m[r]+y*m[4+r]+z*m[8+r];
	memcpy(m+12,c,4*sizeof(float));
}
static void mat_scale(float x,float y,float z)
{
	struct matstack *s=mat_active();
	if(!s) { mat_invalidate_active(); return; }
	if(!s->valid[s->top])return;
	float *m=s->m[s->top];
	for(int r=0;r<4;r++) { m[r]*=x; m[4+r]*=y; m[8+r]*=z; }
}
static void mat_rotate(float angle,float x,float y,float z)
{
	struct matstack *s=mat_active();
	if(!s) { mat_invalidate_active(); return; }
	if(!s->valid[s->top])return;
	double a=angle*3.14159265358979323846/180.0;
	double l=sqrt((double)x*x+(double)y*y+(double)z*z);
	if(l==0)return;
	double cx=x/l,cy=y/l,cz=z/l;
	double c=cos(a),sn=sin(a),t=1.0-c;
	float r[16]={0};
	r[0]=(float)(cx*cx*t+c); r[1]=(float)(cy*cx*t+cz*sn); r[2]=(float)(cz*cx*t-cy*sn);
	r[4]=(float)(cx*cy*t-cz*sn); r[5]=(float)(cy*cy*t+c); r[6]=(float)(cz*cy*t+cx*sn);
	r[8]=(float)(cx*cz*t+cy*sn); r[9]=(float)(cy*cz*t-cx*sn); r[10]=(float)(cz*cz*t+c);
	r[15]=1;
	mat_mul(r);
}
static void mat_frustum(double l,double r,double b,double t,double n,double f)
{
	float m[16]={0};
	m[0]=(float)(2*n/(r-l)); m[5]=(float)(2*n/(t-b));
	m[8]=(float)((r+l)/(r-l)); m[9]=(float)((t+b)/(t-b));
	m[10]=(float)(-(f+n)/(f-n)); m[11]=-1;
	m[14]=(float)(-2*f*n/(f-n));
	mat_mul(m);
}
static void mat_ortho(double l,double r,double b,double t,double n,double f)
{
	float m[16]={0};
	m[0]=(float)(2/(r-l)); m[5]=(float)(2/(t-b)); m[10]=(float)(-2/(f-n));
	m[12]=(float)(-(r+l)/(r-l)); m[13]=(float)(-(t+b)/(t-b)); m[14]=(float)(-(f+n)/(f-n));
	m[15]=1;
	mat_mul(m);
}
static void mat_push(void)
{
	struct matstack *s=mat_active();
	if(!s) { mat_invalidate_active(); return; }
	if(s->top+1>=MAT_DEPTH) { mat_invalidate_active(); return; }
	s->top++;
	s->valid[s->top]=s->valid[s->top-1];
	if(s->valid[s->top])memcpy(s->m[s->top],s->m[s->top-1],16*sizeof(float));
}
static void mat_pop(void)
{
	struct matstack *s=mat_active();
	if(!s) { mat_invalidate_active(); return; }
	if(s->top>0)s->top--;
	else s->valid[s->top]=0;
}
static void note_fog_enable(int on)
{
	if (!compiling_list || compiling_executes) { fog_valid=1; fog_value=on; }
}
static int matrix_mutator(const char *n)
{
	static const char *const names[]={
		"_glLoadIdentity","_glLoadMatrixf","_glLoadMatrixd",
		"_glLoadTransposeMatrixf","_glLoadTransposeMatrixd",
		"_glLoadTransposeMatrixfARB","_glLoadTransposeMatrixdARB",
		"_glMultMatrixf","_glMultMatrixd","_glMultTransposeMatrixf",
		"_glMultTransposeMatrixd","_glMultTransposeMatrixfARB","_glMultTransposeMatrixdARB",
		"_glTranslatef","_glTranslated","_glRotatef","_glRotated","_glScalef","_glScaled",
		"_glFrustum","_glOrtho","_glPopMatrix",
		"_gluPerspective","_gluLookAt","_gluOrtho2D","_gluPickMatrix"
	};
	for (unsigned i=0;i<sizeof names/sizeof names[0];i++) if (!strcmp(n,names[i])) return 1;
	return 0;
}

// Redundant-state filter for replayed commands. The replay is the only writer of
// this state while recording is active; any other GL call that reaches the host
// bridge resets it (see gl_batch_after), as do context switches.
enum { FILT_CAPS=24, FILT_UNITS=8 };
static struct {
	GLenum cap_id[FILT_CAPS]; int8_t cap_val[FILT_CAPS]; int ncaps;
	int8_t tex2d[FILT_UNITS]; GLuint bound[FILT_UNITS]; int8_t bound_ok[FILT_UNITS];
	int8_t env_ok[FILT_UNITS]; GLint env_mode[FILT_UNITS];
	GLenum unit; int8_t unit_ok;
	int8_t depthmask; GLenum depthfunc, cullface, shade; GLenum blend_s, blend_d, alpha_f; uint32_t alpha_ref;
	int8_t depthfunc_ok, cullface_ok, shade_ok, blend_ok, alpha_ok;
	CGLContextObj ctx;
} filt;
static uint64_t filt_skipped, filt_issued;
static void filt_dump(void){fprintf(stderr,"[gl-batch] state calls issued=%llu skipped=%llu\n",(unsigned long long)filt_issued,(unsigned long long)filt_skipped);}
static void filt_reset(void) { CGLContextObj c=filt.ctx; memset(&filt,0,sizeof filt); filt.ctx=c; for(int i=0;i<FILT_UNITS;i++){filt.tex2d[i]=-1;filt.depthmask=-1;} }
static int filt_unit(void) { return filt.unit_ok && filt.unit>=GL_TEXTURE0 && filt.unit<GL_TEXTURE0+FILT_UNITS ? (int)(filt.unit-GL_TEXTURE0) : -1; }
// Returns 1 when the call must be issued. Per-unit state is tracked only once the active unit is known.
static int filt_enable(GLenum cap,int on)
{
	int8_t *slot=NULL;
	if(cap==GL_TEXTURE_2D) {
		int u=filt_unit(); if(u<0) return 1;
		slot=&filt.tex2d[u];
	} else {
		for(int i=0;i<filt.ncaps;i++) if(filt.cap_id[i]==cap) { slot=&filt.cap_val[i]; break; }
		if(!slot) {
			if(filt.ncaps>=FILT_CAPS) return 1;
			filt.cap_id[filt.ncaps]=cap; filt.cap_val[filt.ncaps]=-1; slot=&filt.cap_val[filt.ncaps++];
		}
	}
	if(*slot==on) return 0;
	*slot=on; return 1;
}
static int bstats_on(void){static int s=-1;if(s<0)s=getenv("MAC32_GL_BATCH_STATS")!=NULL;return s;}
static uint64_t bstats_cmds[NOPS], bstats_total_cmds, bstats_flushes, bstats_ns;
static uint64_t bstats_text_glyphs, bstats_text_draws;
static double bstats_epoch;
static const char *bstats_trig_name[32];
static uint64_t bstats_trig_count[32];
static int bstats_ntrig;
static double bstats_now(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return t.tv_sec+t.tv_nsec/1e9;}
static void bstats_trigger(const char *name)
{
	if(!name)name="?";
	for(int i=0;i<bstats_ntrig;i++)if(bstats_trig_name[i]==name||!strcmp(bstats_trig_name[i],name)){bstats_trig_count[i]++;return;}
	if(bstats_ntrig<32){bstats_trig_name[bstats_ntrig]=name;bstats_trig_count[bstats_ntrig++]=1;}
}
static void bstats_report(double now)
{
	if(!bstats_epoch){bstats_epoch=now;return;}
	double dt=now-bstats_epoch;if(dt<2)return;
	fprintf(stderr,"[gl-batch] %.2fs flushes=%llu cmds=%llu avg=%.1f flush_ms=%.0f triggers:",dt,(unsigned long long)bstats_flushes,(unsigned long long)bstats_total_cmds,bstats_flushes?(double)bstats_total_cmds/bstats_flushes:0,bstats_ns/1e6);
	for(int i=0;i<bstats_ntrig;i++){int best=i;for(int j=i+1;j<bstats_ntrig;j++)if(bstats_trig_count[j]>bstats_trig_count[best])best=j;if(best!=i){const char *tn=bstats_trig_name[i];bstats_trig_name[i]=bstats_trig_name[best];bstats_trig_name[best]=tn;uint64_t tc=bstats_trig_count[i];bstats_trig_count[i]=bstats_trig_count[best];bstats_trig_count[best]=tc;}fprintf(stderr," %s=%llu",bstats_trig_name[i],(unsigned long long)bstats_trig_count[i]);bstats_trig_count[i]=0;bstats_trig_name[i]=NULL;}
	bstats_ntrig=0;
	fprintf(stderr," ops:");
	for(int i=0;i<NOPS;i++)if(bstats_cmds[i])fprintf(stderr," %s=%llu",ops[i].name+1,(unsigned long long)bstats_cmds[i]);
	if (bstats_text_glyphs) fprintf(stderr, " text_glyphs=%llu text_draws=%llu", bstats_text_glyphs, bstats_text_draws);
	fprintf(stderr,"\n");
	bstats_text_glyphs = bstats_text_draws = 0;
	for(int i=0;i<NOPS;i++)bstats_cmds[i]=0;
	bstats_flushes=bstats_total_cmds=bstats_ns=0;bstats_epoch=now;
}

enum { OP_VGUI_TEXT = NOPS + 1, VGUI_TEXT_SLOTS = 4, VGUI_MAX_GLYPHS = 128 };

struct vgui_text_record {
	uint32_t op, color, original_vertices, reserved;
	float vertices[4][4];
};

_Static_assert(sizeof(struct vgui_text_record) == VGUI_TEXT_SLOTS * sizeof(struct command),
               "VGUI record size must match its slots");

static int vgui_text_arrays(void)
{
	static const GLenum other_arrays[] = {
		GL_COLOR_ARRAY, GL_NORMAL_ARRAY, GL_EDGE_FLAG_ARRAY, GL_INDEX_ARRAY,
		GL_SECONDARY_COLOR_ARRAY, GL_FOG_COORD_ARRAY,
	};
	for (unsigned i = 0; i < sizeof other_arrays / sizeof other_arrays[0]; ++i)
		if (glIsEnabled(other_arrays[i])) return 0;
	GLint program, original_unit, units;
	glGetIntegerv(GL_CURRENT_PROGRAM, &program);
	if (program) return 0;
	glGetIntegerv(GL_CLIENT_ACTIVE_TEXTURE, &original_unit);
	glGetIntegerv(GL_MAX_TEXTURE_UNITS, &units);
	int ok = 1;
	for (GLint unit = GL_TEXTURE0; unit < GL_TEXTURE0 + units; ++unit) {
		if (unit == original_unit) continue;
		glClientActiveTexture(unit);
		if (glIsEnabled(GL_TEXTURE_COORD_ARRAY)) {
			ok = 0;
			break;
		}
	}
	glClientActiveTexture(original_unit);
	return ok;
}

static void vgui_text_state(uint32_t color)
{
	glEnableClientState(GL_VERTEX_ARRAY);
	glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	if (filt_enable(GL_TEXTURE_2D, 1)) glEnable(GL_TEXTURE_2D);
	if (filt_enable(GL_BLEND, 1)) glEnable(GL_BLEND);
	int u = filt_unit();
	if (u < 0 || !filt.env_ok[u] || filt.env_mode[u] != GL_MODULATE) {
		glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
		if (u >= 0) {
			filt.env_ok[u] = 1;
			filt.env_mode[u] = GL_MODULATE;
		}
	}
	if (!filt.blend_ok || filt.blend_s != GL_SRC_ALPHA || filt.blend_d != GL_ONE_MINUS_SRC_ALPHA) {
		glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		filt.blend_ok = 1;
		filt.blend_s = GL_SRC_ALPHA;
		filt.blend_d = GL_ONE_MINUS_SRC_ALPHA;
	}
	glColor4ub(color, color >> 8, color >> 16, color >> 24);
}

static void vgui_text_pointers(const float (*vertices)[4])
{
	glVertexPointer(2, GL_FLOAT, sizeof *vertices, (const uint8_t *)vertices + 2 * sizeof(float));
	glTexCoordPointer(2, GL_FLOAT, sizeof *vertices, vertices);
}

static const struct command *vgui_text_draw(const struct command *first, const struct command *end,
                                           GLint *array_buffer, int *can_merge, int stats)
{
	static float vertices[4 * VGUI_MAX_GLYPHS][4];
	const uint32_t color = first->a[0], guest_vertices = first->a[1];
	const struct command *next = first + VGUI_TEXT_SLOTS;
	unsigned glyphs = 1;
	if (*array_buffer < 0) glGetIntegerv(GL_ARRAY_BUFFER_BINDING, array_buffer);
	int unit = filt_unit();
	uint32_t texture = unit >= 0 && filt.bound_ok[unit] ? filt.bound[unit] : 0;
	if (!*array_buffer) {
		memcpy(vertices, (const uint8_t *)first + offsetof(struct vgui_text_record, vertices), sizeof vertices[0] * 4);
		while (glyphs < VGUI_MAX_GLYPHS && next < end) {
			const struct command *quad = next;
			if (texture && quad->op == OP_BIND_TEXTURE && quad->a[0] == GL_TEXTURE_2D && quad->a[1] == texture)
				++quad;
			if (end - quad < VGUI_TEXT_SLOTS || quad->op != OP_VGUI_TEXT ||
			    quad->a[0] != color || quad->a[1] != guest_vertices) break;
			if (*can_merge < 0) *can_merge = !compiling_list && vgui_text_arrays();
			if (!*can_merge) break;
			memcpy(vertices + glyphs * 4, (const uint8_t *)quad + offsetof(struct vgui_text_record, vertices),
			       sizeof vertices[0] * 4);
			++glyphs;
			next = quad + VGUI_TEXT_SLOTS;
		}
	}
	vgui_text_state(color);
	vgui_text_pointers(*array_buffer ? G2H(guest_vertices) : vertices);
	glDrawArrays(GL_QUADS, 0, glyphs * 4);
	if (!*array_buffer) vgui_text_pointers(G2H(guest_vertices));
	if (filt_enable(GL_BLEND, 0)) glDisable(GL_BLEND);
	if (stats) {
		bstats_text_glyphs += glyphs;
		bstats_text_draws++;
	}
	return next;
}

static void flush(void)
{
	if(filt.ctx!=context) { filt.ctx=context; filt_reset(); }
	int stats=bstats_on();
	double t0=0;
	if(stats){double now=bstats_now();if(!bstats_epoch)bstats_epoch=now;t0=now;}
	struct command *end=G2H(rec->write);
	GLint vgui_array_buffer = -1;
	int vgui_can_merge = -1;
	for(struct command *p=rec->commands;p<end;p++) {
		if (p->op == OP_VGUI_TEXT) {
			p = (struct command *)vgui_text_draw(p, end, &vgui_array_buffer, &vgui_can_merge, stats) - 1;
			continue;
		}
		if (p->op == OP_PARTICLE_TRIANGLE) {
			float origin[3], first[3], second[3];
			const uint32_t color = p[0].a[0];
			memcpy(origin, p[0].a + 1, sizeof origin);
			memcpy(first, p[1].a, sizeof first);
			memcpy(second, p[2].a, sizeof second);
			glColor3ub((GLubyte)color, (GLubyte)(color >> 8), (GLubyte)(color >> 16));
			glTexCoord2f(0, 0);
			glVertex3fv(origin);
			glTexCoord2f(1, 0);
			glVertex3fv(first);
			glTexCoord2f(0, 1);
			glVertex3fv(second);
			if (stats) {
				bstats_cmds[OP_COLOR3UBV]++;
				bstats_cmds[OP_TEXCOORD2F] += 3;
				bstats_cmds[OP_VERTEX3FV]++;
				bstats_cmds[OP_VERTEX3F] += 2;
			}
			p += 2;
			continue;
		}
		if(stats)bstats_cmds[p->op]++;
		float f[4]; memcpy(f,p->a,sizeof f);
		switch(p->op) {
		case OP_VERTEX3F: case OP_VERTEX3FV: glVertex3fv(f); break;
		case OP_TEXCOORD2F: case OP_TEXCOORD2FV: glTexCoord2fv(f); break;
		case OP_MULTITEXCOORD2FARB: case OP_MULTITEXCOORD2F: glMultiTexCoord2f(p->a[0],f[1],f[2]); break;
		case OP_COLOR4F: case OP_COLOR4FV: glColor4fv(f); break;
		case OP_COLOR3F: case OP_COLOR3FV: glColor3fv(f); break;
		case OP_NORMAL3F: case OP_NORMAL3FV: glNormal3fv(f); break;
		case OP_VERTEX2F: case OP_VERTEX2FV: glVertex2fv(f); break;
		case OP_COLOR4UB: glColor4ub(p->a[0],p->a[1],p->a[2],p->a[3]); break;
		case OP_COLOR4UBV: glColor4ubv((GLubyte *)p->a); break;
		case OP_COLOR3UBV: glColor3ub((GLubyte)p->a[0],(GLubyte)(p->a[0]>>8),(GLubyte)(p->a[0]>>16)); break;
		case OP_BEGIN:
			primitive_watch_step(&replay_primitive, context, 1, p->a[0], compiling_list);
			glBegin(p->a[0]); break;
		case OP_END:
			primitive_watch_step(&replay_primitive, context, 0, 0, compiling_list);
			glEnd(); break;
		case OP_ENABLE: if(p->a[0]==GL_FOG)note_fog_enable(1); if(filt_enable(p->a[0],1)) { glEnable(p->a[0]); filt_issued++; } else filt_skipped++; break;
		case OP_DISABLE: if(p->a[0]==GL_FOG)note_fog_enable(0); if(filt_enable(p->a[0],0)) { glDisable(p->a[0]); filt_issued++; } else filt_skipped++; break;
		case OP_ENABLE_CLIENT_STATE: glEnableClientState(p->a[0]); vgui_can_merge = -1; break;
		case OP_DISABLE_CLIENT_STATE: glDisableClientState(p->a[0]); vgui_can_merge = -1; break;
		case OP_BIND_TEXTURE: {
			int u=filt_unit();
			if(p->a[0]==GL_TEXTURE_2D && u>=0) {
				if(filt.bound_ok[u] && filt.bound[u]==p->a[1]) { filt_skipped++; break; }
				filt.bound_ok[u]=1; filt.bound[u]=p->a[1];
			}
			glBindTexture(p->a[0],p->a[1]); filt_issued++; break;
		}
		case OP_ACTIVE_TEXTURE_ARB: if(filt.unit_ok && filt.unit==p->a[0]) { filt_skipped++; break; } filt.unit=p->a[0]; filt.unit_ok=1; glActiveTextureARB(p->a[0]); filt_issued++; break;
		case OP_ACTIVE_TEXTURE: if(filt.unit_ok && filt.unit==p->a[0]) { filt_skipped++; break; } filt.unit=p->a[0]; filt.unit_ok=1; glActiveTexture(p->a[0]); filt_issued++; break;
		case OP_TEX_ENVF: case OP_TEX_ENVI: {
			GLint v=p->op==OP_TEX_ENVF?(GLint)fbits(p->a[2]):(GLint)p->a[2];
			int u=filt_unit();
			if(p->a[0]==GL_TEXTURE_ENV && p->a[1]==GL_TEXTURE_ENV_MODE && u>=0) {
				if(filt.env_ok[u] && filt.env_mode[u]==v) { filt_skipped++; break; }
				filt.env_ok[u]=1; filt.env_mode[u]=v;
			}
			if(p->op==OP_TEX_ENVF) glTexEnvf(p->a[0],p->a[1],fbits(p->a[2])); else glTexEnvi(p->a[0],p->a[1],(GLint)p->a[2]);
			filt_issued++; break;
		}
		case OP_MATRIX_MODE: glMatrixMode(p->a[0]); matrix_mode=p->a[0]; break;
		case OP_LOAD_IDENTITY: glLoadIdentity(); mat_identity(); break;
		case OP_PUSH_MATRIX: glPushMatrix(); mat_push(); break;
		case OP_POP_MATRIX: glPopMatrix(); mat_pop(); break;
		case OP_TRANSLATEF: {
			float x=fbits(p->a[0]),y=fbits(p->a[1]),z=fbits(p->a[2]);
			glTranslatef(x,y,z); mat_translate(x,y,z); break;
		}
		case OP_ROTATEF: {
			float a=fbits(p->a[0]),x=fbits(p->a[1]),y=fbits(p->a[2]),z=fbits(p->a[3]);
			glRotatef(a,x,y,z); mat_rotate(a,x,y,z); break;
		}
		case OP_SCALEF: {
			float x=fbits(p->a[0]),y=fbits(p->a[1]),z=fbits(p->a[2]);
			glScalef(x,y,z); mat_scale(x,y,z); break;
		}
		case OP_DEPTH_MASK: { int8_t v=(p->a[0]&0xff)!=0; if(filt.depthmask==v) { filt_skipped++; break; } filt.depthmask=v; glDepthMask((GLboolean)(p->a[0]&0xff)); filt_issued++; break; }
		case OP_COLOR_MASK: glColorMask(p->a[0]&0xff,p->a[1]&0xff,p->a[2]&0xff,p->a[3]&0xff); break;
		case OP_ALPHA_FUNC: if(filt.alpha_ok && filt.alpha_f==p->a[0] && filt.alpha_ref==p->a[1]) { filt_skipped++; break; } filt.alpha_ok=1; filt.alpha_f=p->a[0]; filt.alpha_ref=p->a[1]; glAlphaFunc(p->a[0],fbits(p->a[1])); filt_issued++; break;
		case OP_BLEND_FUNC: if(filt.blend_ok && filt.blend_s==p->a[0] && filt.blend_d==p->a[1]) { filt_skipped++; break; } filt.blend_ok=1; filt.blend_s=p->a[0]; filt.blend_d=p->a[1]; glBlendFunc(p->a[0],p->a[1]); filt_issued++; break;
		case OP_DEPTH_FUNC: if(filt.depthfunc_ok && filt.depthfunc==p->a[0]) { filt_skipped++; break; } filt.depthfunc_ok=1; filt.depthfunc=p->a[0]; glDepthFunc(p->a[0]); filt_issued++; break;
		case OP_CULL_FACE: if(filt.cullface_ok && filt.cullface==p->a[0]) { filt_skipped++; break; } filt.cullface_ok=1; filt.cullface=p->a[0]; glCullFace(p->a[0]); filt_issued++; break;
		case OP_FRONT_FACE: glFrontFace(p->a[0]); break;
		case OP_POLYGON_MODE: glPolygonMode(p->a[0],p->a[1]); break;
		case OP_SHADE_MODEL: if(filt.shade_ok && filt.shade==p->a[0]) { filt_skipped++; break; } filt.shade_ok=1; filt.shade=p->a[0]; glShadeModel(p->a[0]); filt_issued++; break;
		case OP_HINT: glHint(p->a[0],p->a[1]); break;
		case OP_LINE_WIDTH: glLineWidth(fbits(p->a[0])); break;
		case OP_POINT_SIZE: glPointSize(fbits(p->a[0])); break;
		case OP_POLYGON_OFFSET: glPolygonOffset(fbits(p->a[0]),fbits(p->a[1])); break;
		case OP_TEX_PARAMETERI: glTexParameteri(p->a[0],p->a[1],(GLint)p->a[2]); break;
		case OP_TEX_PARAMETERF: glTexParameterf(p->a[0],p->a[1],fbits(p->a[2])); break;
		case OP_FOGF: glFogf(p->a[0],fbits(p->a[1])); break;
		case OP_FOGI: glFogi(p->a[0],(GLint)p->a[1]); break;
		// The last word can be an array-buffer offset or a guest address. The
		// host call captures the binding and client unit in effect at this point.
		case OP_VERTEX_POINTER: glVertexPointer((GLint)p->a[0],p->a[1],(GLsizei)p->a[2],G2H(p->a[3])); break;
		case OP_TEXCOORD_POINTER: glTexCoordPointer((GLint)p->a[0],p->a[1],(GLsizei)p->a[2],G2H(p->a[3])); break;
		}
	}
	if(stats){double now=bstats_now();bstats_flushes++;bstats_total_cmds+=end-rec->commands;bstats_ns+=(uint64_t)((now-t0)*1e9);bstats_report(now);}
	rec->write=rec_base;
}

// Called before every ordinary host call; also drains the queue when full.
// Every hook below is a no-op unless MAC32_GL_BATCH=1: they run on every GL call.
static int batch_on(void)
{
	static int on=-1;
	if(on<0){const char *e=getenv("MAC32_GL_BATCH");on=e&&!strcmp(e,"1");}
	return on;
}

static void (*texture_invalidate)(void);
static int (*texture_matches)(uint32_t);
static int texture_framebuffer_seen;

enum { WATCH_ATTACHMENTS = 18 };
struct watch_framebuffer {
	uintptr_t context_id;
	uint32_t framebuffer;
	uint32_t texture[WATCH_ATTACHMENTS];
	int known;
};

static void watch_framebuffer_unknown(struct watch_framebuffer *s, uintptr_t context_id)
{
	memset(s, 0, sizeof *s);
	s->context_id = context_id;
}

/* A caller may mark a nonzero framebuffer known only after proving its
   complete attachment state, for example immediately after fresh creation. */
static void watch_framebuffer_bind(struct watch_framebuffer *s, uintptr_t context_id,
	uint32_t framebuffer, int complete)
{
	if (s->context_id != context_id || s->framebuffer != framebuffer) {
		watch_framebuffer_unknown(s, context_id);
		s->framebuffer = framebuffer;
		s->known = context_id && (!framebuffer || complete);
	} else if (!context_id) s->known = 0;
}

static void watch_framebuffer_attachment(struct watch_framebuffer *s,
	unsigned slot, uint32_t texture)
{
	if (!s->known || !s->framebuffer || slot >= WATCH_ATTACHMENTS) {
		s->known = 0;
		return;
	}
	s->texture[slot] = texture;
}

/* -1 means unknown, 0 means no alias, 1 means the texture is attached. */
static int watch_framebuffer_alias(const struct watch_framebuffer *s, uint32_t texture)
{
	if (!s->known || !texture) return -1;
	if (!s->framebuffer) return 0;
	for (unsigned i = 0; i < WATCH_ATTACHMENTS; i++)
		if (s->texture[i] == texture) return 1;
	return 0;
}

static _Thread_local struct watch_framebuffer texture_snapshot;

static void texture_snapshot_refresh(void)
{
	CGLContextObj ctx = CGLGetCurrentContext();
	watch_framebuffer_unknown(&texture_snapshot, (uintptr_t)ctx);
	if (!ctx || replay_primitive.context != ctx || replay_primitive.active != 0) return;
	const char *version = (const char *)glGetString(GL_VERSION);
	const char *ext = (const char *)glGetString(GL_EXTENSIONS);
	if (!version || version[0] != '2' || !ext || !strstr(ext, "GL_EXT_framebuffer_object")) return;
	GLint fbo = -1, max = -1;
	glGetIntegerv(GL_FRAMEBUFFER_BINDING_EXT, &fbo);
	if (fbo < 0) return;
	watch_framebuffer_bind(&texture_snapshot, (uintptr_t)ctx, (uint32_t)fbo, 1);
	texture_snapshot.known = 1;
	if (!fbo) return;
	glGetIntegerv(GL_MAX_COLOR_ATTACHMENTS_EXT, &max);
	if (max < 0 || max > 16) { texture_snapshot.known = 0; return; }
	for (int i = 0; i < max + 2; i++) {
		GLenum attachment = i < max ? GL_COLOR_ATTACHMENT0_EXT + i :
			(i == max ? GL_DEPTH_ATTACHMENT_EXT : GL_STENCIL_ATTACHMENT_EXT);
		GLint type = -1, name = -1;
		glGetFramebufferAttachmentParameterivEXT(GL_FRAMEBUFFER_EXT, attachment,
			GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE_EXT, &type);
		if (type == GL_NONE || type == GL_RENDERBUFFER_EXT) continue;
		if (type != GL_TEXTURE) { texture_snapshot.known = 0; return; }
		glGetFramebufferAttachmentParameterivEXT(GL_FRAMEBUFFER_EXT, attachment,
			GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME_EXT, &name);
		if (name <= 0) { texture_snapshot.known = 0; return; }
		texture_snapshot.texture[i < max ? i : 16 + i - max] = (uint32_t)name;
	}
}

void gl_texture_observe(const struct hfn *h, const uint32_t *args)
{
	if (!texture_invalidate) return;
	CGLContextObj ctx = CGLGetCurrentContext();
	if (!strcmp(h->name, "_CGLDestroyContext") || !strcmp(h->name, "_SDL_GL_DeleteContext")) {
		watch_framebuffer_unknown(&texture_snapshot, 0);
		replay_primitive.context = NULL;
		replay_primitive.active = -1;
		return;
	}
	if (!strcmp(h->name, "_glBegin")) primitive_watch_step(&replay_primitive, ctx, 1, args[0], compiling_list);
	else if (!strcmp(h->name, "_glEnd")) {
		primitive_watch_step(&replay_primitive, ctx, 0, 0, compiling_list);
		if (!texture_snapshot.known || texture_snapshot.context_id != (uintptr_t)ctx) texture_snapshot_refresh();
	}
	if (!strncmp(h->name, "_glBindFramebuffer", 18) ||
	    !strncmp(h->name, "_glFramebuffer", 14) || !strncmp(h->name, "_glDeleteFramebuffers", 21))
		texture_snapshot_refresh();
}

void gl_texture_watch(void (*invalidate)(void))
{
	texture_invalidate = invalidate;
	texture_framebuffer_seen = 0;
	watch_framebuffer_unknown(&texture_snapshot, 0);
}

void gl_texture_watch_target(int (*matches)(uint32_t)) { texture_matches = matches; }

static int texture_mutation(const char *name)
{
	static const char *const prefixes[] = { "_glTexImage", "_glTexSubImage",
		"_glCopyTexImage", "_glCopyTexSubImage", "_glCompressedTexImage",
		"_glCompressedTexSubImage", "_glFramebufferTexture" };
	for (unsigned i = 0; i < sizeof prefixes / sizeof prefixes[0]; i++)
		if (!strncmp(name, prefixes[i], strlen(prefixes[i]))) return 1;
	return !strcmp(name, "_glDeleteTextures") || !strcmp(name, "_glCallList") ||
		!strcmp(name, "_glCallLists") || !strcmp(name, "_CGLDestroyContext") ||
		!strcmp(name, "_SDL_GL_DeleteContext");
}

void gl_batch_before(const char *name)
{
	if (texture_invalidate && texture_matches) {
		CGLContextObj ctx = CGLGetCurrentContext();
		int invalidate = !ctx || texture_snapshot.context_id != (uintptr_t)ctx || !texture_snapshot.known;
		for (unsigned i = 0; !invalidate && i < WATCH_ATTACHMENTS; i++)
			if (texture_snapshot.texture[i] && texture_matches(texture_snapshot.texture[i])) invalidate = 1;
		if (invalidate) texture_invalidate();
	}
	if(batch_on() && rec && have_owner && atomic_load(&rec->active) &&
	   rec->write!=rec_base && pthread_main_np()) {
		if(bstats_on())bstats_trigger(name);
		CGLContextObj current=CGLGetCurrentContext();
		if (texture_invalidate && current != context) texture_invalidate();
		if(current!=context)CGLSetCurrentContext(context);
		flush();
		if(current!=context)CGLSetCurrentContext(current);
	}
	if (texture_invalidate) {
		if (!strncmp(name, "_glBindFramebuffer", 18) ||
		    !strncmp(name, "_glFramebufferTexture", 21)) texture_framebuffer_seen = 1;
		if ((!texture_matches && texture_framebuffer_seen) || texture_mutation(name)) texture_invalidate();
	}
}

// Serve repeated fog/matrix queries without a round-trip into the GL engine.
int gl_state_cache_query(const char *name,const uint32_t *args,uint32_t *out)
{
	if(!batch_on())return 0;
	if(!pthread_main_np())return 0;
	if(!strcmp(name,"_glIsEnabled") && args[0]==GL_FOG) {
		CGLContextObj current=CGLGetCurrentContext();
		if(current!=cache_context) { cache_context=current; fog_valid=0; mat_reset(); }
		if(fog_valid) { *out=(uint32_t)fog_value; return 1; }
	} else if(!strcmp(name,"_glGetFloatv") &&
	          (args[0]==GL_MODELVIEW_MATRIX || args[0]==GL_PROJECTION_MATRIX)) {
		CGLContextObj current=CGLGetCurrentContext();
		if(current!=cache_context) { cache_context=current; fog_valid=0; mat_reset(); }
		struct matstack *s=args[0]==GL_MODELVIEW_MATRIX?&mvstack:&pjstack;
		if(s->valid[s->top]) {
			memcpy(G2H(args[1]),s->m[s->top],16*sizeof(float));
			return 1;
		}
	}
	return 0;
}

static int pure_gl_call(const char *n)
{
	static const char *const pure[]={"_glDrawArrays","_glDrawElements","_glDrawRangeElements","_glIsEnabled",
		"_glGetFloatv","_glGetIntegerv","_glGetBooleanv","_glGetError","_glVertexPointer","_glTexCoordPointer",
		"_glColorPointer","_glNormalPointer","_glClientActiveTextureARB","_glClientActiveTexture","_glFinish",
		"_glFlush","_glReadPixels","_glClear","_glClearColor","_glViewport","_glScissor","_glLoadMatrixf",
		"_glLoadMatrixd","_glMultMatrixf","_glMultMatrixd","_glTexImage2D","_glTexSubImage2D","_glGetString",
		"_glColorTableEXT","_glLockArraysEXT","_glUnlockArraysEXT","_glPixelStorei","_glLightfv","_glLightModelfv",
		"_glFogfv","_glFogiv","_glColor4fv_unused"};
	for(unsigned i=0;i<sizeof pure/sizeof pure[0];i++) if(!strcmp(n,pure[i])) return 1;
	return 0;
}

void gl_batch_after(const struct hfn *h,const uint32_t *args,uint32_t result)
{
	if(!batch_on())return;
	if(h->gl && !pure_gl_call(h->name)) filt_reset();
	if(!pthread_main_np())return;
	const char *name=h->name;
	if(h->gl) {
		int isnew=!strcmp(name,"_glNewList"), isend=!strcmp(name,"_glEndList");
		if(isnew) {
			compiling_list=args[1]!=0;
			compiling_executes=args[1]==GL_COMPILE_AND_EXECUTE;
		}
		int executes=!compiling_list || compiling_executes;
		if(!strcmp(name,"_glIsEnabled")) {
			if(args[0]==GL_FOG) { fog_valid=1; fog_value=(int)(result&0xff); }
		} else if(!strcmp(name,"_glGetFloatv")) {
			struct matstack *ms=args[0]==GL_MODELVIEW_MATRIX?&mvstack:
			                    args[0]==GL_PROJECTION_MATRIX?&pjstack:NULL;
			if(ms && ms->top>=0 && ms->top<MAT_DEPTH) {
				memcpy(ms->m[ms->top],G2H(args[1]),16*sizeof(float));
				ms->valid[ms->top]=1;
			}
		} else if(!strcmp(name,"_glEnable") || !strcmp(name,"_glDisable")) {
			if(args[0]==GL_FOG && executes) note_fog_enable(!strcmp(name,"_glEnable"));
		} else if(!strcmp(name,"_glMatrixMode")) {
			if(executes) matrix_mode=args[0];
		} else if(!strcmp(name,"_glLoadIdentity")) {
			if(executes) mat_identity();
		} else if(!strcmp(name,"_glLoadMatrixf")) {
			if(executes) mat_load(G2H(args[0]));
		} else if(!strcmp(name,"_glLoadMatrixd")) {
			if(executes) { const double *d=G2H(args[0]); float v[16]; for(int i=0;i<16;i++)v[i]=(float)d[i]; mat_load(v); }
		} else if(!strcmp(name,"_glMultMatrixf")) {
			if(executes) mat_mul(G2H(args[0]));
		} else if(!strcmp(name,"_glMultMatrixd")) {
			if(executes) { const double *d=G2H(args[0]); float v[16]; for(int i=0;i<16;i++)v[i]=(float)d[i]; mat_mul(v); }
		} else if(!strcmp(name,"_glTranslatef")) {
			if(executes) mat_translate(fbits(args[0]),fbits(args[1]),fbits(args[2]));
		} else if(!strcmp(name,"_glTranslated")) {
			if(executes) mat_translate((float)dbits(args[0],args[1]),(float)dbits(args[2],args[3]),(float)dbits(args[4],args[5]));
		} else if(!strcmp(name,"_glScalef")) {
			if(executes) mat_scale(fbits(args[0]),fbits(args[1]),fbits(args[2]));
		} else if(!strcmp(name,"_glScaled")) {
			if(executes) mat_scale((float)dbits(args[0],args[1]),(float)dbits(args[2],args[3]),(float)dbits(args[4],args[5]));
		} else if(!strcmp(name,"_glRotatef")) {
			if(executes) mat_rotate(fbits(args[0]),fbits(args[1]),fbits(args[2]),fbits(args[3]));
		} else if(!strcmp(name,"_glRotated")) {
			if(executes) mat_rotate((float)dbits(args[0],args[1]),(float)dbits(args[2],args[3]),(float)dbits(args[4],args[5]),(float)dbits(args[6],args[7]));
		} else if(!strcmp(name,"_glFrustum")) {
			if(executes) mat_frustum(dbits(args[0],args[1]),dbits(args[2],args[3]),dbits(args[4],args[5]),dbits(args[6],args[7]),dbits(args[8],args[9]),dbits(args[10],args[11]));
		} else if(!strcmp(name,"_glOrtho")) {
			if(executes) mat_ortho(dbits(args[0],args[1]),dbits(args[2],args[3]),dbits(args[4],args[5]),dbits(args[6],args[7]),dbits(args[8],args[9]),dbits(args[10],args[11]));
		} else if(!strcmp(name,"_glPushMatrix")) {
			if(executes) mat_push();
		} else if(!strcmp(name,"_glPopMatrix")) {
			if(executes) mat_pop();
		} else if(matrix_mutator(name)) {
			if(executes) mat_invalidate_active();
		} else if(!strcmp(name,"_glPopAttrib") || !strcmp(name,"_glCallList") || !strcmp(name,"_glCallLists")) {
			if(executes) {
				invalidate_fog();
				if(strcmp(name,"_glPopAttrib")) {
					memset(mvstack.valid,0,sizeof mvstack.valid);
					memset(pjstack.valid,0,sizeof pjstack.valid);
					matrix_mode=0;
				}
			}
		}
		if(isend) { compiling_list=0; compiling_executes=0; }
	}
	if(!rec)return;
	if(!have_owner) {
		g32 lo=0,hi=0; cpu_guest_stack_bounds(&lo,&hi);
		if(lo<hi) { rec->stack_lo=lo; rec->stack_hi=hi; have_owner=1; }
	}
	if(compiling_list) {
		if(atomic_exchange(&rec->active,0)) context=NULL;
		return;
	}
	CGLContextObj current=CGLGetCurrentContext();
	if(atomic_load(&rec->active) && current!=context) {
		atomic_store(&rec->active,0);
		context=NULL;
	}
	if(!atomic_load(&rec->active) && h->gl && current && have_owner && rec->stack_lo<rec->stack_hi) {
		context=current;
		atomic_store(&rec->active,1);
	}
}

// Emit only caller-saved register operations. Guest stack range gates recording
// to the owner thread; vector data is copied now, before the caller can reuse it.
g32 gl_batch_stub(const char *name,g32 fallback)
{
	const char *enabled=getenv("MAC32_GL_BATCH");
	if(!enabled || strcmp(enabled,"1"))return fallback;
	unsigned op;
	for(op=0;op<NOPS;op++)if(!strcmp(name,ops[op].name))break;
	if(op==NOPS)return fallback;
	if(!rec) {
		if(getenv("MAC32_GL_BATCH_STATS")) atexit(filt_dump);
		rec=G2H(low_pages(sizeof *rec,PROT_READ|PROT_WRITE));
		rec_base=H2G(rec->commands);
		rec->write=rec_base;
	}
	g32 code=low_pages(256,PROT_READ|PROT_WRITE|PROT_EXEC);
	uint8_t *base=G2H(code),*p=base,*branches[4];
#define BYTE(x) (*p++=(x))
#define IMM(x) do { uint32_t v=(x);memcpy(p,&v,4);p+=4; } while(0)
#define BRANCH(i,cc) do { BYTE(0x0f);BYTE(cc);branches[i]=p;IMM(0); } while(0)
	BYTE(0x89);BYTE(0xe0);                         // mov eax,esp
	BYTE(0x3b);BYTE(0x05);IMM(H2G(&rec->stack_lo)); // cmp eax,[stack_lo]
	BRANCH(0,0x82);                              // jb fallback
	BYTE(0x3b);BYTE(0x05);IMM(H2G(&rec->stack_hi));
	BRANCH(1,0x83);                              // jae fallback
	BYTE(0x83);BYTE(0x3d);IMM(H2G(&rec->active));BYTE(1);
	BRANCH(2,0x85);                              // jne fallback
	BYTE(0xa1);IMM(H2G(&rec->write));             // mov eax,[write]
	BYTE(0x3d);IMM(H2G(rec->commands+CAPACITY));
	BRANCH(3,0x83);
	BYTE(0xc7);BYTE(0x00);IMM(op);                // mov [eax],op
	if(ops[op].bytes) {
		BYTE(0x8b);BYTE(0x54);BYTE(0x24);BYTE(4); // mov edx,[esp+4]
		BYTE(0xc7);BYTE(0x40);BYTE(4);IMM(0); // zero the packed color word
		for(unsigned i=0;i<ops[op].bytes;i++) {
			BYTE(0x0f);BYTE(0xb6);BYTE(0x4a);BYTE(i); // movzx ecx,byte [edx+i]
			BYTE(0x88);BYTE(0x48);BYTE(4+i); // mov [eax+4+i],cl
		}
	} else {
	if(ops[op].vector) { BYTE(0x8b);BYTE(0x54);BYTE(0x24);BYTE(4); }
	for(unsigned i=0;i<ops[op].words;i++) {
		if(ops[op].vector) { BYTE(0x8b);BYTE(0x4a);BYTE(i*4); } // mov ecx,[edx+i*4]
		else { BYTE(0x8b);BYTE(0x4c);BYTE(0x24);BYTE(4+i*4); }
		BYTE(0x89);BYTE(0x48);BYTE(4+i*4);        // mov [eax+4+i*4],ecx
	}
	}
	BYTE(0x83);BYTE(0xc0);BYTE(sizeof(struct command));
	BYTE(0xa3);IMM(H2G(&rec->write));BYTE(0xc3);
	for(unsigned i=0;i<4;i++) { int32_t rel=p-(branches[i]+4);memcpy(branches[i],&rel,4); }
	BYTE(0xe9);IMM(fallback-(code+(g32)(p-base)+4));
#undef BYTE
#undef IMM
#undef BRANCH
	return code;
}

g32 gl_batch_vgui_text_stub(void)
{
	if (!rec || !batch_on()) return 0;
	g32 code = low_pages(256, PROT_READ | PROT_WRITE | PROT_EXEC);
	uint8_t *p = G2H(code), *branches[4];
#define BYTE(x) (*p++ = (x))
#define IMM(x) do { uint32_t v = (x); memcpy(p, &v, 4); p += 4; } while (0)
#define JCC(i, op) do { BYTE(op); branches[i] = p++; } while (0)
	BYTE(0x89); BYTE(0xe0);                         // mov eax,esp
	BYTE(0x3b); BYTE(0x05); IMM(H2G(&rec->stack_lo)); // cmp eax,[stack_lo]
	JCC(0, 0x72);                                 // jb fallback
	BYTE(0x3b); BYTE(0x05); IMM(H2G(&rec->stack_hi));
	JCC(1, 0x73);                                 // jae fallback
	BYTE(0x83); BYTE(0x3d); IMM(H2G(&rec->active)); BYTE(1);
	JCC(2, 0x75);                                 // jne fallback
	BYTE(0xa1); IMM(H2G(&rec->write));              // mov eax,[write]
	BYTE(0x3d); IMM(H2G(rec->commands + CAPACITY - VGUI_TEXT_SLOTS));
	JCC(3, 0x77);                                 // ja fallback
	BYTE(0xc7); BYTE(0x00); IMM(OP_VGUI_TEXT);      // mov [eax],op
	BYTE(0x8b); BYTE(0x54); BYTE(0x24); BYTE(4);    // mov edx,[esp+4]
	BYTE(0x8b); BYTE(0x4c); BYTE(0x24); BYTE(8);    // mov ecx,[esp+8]
	BYTE(0x89); BYTE(0x48); BYTE(4);                // mov [eax+4],ecx
	BYTE(0x89); BYTE(0x50); BYTE(8);                // mov [eax+8],edx
	for (unsigned i = 0; i < 4; ++i) {
		BYTE(0x0f); BYTE(0x10); BYTE(0x42); BYTE(16 * i);       // movups xmm0,[edx+i*16]
		BYTE(0x0f); BYTE(0x11); BYTE(0x40); BYTE(16 + 16 * i);  // movups [eax+16+i*16],xmm0
	}
	BYTE(0x83); BYTE(0xc0); BYTE(sizeof(struct vgui_text_record));
	BYTE(0xa3); IMM(H2G(&rec->write));               // mov [write],eax
	BYTE(0xb8); IMM(1); BYTE(0xc3);                  // return 1
	for (unsigned i = 0; i < 4; ++i) *branches[i] = p - (branches[i] + 1);
	BYTE(0x31); BYTE(0xc0); BYTE(0xc3);             // return 0, queue untouched
#undef JCC
#undef IMM
#undef BYTE
	return code;
}

int gl_batch_particle_queue(struct gl_particle_queue *queue)
{
	if (!rec) return 0;
	*queue = (struct gl_particle_queue) {
		.base = H2G(rec),
		.last = H2G(rec->commands + CAPACITY - 3),
		.opcode = OP_PARTICLE_TRIANGLE,
	};
	return 1;
}

static int test_particle_triangle(void)
{
	if (!rec) return 1;
	struct command baseline[] = {
		{OP_BEGIN, {GL_TRIANGLES}},
		{OP_COLOR3UBV, {0xe517729e}},
		{OP_TEXCOORD2F, {0, 0}},
		{OP_VERTEX3FV, {0xbf400000, 0xbf400000, 0}},
		{OP_TEXCOORD2F, {0x3f800000, 0}},
		{OP_VERTEX3F, {0x3f400000, 0xbf400000, 0}},
		{OP_TEXCOORD2F, {0, 0x3f800000}},
		{OP_VERTEX3F, {0, 0x3f400000, 0}},
		{OP_END, {0}},
	};
	struct command packed[] = {
		baseline[0],
		{OP_PARTICLE_TRIANGLE, {0xe517729e, 0xbf400000, 0xbf400000, 0}},
		{0, {0x3f400000, 0xbf400000, 0}},
		{0, {0, 0x3f400000, 0}},
		baseline[8],
	};
	unsigned char pixels[2][16 * 16 * 4];
	GLfloat color[2][4], uv[2][4];
	const struct command *commands[] = {baseline, packed};
	const size_t sizes[] = {sizeof baseline, sizeof packed};
	for (unsigned i = 0; i < 2; ++i) {
		glClear(GL_COLOR_BUFFER_BIT);
		memcpy(rec->commands, commands[i], sizes[i]);
		rec->write = rec_base + sizes[i];
		flush();
		glReadPixels(0, 0, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE, pixels[i]);
		glGetFloatv(GL_CURRENT_COLOR, color[i]);
		glGetFloatv(GL_CURRENT_TEXTURE_COORDS, uv[i]);
		if (glGetError() != GL_NO_ERROR) return 0;
	}
	return pixels[0][4 * (8 * 16 + 8)] == 0x9e &&
	       !memcmp(pixels[0], pixels[1], sizeof pixels[0]) &&
	       !memcmp(color[0], color[1], sizeof color[0]) &&
	       !memcmp(uv[0], uv[1], sizeof uv[0]);
}

static int test_array_pointers(GLuint buffer)
{
	g32 bind=host_lookup("_glBindBuffer"),unit=host_lookup("_glClientActiveTexture");
	g32 vertex=host_lookup("_glVertexPointer"),texcoord=host_lookup("_glTexCoordPointer");
	g32 draw=host_lookup("_glDrawArrays");
	g32 data=gcalloc(3,sizeof(GLfloat));
	int ok=1;

	// A buffer offset of zero must be recorded without dereferencing it.
	gcall(texcoord,4,2,GL_FLOAT,0,0);
	gcall(vertex,4,3,GL_FLOAT,0,0);
	if(batch_on() && (!rec || rec->write!=rec_base+2*sizeof(struct command)))ok=0;
	gcall(bind,2,GL_ARRAY_BUFFER,0);
	GLint vertex_buffer=0,texcoord_buffer=0;
	glGetIntegerv(GL_VERTEX_ARRAY_BUFFER_BINDING,&vertex_buffer);
	glGetIntegerv(GL_TEXTURE_COORD_ARRAY_BUFFER_BINDING,&texcoord_buffer);
	if(vertex_buffer!=(GLint)buffer || texcoord_buffer!=(GLint)buffer)ok=0;

	gcall(texcoord,4,2,GL_FLOAT,0,data);
	gcall(unit,1,GL_TEXTURE0);
	gcall(texcoord,4,2,GL_FLOAT,0,data+sizeof(GLfloat));
	gcall(unit,1,GL_TEXTURE1);
	void *pointer=NULL;
	glGetPointerv(GL_TEXTURE_COORD_ARRAY_POINTER,&pointer);
	if(pointer!=G2H(data))ok=0;
	gcall(unit,1,GL_TEXTURE0);
	glGetPointerv(GL_TEXTURE_COORD_ARRAY_POINTER,&pointer);
	if(pointer!=G2H(data+sizeof(GLfloat)))ok=0;

	gcall(vertex,4,3,GL_FLOAT,0,data);
	gcall(draw,3,GL_POINTS,0,0);
	glGetPointerv(GL_VERTEX_ARRAY_POINTER,&pointer);
	glGetIntegerv(GL_VERTEX_ARRAY_BUFFER_BINDING,&vertex_buffer);
	if(pointer!=G2H(data) || vertex_buffer || (rec && rec->write!=rec_base))ok=0;
	if(glGetError()!=GL_NO_ERROR)ok=0;
	glVertexPointer(3,GL_FLOAT,0,NULL);
	glTexCoordPointer(2,GL_FLOAT,0,NULL);
	gcall(unit,1,GL_TEXTURE1);
	glTexCoordPointer(2,GL_FLOAT,0,NULL);
	gfree(data);
	if(!ok)fprintf(stderr,"GL array pointer batching or ordering failed\n");
	return ok;
}

static int test_vgui_text(void)
{
	if (!rec) return 1;
	const float quads[2][4][4] = {
		{{0,0,-1,-1}, {1,0,0.5,-1}, {1,1,0.5,0.5}, {0,1,-1,0.5}},
		{{0,0,-0.5,-0.5}, {1,0,1,-0.5}, {1,1,1,1}, {0,1,-0.5,1}},
	};
	const uint32_t color = 0x80e169b8;
	const uint8_t atlas[] = {255,153,85,255, 115,255,155,205,
	                         85,102,255,172, 238,187,255,225};
	GLuint texture;
	glGenTextures(1, &texture);
	gcall(host_lookup("_glActiveTexture"), 1, GL_TEXTURE0);
	gcall(host_lookup("_glBindTexture"), 2, GL_TEXTURE_2D, texture);
	gcall(host_lookup("_glFinish"), 0);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, atlas);
	glClientActiveTexture(GL_TEXTURE1);
	glDisableClientState(GL_TEXTURE_COORD_ARRAY);
	glClientActiveTexture(GL_TEXTURE0);
	glDisableClientState(GL_COLOR_ARRAY);

	uint8_t pixels[2][16 * 16 * 4];
	glClear(GL_COLOR_BUFFER_BIT);
	for (unsigned i = 0; i < 2; ++i) {
		glEnableClientState(GL_VERTEX_ARRAY);
		glEnableClientState(GL_TEXTURE_COORD_ARRAY);
		glEnable(GL_TEXTURE_2D);
		glEnable(GL_BLEND);
		glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
		glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		glColor4ub(0xb8, 0x69, 0xe1, 0x80);
		glVertexPointer(2, GL_FLOAT, sizeof quads[i][0], &quads[i][0][2]);
		glTexCoordPointer(2, GL_FLOAT, sizeof quads[i][0], &quads[i][0][0]);
		glDrawArrays(GL_QUADS, 0, 4);
		glDisable(GL_BLEND);
	}
	glReadPixels(0, 0, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE, pixels[0]);

	glClear(GL_COLOR_BUFFER_BIT);
	g32 original = gcalloc(1, sizeof quads[0]);
	g32 record = gl_batch_vgui_text_stub();
	for (unsigned i = 0; i < 2; ++i) {
		memcpy(G2H(original), quads[i], sizeof quads[i]);
		if (!gcall(record, 2, original, color)) {
			gfree(original);
			glDeleteTextures(1, &texture);
			return 0;
		}
	}
	GLint buffer = -1;
	int can_merge = -1;
	const struct command *end = G2H(rec->write);
	const struct command *next = vgui_text_draw(rec->commands, end, &buffer, &can_merge, 0);
	rec->write = rec_base;
	glReadPixels(0, 0, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE, pixels[1]);
	void *vertex, *uv;
	glGetPointerv(GL_VERTEX_ARRAY_POINTER, &vertex);
	glGetPointerv(GL_TEXTURE_COORD_ARRAY_POINTER, &uv);
	int ok = next == end && can_merge == 1 && pixels[0][0] != 0 &&
	         !memcmp(pixels[0], pixels[1], sizeof pixels[0]) &&
	         vertex == G2H(original + 8) && uv == G2H(original) &&
	         !glIsEnabled(GL_BLEND) && glGetError() == GL_NO_ERROR;
	struct command *second = rec->commands + VGUI_TEXT_SLOTS;
	second->a[0] ^= 1;
	if (vgui_text_draw(rec->commands, end, &buffer, &can_merge, 0) != second) ok = 0;
	second->a[0] ^= 1;
	memmove(second + 1, second, VGUI_TEXT_SLOTS * sizeof *second);
	*second = (struct command){OP_BIND_TEXTURE, {GL_TEXTURE_2D, texture}};
	if (vgui_text_draw(rec->commands, end + 1, &buffer, &can_merge, 0) != end + 1) ok = 0;
	second->a[1] = 0;
	if (vgui_text_draw(rec->commands, end + 1, &buffer, &can_merge, 0) != second) ok = 0;
	gfree(original);
	glDeleteTextures(1, &texture);
	return ok && glGetError() == GL_NO_ERROR;
}

// Optional offscreen test, run through the same guest stubs used by games.
static unsigned texture_watch_test_count;
static void texture_watch_test_notify(void) { texture_watch_test_count++; }
static uint32_t texture_watch_test_target;
static int texture_watch_test_matches(uint32_t texture) { return texture == texture_watch_test_target; }

int gl_batch_test(struct image *img)
{
	struct primitive_watch primitive = {0};
	CGLContextObj c1 = (CGLContextObj)(uintptr_t)1, c2 = (CGLContextObj)(uintptr_t)2;
	primitive_watch_step(&primitive, c1, 1, GL_TRIANGLES, 0);
	if (primitive.active != -1) return 0;
	primitive_watch_step(&primitive, c1, 0, 0, 0);
	primitive_watch_step(&primitive, c1, 1, GL_POLYGON + 1, 0);
	if (primitive.active != 0) return 0;
	primitive_watch_step(&primitive, c1, 1, GL_TRIANGLES, 0);
	primitive_watch_step(&primitive, c1, 1, GL_LINES, 0);
	if (primitive.active != 1) return 0;
	primitive_watch_step(&primitive, c1, 0, 0, 0);
	if (primitive.active != 0) return 0;
	primitive_watch_step(&primitive, c2, 1, GL_TRIANGLES, 0);
	if (primitive.active != -1) return 0;
	primitive_watch_step(&primitive, c2, 0, 0, 1);
	if (primitive.active != -1) return 0;
	struct watch_framebuffer state = {0};
	watch_framebuffer_bind(&state, 1, 0, 0);
	if (watch_framebuffer_alias(&state, 5) != 0) return 0;
	watch_framebuffer_bind(&state, 1, 9, 1);
	watch_framebuffer_attachment(&state, 0, 7);
	watch_framebuffer_attachment(&state, 16, 8);
	if (watch_framebuffer_alias(&state, 5) != 0 || watch_framebuffer_alias(&state, 7) != 1 ||
	    watch_framebuffer_alias(&state, 8) != 1) return 0;
	watch_framebuffer_attachment(&state, 0, 0);
	if (watch_framebuffer_alias(&state, 7) != 0) return 0;
	watch_framebuffer_bind(&state, 2, 9, 0);
	if (watch_framebuffer_alias(&state, 5) != -1) return 0;
	watch_framebuffer_bind(&state, 2, 10, 1);
	watch_framebuffer_attachment(&state, WATCH_ATTACHMENTS, 5);
	if (watch_framebuffer_alias(&state, 5) != -1) return 0;
	watch_framebuffer_bind(&state, 0, 0, 0);
	if (watch_framebuffer_alias(&state, 5) != -1) return 0;
	static const char *const watched[] = { "_glTexImage2D", "_glTexSubImage2D",
		"_glDeleteTextures", "_glCopyTexSubImage2D", "_glCompressedTexImage2DARB",
		"_glCallList", "_CGLDestroyContext",
		"_SDL_GL_DeleteContext" };
	texture_watch_test_count = 0;
	gl_texture_watch(texture_watch_test_notify);
	for (unsigned i = 0; i < sizeof watched / sizeof watched[0]; i++) gl_batch_before(watched[i]);
	gl_batch_before("_glColor4f");
	unsigned watch_count = texture_watch_test_count;
	gl_batch_before("_glBindFramebufferEXT");
	gl_batch_before("_glColor4f");
	unsigned framebuffer_count = texture_watch_test_count;
	gl_texture_watch(NULL);
	gl_batch_before("_glTexImage2D");
	if (watch_count != sizeof watched / sizeof watched[0] || framebuffer_count != watch_count + 2 ||
	    texture_watch_test_count != framebuffer_count) {
		fprintf(stderr, "texture watch notifications: WRONG\n");
		return 0;
	}
	CGLPixelFormatAttribute attributes[]={kCGLPFAAllowOfflineRenderers,kCGLPFAColorSize,24,0};
	CGLPixelFormatObj format=NULL; GLint count=0;
	CGLContextObj gl=NULL;
	if(CGLChoosePixelFormat(attributes,&format,&count)!=kCGLNoError || !format)return 0;
	CGLError error=CGLCreateContext(format,NULL,&gl); CGLDestroyPixelFormat(format);
	if(error!=kCGLNoError || !gl)return 0;
	CGLContextObj previous=CGLGetCurrentContext();CGLSetCurrentContext(gl);
	GLuint fb,texture;
	glGenTextures(1,&texture);glBindTexture(GL_TEXTURE_2D,texture);
	glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,16,16,0,GL_RGBA,GL_UNSIGNED_BYTE,NULL);
	glGenFramebuffersEXT(1,&fb);glBindFramebufferEXT(GL_FRAMEBUFFER_EXT,fb);
	glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT,GL_COLOR_ATTACHMENT0_EXT,GL_TEXTURE_2D,texture,0);
	int ok=glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT)==GL_FRAMEBUFFER_COMPLETE_EXT;
	{
		struct hfn bind = { .name = "_glBindFramebufferEXT" };
		uint32_t args[2] = { GL_FRAMEBUFFER_EXT, fb };
		gl_texture_watch(texture_watch_test_notify);
		gl_texture_watch_target(texture_watch_test_matches);
		primitive_watch_step(&replay_primitive, gl, 0, 0, 0);
		gl_texture_observe(&bind, args);
		texture_watch_test_target = texture + 1;
		unsigned before = texture_watch_test_count;
		gl_batch_before("_glDrawArrays");
		if (texture_watch_test_count != before) { fprintf(stderr, "unrelated framebuffer watch failed\n"); ok = 0; }
		texture_watch_test_target = texture;
		gl_batch_before("_glDrawArrays");
		if (texture_watch_test_count != before + 1) { fprintf(stderr, "aliased framebuffer watch failed\n"); ok = 0; }
		glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
		gl_texture_observe(&bind, args);
		gl_batch_before("_glDrawArrays");
		if (texture_watch_test_count != before + 1) { fprintf(stderr, "default framebuffer watch failed\n"); ok = 0; }
		gl_texture_watch_target(NULL);
		gl_texture_watch(NULL);
		glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fb);
	}
	glViewport(0,0,16,16);glDisable(GL_DITHER);glClearColor(0,0,0,1);glClear(GL_COLOR_BUFFER_BIT);
	GLuint saved_buffer;glGenBuffers(1,&saved_buffer);glBindBuffer(GL_ARRAY_BUFFER,saved_buffer);
	float buffer_data[64]={0};glBufferData(GL_ARRAY_BUFFER,sizeof buffer_data,buffer_data,GL_STATIC_DRAW);
	glEnableClientState(GL_VERTEX_ARRAY);glVertexPointer(3,GL_FLOAT,0,(void *)0);
	glEnableClientState(GL_COLOR_ARRAY);glColorPointer(4,GL_FLOAT,0,(void *)16);
	glClientActiveTexture(GL_TEXTURE1);glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	glTexCoordPointer(2,GL_FLOAT,0,(void *)32);
	g32 begin=host_lookup("_glBegin"),end=host_lookup("_glEnd");
	g32 vertex=host_lookup("_glVertex3fv"), color=host_lookup("_glColor4f");
	g32 v=gcalloc(3,4);float *vp=G2H(v);
	gcall(begin,1,7);gcall(color,4,0x3f800000,0,0,0x3f800000);
	vp[0]=-1;vp[1]=-1;gcall(vertex,1,v);
	vp[0]=0;gcall(vertex,1,v);vp[1]=1;gcall(vertex,1,v);vp[0]=-1;gcall(vertex,1,v);
	vp[0]=vp[1]=0;
	gcall(host_lookup("_mac32_host_add1"),1,1);
	gcall(host_lookup("_glNormal3d"),6,0,0,0,0,0,0x3ff00000);
	gcall(color,4,0,0x3f800000,0,0x3f800000);
	vp[0]=0;vp[1]=-1;gcall(vertex,1,v);vp[0]=1;gcall(vertex,1,v);
	vp[1]=1;gcall(vertex,1,v);vp[0]=0;gcall(vertex,1,v);gcall(end,0);
	gcall(begin,1,0);vp[0]=vp[1]=0;
	for(unsigned i=0;i<70000;i++)gcall(vertex,1,v);
	gcall(end,0);gfree(v);
	// Recorded commands, including glEnd, must reach the context before the
	// test reads pixels or queries state directly on the host.
	gcall(host_lookup("_glFinish"),0);
	unsigned char pixels[16*16*4];glReadPixels(0,0,16,16,GL_RGBA,GL_UNSIGNED_BYTE,pixels);
	for(unsigned y=0;y<16;y++)for(unsigned x=0;x<16;x++) {
		unsigned char *p=pixels+4*(y*16+x);
		// The point at the origin may cover one of these four center pixels.
		if(x>=7 && x<=8 && y>=7 && y<=8)continue;
		if(p[0]!=(x<8?255:0) || p[1]!=(x<8?0:255) || p[2]!=0) { if(ok)fprintf(stderr,"pixel %u,%u = %u,%u,%u\n",x,y,p[0],p[1],p[2]); ok=0; }
	}
	float normal[3];glGetFloatv(GL_CURRENT_NORMAL,normal);
	if(normal[0]!=0 || normal[1]!=0 || normal[2]!=1 || glGetError()!=GL_NO_ERROR) { fprintf(stderr,"normal %f %f %f err %x\n",normal[0],normal[1],normal[2],glGetError()); ok=0; }
	// Invalid boundaries must report the same errors after ordered replay.
	gcall(end,0);
	if(gcall(host_lookup("_glGetError"),0)!=GL_INVALID_OPERATION) { fprintf(stderr,"err1\n"); ok=0; }
	gcall(begin,1,GL_POINTS);gcall(begin,1,GL_POINTS);gcall(end,0);
	if(gcall(host_lookup("_glGetError"),0)!=GL_INVALID_OPERATION) { fprintf(stderr,"err2\n"); ok=0; }
	// Compile-only lists must not update current attributes until executed.
	GLuint list=glGenLists(1);
	float before[4],after[4];glGetFloatv(GL_CURRENT_COLOR,before);
	gcall(host_lookup("_glNewList"),2,list,GL_COMPILE);
	gcall(color,4,0x3f800000,0,0x3f800000,0x3f800000);
	gcall(host_lookup("_glEndList"),0);
	if(gcall(host_lookup("_glGetError"),0)!=GL_NO_ERROR) { fprintf(stderr,"err3\n"); ok=0; }
	glGetFloatv(GL_CURRENT_COLOR,after);
	if(memcmp(before,after,sizeof before)) { fprintf(stderr,"color changed %f %f %f %f -> %f %f %f %f\n",before[0],before[1],before[2],before[3],after[0],after[1],after[2],after[3]); ok=0; }
	glDeleteLists(list,1);
	GLint restored_buffer=0,restored_unit=0;void *restored_pointer=NULL;
	glGetIntegerv(GL_ARRAY_BUFFER_BINDING,&restored_buffer);
	glGetIntegerv(GL_CLIENT_ACTIVE_TEXTURE,&restored_unit);glGetPointerv(GL_TEXTURE_COORD_ARRAY_POINTER,&restored_pointer);
	if(restored_buffer!=(GLint)saved_buffer || restored_unit!=GL_TEXTURE1 || restored_pointer!=(void *)32 || !glIsEnabled(GL_VERTEX_ARRAY) || !glIsEnabled(GL_COLOR_ARRAY) || !glIsEnabled(GL_TEXTURE_COORD_ARRAY)) { fprintf(stderr,"restore %d %d %p en %d %d %d\n",restored_buffer,restored_unit,restored_pointer,glIsEnabled(GL_VERTEX_ARRAY),glIsEnabled(GL_COLOR_ARRAY),glIsEnabled(GL_TEXTURE_COORD_ARRAY)); ok=0; }
	if(!test_array_pointers(saved_buffer))ok=0;
	glDeleteBuffers(1,&saved_buffer);
	// Tracked fog must follow enables, attribute restoration, and display lists.
	gcall(host_lookup("_glEnable"),1,GL_FOG);
	if(!gcall(host_lookup("_glIsEnabled"),1,GL_FOG)) { fprintf(stderr,"fog1\n"); ok=0; }
	gcall(host_lookup("_glPushAttrib"),1,GL_FOG_BIT|GL_ENABLE_BIT);
	gcall(host_lookup("_glDisable"),1,GL_FOG);
	if(gcall(host_lookup("_glIsEnabled"),1,GL_FOG)) { fprintf(stderr,"fog2\n"); ok=0; }
	gcall(host_lookup("_glPopAttrib"),0);
	if(!gcall(host_lookup("_glIsEnabled"),1,GL_FOG)) { fprintf(stderr,"fog3\n"); ok=0; }
	GLuint foglist=glGenLists(1);
	gcall(host_lookup("_glNewList"),2,foglist,GL_COMPILE);
	gcall(host_lookup("_glDisable"),1,GL_FOG);
	gcall(host_lookup("_glEndList"),0);
	if(!gcall(host_lookup("_glIsEnabled"),1,GL_FOG)) { fprintf(stderr,"fog4\n"); ok=0; }
	gcall(host_lookup("_glCallList"),1,foglist);
	if(gcall(host_lookup("_glIsEnabled"),1,GL_FOG)) { fprintf(stderr,"fog5\n"); ok=0; }
	glDeleteLists(foglist,1);
	g32 rgb=gcalloc(3,1); GLubyte *rgb_data=G2H(rgb);
	rgb_data[0]=17;rgb_data[1]=129;rgb_data[2]=250;
	gcall(host_lookup("_glColor3ubv"),1,rgb);
	gcall(host_lookup("_glFinish"),0);
	float current_color[4];glGetFloatv(GL_CURRENT_COLOR,current_color);
	if(fabsf(current_color[0]-17.0f/255.0f)>1e-6f ||
	   fabsf(current_color[1]-129.0f/255.0f)>1e-6f ||
	   fabsf(current_color[2]-250.0f/255.0f)>1e-6f || current_color[3]!=1.0f) {
		fprintf(stderr,"color3ubv %f %f %f %f\n",current_color[0],current_color[1],current_color[2],current_color[3]);ok=0;
	}
	gfree(rgb);
	if (!test_particle_triangle()) { fprintf(stderr, "packed particle replay differs\n"); ok = 0; }
	if (!test_vgui_text()) { fprintf(stderr, "packed VGUI text replay differs\n"); ok = 0; }
	glDeleteFramebuffersEXT(1,&fb);glDeleteTextures(1,&texture);
	CGLSetCurrentContext(previous);CGLDestroyContext(gl);
	compiling_list=compiling_executes=0;
	if(rec){atomic_store(&rec->active,0);rec->stack_lo=rec->stack_hi=0;have_owner=0;context=NULL;}
	context=NULL;cache_context=NULL;fog_valid=0;mat_reset();
	fprintf(stderr,"GL guest command ordering, vector snapshots and overflow: %s\n",ok?"ok":"WRONG");
	return ok;
}
