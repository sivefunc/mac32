// Opt-in immediate-mode command recording in guest code. The hot stubs stay
// in i386 mode; all uncommon calls flush before following the ordinary bridge.
#include "thunks.h"
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <pthread.h>
#include <string.h>
#include <sys/mman.h>
#include <stdatomic.h>

enum { CAPACITY = 65536 };
struct command { uint32_t op, a[4]; };
struct recorder {
	_Atomic uint32_t active;
	g32 stack_lo, stack_hi, write;
	struct command commands[CAPACITY];
};
static struct recorder *rec;
static int have_owner, compiling_list;
static CGLContextObj context;
struct operation { const char *name; uint8_t words, vector; };
static const struct operation ops[] = {
	{"_glVertex3f",3}, {"_glVertex3fv",3,1},
	{"_glTexCoord2f",2}, {"_glTexCoord2fv",2,1},
	{"_glMultiTexCoord2fARB",3}, {"_glMultiTexCoord2f",3},
	{"_glColor4f",4}, {"_glColor4fv",4,1},
	{"_glColor3f",3}, {"_glColor3fv",3,1},
	{"_glNormal3f",3}, {"_glNormal3fv",3,1},
	{"_glVertex2f",2}, {"_glVertex2fv",2,1},
	{"_glColor4ub",4}, {"_glColor4ubv",1,1},
};
static void flush(void)
{
	struct command *end=G2H(rec->write);
	for(struct command *p=rec->commands;p<end;p++) {
		float f[4]; memcpy(f,p->a,sizeof f);
		switch(p->op) {
		case 0: case 1: glVertex3fv(f); break;
		case 2: case 3: glTexCoord2fv(f); break;
		case 4: case 5: glMultiTexCoord2f(p->a[0],f[1],f[2]); break;
		case 6: case 7: glColor4fv(f); break;
		case 8: case 9: glColor3fv(f); break;
		case 10: case 11: glNormal3fv(f); break;
		case 12: case 13: glVertex2fv(f); break;
		case 14: glColor4ub(p->a[0],p->a[1],p->a[2],p->a[3]); break;
		case 15: glColor4ubv((GLubyte *)p->a); break;
		}
	}
	rec->write=H2G(rec->commands);
}

// Called before every ordinary host call, including fallback on queue overflow.
// Recording is restricted to the main thread; other guest stacks fall back.
void gl_batch_before(void)
{
	if(!pthread_main_np())return;
	if(rec && have_owner && atomic_load(&rec->active)) {
		CGLContextObj current=CGLGetCurrentContext();
		if(current!=context)CGLSetCurrentContext(context);
		flush();
		if(current!=context)CGLSetCurrentContext(current);
	}
}
void gl_batch_after(const struct hfn *h,const uint32_t *args)
{
	if(!pthread_main_np() || !rec)return;
	if(atomic_load(&rec->active) && context!=CGLGetCurrentContext())atomic_store(&rec->active,0);
	if(!h->gl)return;
	if(!strcmp(h->name,"_glNewList"))compiling_list=1;
	if(!strcmp(h->name,"_glEndList"))compiling_list=0;
	if(!strcmp(h->name,"_glBegin")) {
		if(!have_owner) {
			have_owner=1;
			cpu_guest_stack_bounds(&rec->stack_lo,&rec->stack_hi);
		}
		if(compiling_list || atomic_load(&rec->active) || args[0]>GL_POLYGON)return;
		context=CGLGetCurrentContext();
		if(context && rec->stack_lo && rec->stack_hi)atomic_store(&rec->active,1);
	} else if(!strcmp(h->name,"_glEnd") && have_owner) {
		atomic_store(&rec->active,0);
		context=NULL;
	}
}

// Emit only caller-saved register operations. Guest stack range gates recording
// to the owner thread; vector data is copied now, before the caller can reuse it.
g32 gl_batch_stub(const char *name,g32 fallback)
{
	const char *enabled=getenv("MAC32_GL_BATCH");
	if(!enabled || strcmp(enabled,"1"))return fallback;
	unsigned op;
	for(op=0;op<sizeof ops/sizeof ops[0];op++)if(!strcmp(name,ops[op].name))break;
	if(op==sizeof ops/sizeof ops[0])return fallback;
	if(!rec) {
		rec=G2H(low_pages(sizeof *rec,PROT_READ|PROT_WRITE));
		rec->write=H2G(rec->commands);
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
	if(ops[op].vector) { BYTE(0x8b);BYTE(0x54);BYTE(0x24);BYTE(4); }
	for(unsigned i=0;i<ops[op].words;i++) {
		if(ops[op].vector) { BYTE(0x8b);BYTE(0x4a);BYTE(i*4); } // mov ecx,[edx+i*4]
		else { BYTE(0x8b);BYTE(0x4c);BYTE(0x24);BYTE(4+i*4); }
		BYTE(0x89);BYTE(0x48);BYTE(4+i*4);        // mov [eax+4+i*4],ecx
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

// Optional offscreen test, run through the same guest stubs used by games.
int gl_batch_test(struct image *img)
{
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
	unsigned char pixels[16*16*4];glReadPixels(0,0,16,16,GL_RGBA,GL_UNSIGNED_BYTE,pixels);
	for(unsigned y=0;y<16;y++)for(unsigned x=0;x<16;x++) {
		unsigned char *p=pixels+4*(y*16+x);
		// The point at the origin may cover one of these four center pixels.
		if(x>=7 && x<=8 && y>=7 && y<=8)continue;
		if(p[0]!=(x<8?255:0) || p[1]!=(x<8?0:255) || p[2]!=0)ok=0;
	}
	float normal[3];glGetFloatv(GL_CURRENT_NORMAL,normal);
	if(normal[0]!=0 || normal[1]!=0 || normal[2]!=1 || glGetError()!=GL_NO_ERROR)ok=0;
	// Invalid boundaries must report the same errors after ordered replay.
	gcall(end,0);
	if(gcall(host_lookup("_glGetError"),0)!=GL_INVALID_OPERATION)ok=0;
	gcall(begin,1,GL_POINTS);gcall(begin,1,GL_POINTS);gcall(end,0);
	if(gcall(host_lookup("_glGetError"),0)!=GL_INVALID_OPERATION)ok=0;
	// Compile-only lists must not update current attributes until executed.
	GLuint list=glGenLists(1);
	float before[4],after[4];glGetFloatv(GL_CURRENT_COLOR,before);
	gcall(host_lookup("_glNewList"),2,list,GL_COMPILE);
	gcall(color,4,0x3f800000,0,0x3f800000,0x3f800000);
	gcall(host_lookup("_glEndList"),0);
	if(gcall(host_lookup("_glGetError"),0)!=GL_NO_ERROR)ok=0;
	glGetFloatv(GL_CURRENT_COLOR,after);
	if(memcmp(before,after,sizeof before))ok=0;
	glDeleteLists(list,1);
	GLint restored_buffer=0,restored_unit=0;void *restored_pointer=NULL;
	glGetIntegerv(GL_ARRAY_BUFFER_BINDING,&restored_buffer);
	glGetIntegerv(GL_CLIENT_ACTIVE_TEXTURE,&restored_unit);glGetPointerv(GL_TEXTURE_COORD_ARRAY_POINTER,&restored_pointer);
	if(restored_buffer!=(GLint)saved_buffer || restored_unit!=GL_TEXTURE1 || restored_pointer!=(void *)32 || !glIsEnabled(GL_VERTEX_ARRAY) || !glIsEnabled(GL_COLOR_ARRAY) || !glIsEnabled(GL_TEXTURE_COORD_ARRAY))ok=0;
	glDeleteBuffers(1,&saved_buffer);
	// Tracked fog must follow enables, attribute restoration, and display lists.
	gcall(host_lookup("_glEnable"),1,GL_FOG);
	if(!gcall(host_lookup("_glIsEnabled"),1,GL_FOG))ok=0;
	gcall(host_lookup("_glPushAttrib"),1,GL_FOG_BIT|GL_ENABLE_BIT);
	gcall(host_lookup("_glDisable"),1,GL_FOG);
	if(gcall(host_lookup("_glIsEnabled"),1,GL_FOG))ok=0;
	gcall(host_lookup("_glPopAttrib"),0);
	if(!gcall(host_lookup("_glIsEnabled"),1,GL_FOG))ok=0;
	GLuint foglist=glGenLists(1);
	gcall(host_lookup("_glNewList"),2,foglist,GL_COMPILE);
	gcall(host_lookup("_glDisable"),1,GL_FOG);
	gcall(host_lookup("_glEndList"),0);
	if(!gcall(host_lookup("_glIsEnabled"),1,GL_FOG))ok=0;
	gcall(host_lookup("_glCallList"),1,foglist);
	if(gcall(host_lookup("_glIsEnabled"),1,GL_FOG))ok=0;
	glDeleteLists(foglist,1);
	glDeleteFramebuffersEXT(1,&fb);glDeleteTextures(1,&texture);
	CGLSetCurrentContext(previous);CGLDestroyContext(gl);
	if(rec){atomic_store(&rec->active,0);rec->stack_lo=rec->stack_hi=0;have_owner=0;context=NULL;}
	fprintf(stderr,"GL guest command ordering, vector snapshots and overflow: %s\n",ok?"ok":"WRONG");
	return ok;
}
