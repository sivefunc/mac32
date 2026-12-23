// Draw studio models natively: vertex transform, normal lighting, lamps (Lambert) and the draw itself.
#include "../src/patches.h"
#include <string.h>
#include <sys/mman.h>
#include <pthread.h>
#include <float.h>
#include <math.h>
#include <emmintrin.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
static g32 original_lambert,numlights,radii,colors,linear_gamma,screen_gamma;
static float gamma_scale;
static void call_original(uint32_t *args,struct hres *r)
{
 r->rax=gcallv(original_lambert,4,args,NULL);
}
static int lambert_rounding_supported(void)
{
 uint16_t cw;
 __asm__ volatile("fnstcw %0" : "=m"(cw));
 return (cw&0x0f3f)==0x033f && (_mm_getcsr()&0xffc0)==0x1f80;
}

static void lambert_extended(uint32_t *args,int n)
{
 float *positions=G2H(args[0]),*normal=G2H(args[1]),*base=G2H(args[2]),*output=G2H(args[3]);
 float totals[3]={0};
 for(int i=0;i<n;i++) {
  const float *v=positions+4*i;
  long double dot=(long double)v[0]*normal[0]+(long double)v[1]*normal[1]+(long double)v[2]*normal[2];
  if(dot<0) {
   long double factor=v[3];
   if(factor==0) {
    long double length=(long double)v[0]*v[0]+(long double)v[1]*v[1]+(long double)v[2]*v[2];
    factor=length<=0?1:(long double)((float *)G2H(radii))[i]/(length*sqrtl(length));
    positions[4*i+3]=(float)factor;
   }
   dot*=factor;
   for(int c=0;c<3;c++)totals[c]=(float)((long double)totals[c]-dot*((int *)G2H(colors))[i*3+c]);
  }
 }
 if(totals[0]==0 && totals[1]==0 && totals[2]==0){memcpy(output,base,12);return;}
 for(int c=0;c<3;c++) {
  int index=(int)((long double)base[c]*gamma_scale);
  // A light touching the vertex overflows these to INT_MIN, and the game's
  // 32-bit addressing then wraps back to the first table entry.
  int linear=*(int *)G2H(linear_gamma+4u*(uint32_t)index);
  int value=(int)((long double)totals[c]+linear);
  output[c]=value>=1024?1:(float)((long double)*(int *)G2H(screen_gamma+4u*(uint32_t)value)/gamma_scale);
 }
}

static int lambert_round_float(double value,double error,float *result)
{
 float rounded=(float)(value-error);
 if(!(rounded<=FLT_MAX) || rounded!=(float)(value+error))return 0;
 *result=rounded==0 ? (float)value : rounded;
 return 1;
}

static int lambert_double(uint32_t *args,int n)
{
 float *positions=G2H(args[0]),*output=G2H(args[3]);
 const float *normal=G2H(args[1]),*base=G2H(args[2]),*radius=G2H(radii);
 const int *color=G2H(colors),*linear=G2H(linear_gamma),*screen=G2H(screen_gamma);
 float totals[3]={0},attenuation[3],rgb[3];
 unsigned changed=0;
 // Products of two floats are exact in double. Allow 64 double epsilons
 // for the rounded operations, bounding the dot by the sum of magnitudes.
 const double margin=0x1p-46;
 for(int i=0;i<n;i++) {
  const float *v=positions+4*i;
  double x=(double)v[0]*normal[0],y=(double)v[1]*normal[1],z=(double)v[2]*normal[2];
  double dot=x+y+z;
  double dot_error=(fabs(x)+fabs(y)+fabs(z))*margin;
  if(dot>=dot_error)continue;
  if(!(dot < -dot_error))return 0;
  double factor=v[3];
  if(factor==0) {
   double length=(double)v[0]*v[0]+(double)v[1]*v[1]+(double)v[2]*v[2];
   factor=radius[i]/(length*sqrt(length));
   if(factor==0)attenuation[i]=(float)factor;
   else if(!(factor>0) || !lambert_round_float(factor,factor*margin,&attenuation[i]))return 0;
   changed|=1u<<i;
  } else if(!(factor>0 && factor<=FLT_MAX))return 0;
  double light=-dot*factor;
  double light_error=2*dot_error*factor+light*margin;
  for(int c=0;c<3;c++) {
   int channel=color[3*i+c];
   if(channel<0)return 0;
   double sum=totals[c]+light*channel;
   if(!lambert_round_float(sum,light_error*channel+sum*margin,&totals[c]))return 0;
  }
 }
 if(totals[0]==0 && totals[1]==0 && totals[2]==0) {
  memcpy(rgb,base,sizeof rgb);
 } else {
  if(!(gamma_scale>0))return 0;
  for(int c=0;c<3;c++) {
   double scaled=(double)base[c]*gamma_scale;
   if(!(scaled>=0 && scaled<1024))return 0;
   int offset=linear[(int)scaled];
   if((unsigned)offset>=1024 || !(totals[c]<0x1p30f))return 0;
   // The total is a nonnegative float. Below 1024 its integer part can
   // be added separately without changing truncation in the x87 path.
   int value=totals[c]>=1024 ? 1024 : (int)totals[c]+offset;
   if(value>=1024) {
    rgb[c]=1;
   } else {
    double shade=(double)screen[value]/gamma_scale;
    if(!(shade>=0) || !lambert_round_float(shade,shade*margin,&rgb[c]))return 0;
   }
  }
 }
 // Publish scratch and RGB together so fallback receives the original input.
 for(int i=0;i<n;i++)if(changed&(1u<<i))positions[4*i+3]=attenuation[i];
 memcpy(output,rgb,sizeof rgb);
 return 1;
}

static void native_lambert(uint32_t *args,int n,int use_double)
{
 if(!use_double || !lambert_double(args,n))lambert_extended(args,n);
}

static uint64_t array_meshes,array_vertices;
static int use_mesh_arrays=1;	// the test turns it off to compare with glBegin
enum { MESH_ARRAY_CAPACITY=32768 };
struct mesh_vertex {
 GLfloat texcoord[2],color[4],position[3];
};
// Model parts go to GL through one buffer, a slice each, as one indexed draw.
// Any other way costs more: a draw from client memory, or a question to GL,
// waits for the driver's thread to finish all earlier work, and a draw per
// strip or fan adds up. A full buffer is replaced by a fresh one, which leaves
// what the GPU still reads alone.
static GLushort indices[3*MESH_ARRAY_CAPACITY+8];	// absolute, so the pointers stay put
enum { BUFFER_VERTICES=65536 };
static GLuint array_buffer;
static int buffer_used;
static CGLContextObj array_context;
static GLuint array_vao,glow_vao;	// the same slices; a glow shell keeps the current colour
static int supports_arrays,supports_vertex_program;
// What GL answered, and for which gl_batch_draw_state
static struct { uint32_t epoch; int usable; GLint vao,buffer; } gl_state;

static int has_gl_extension(const char *extensions,const char *name)
{
 if(!extensions)return 0;
 size_t length=strlen(name);
 for(const char *match=extensions;(match=strstr(match,name));match+=length) {
  if((match==extensions || match[-1]==' ') &&
     (match[length]==' ' || match[length]=='\0'))return 1;
 }
 return 0;
}

static int mesh_array_state(void)
{
 CGLContextObj context=CGLGetCurrentContext();
 if(!context)return 0;
 if(context!=array_context) {
  CGLRetainContext(context);
  if(array_context)CGLReleaseContext(array_context);
  array_context=context;
  array_vao=glow_vao=0;
  gl_state.epoch=0;
  const char *extensions=(const char *)glGetString(GL_EXTENSIONS);
  const char *version=(const char *)glGetString(GL_VERSION);
  supports_arrays=version && version[0]>='2' &&
                  has_gl_extension(extensions,"GL_APPLE_vertex_array_object") &&
                  has_gl_extension(extensions,"GL_APPLE_flush_buffer_range");
  supports_vertex_program=has_gl_extension(extensions,"GL_ARB_vertex_program");
 }
 if(!supports_arrays)return 0;
 uint32_t epoch=gl_batch_draw_state();
 if(epoch && epoch==gl_state.epoch)return gl_state.usable;
 GLint list=0,mode=0,program=0;
 glGetIntegerv(GL_LIST_INDEX,&list);
 glGetIntegerv(GL_RENDER_MODE,&mode);
 glGetIntegerv(GL_CURRENT_PROGRAM,&program);
 glGetIntegerv(GL_VERTEX_ARRAY_BINDING_APPLE,&gl_state.vao);
 glGetIntegerv(GL_ARRAY_BUFFER_BINDING,&gl_state.buffer);
 gl_state.epoch=epoch;
 return gl_state.usable=!list && mode==GL_RENDER && !program && !glIsEnabled(GL_COLOR_MATERIAL) &&
        (!supports_vertex_program || !glIsEnabled(GL_VERTEX_PROGRAM_ARB));
}

static int create_mesh_buffer(void)
{
 GLuint vaos[2]={0};
 glGenVertexArraysAPPLE(2,vaos);
 if(!vaos[0] || !vaos[1])return 0;
 array_vao=vaos[0];glow_vao=vaos[1];
 GLint client_texture;
 glGetIntegerv(GL_CLIENT_ACTIVE_TEXTURE,&client_texture);
 glGenBuffers(1,&array_buffer);
 glBindBuffer(GL_ARRAY_BUFFER,array_buffer);
 // no waiting for the GPU: a slice is written once, before the draw that reads it
 glBufferParameteriAPPLE(GL_ARRAY_BUFFER,GL_BUFFER_SERIALIZED_MODIFY_APPLE,GL_FALSE);
 glBufferParameteriAPPLE(GL_ARRAY_BUFFER,GL_BUFFER_FLUSHING_UNMAP_APPLE,GL_FALSE);
 glClientActiveTexture(GL_TEXTURE0);
 for(int i=0;i<2;i++) {
  glBindVertexArrayAPPLE(vaos[i]);
  glBindBuffer(GL_ARRAY_BUFFER,array_buffer);
  glEnableClientState(GL_TEXTURE_COORD_ARRAY);
  if(vaos[i]==array_vao)glEnableClientState(GL_COLOR_ARRAY);
  glEnableClientState(GL_VERTEX_ARRAY);
  glTexCoordPointer(2,GL_FLOAT,sizeof(struct mesh_vertex),(void *)offsetof(struct mesh_vertex,texcoord));
  glColorPointer(4,GL_FLOAT,sizeof(struct mesh_vertex),(void *)offsetof(struct mesh_vertex,color));
  glVertexPointer(3,GL_FLOAT,sizeof(struct mesh_vertex),(void *)offsetof(struct mesh_vertex,position));
 }
 glClientActiveTexture(client_texture);
 glBindVertexArrayAPPLE(gl_state.vao);
 glBindBuffer(GL_ARRAY_BUFFER,gl_state.buffer);
 buffer_used=BUFFER_VERTICES;
 return 1;
}

// The vertices the commands need, or 0 if they cannot go through the buffer
static int mesh_array_total(const int16_t *commands,int count,int limit)
{
 int total=0;
 do {
  int length=count<0?-count:count;
  if(length>MESH_ARRAY_CAPACITY-total)return 0;
  for(int i=0;i<length;i++,commands+=4) {
   if(commands[0]<0 || commands[1]<0 || commands[1]>=limit)return 0;
  }
  total+=length;
  count=*commands++;
 }while(count);
 return total;
}

static struct mesh_vertex *begin_mesh_arrays(int total)
{
 if(!array_vao && !create_mesh_buffer())return NULL;
 glBindBuffer(GL_ARRAY_BUFFER,array_buffer);
 if(buffer_used+total>BUFFER_VERTICES) {
  glBufferData(GL_ARRAY_BUFFER,BUFFER_VERTICES*sizeof(struct mesh_vertex),NULL,GL_STREAM_DRAW);
  buffer_used=0;
 }
 struct mesh_vertex *map=glMapBuffer(GL_ARRAY_BUFFER,GL_WRITE_ONLY);
 if(!map) { glBindBuffer(GL_ARRAY_BUFFER,gl_state.buffer); return NULL; }
 return map+buffer_used;
}

// A strip or fan of length vertices from first on, as the triangles GL makes of it.
// Two triangles are written at a time, and with them the start of the next two.
static int mesh_triangles(int n,int first,int length,int fan)
{
 if(length<3)return n;
 const __m128i step=fan?_mm_setr_epi16(0,2,2,0,2,2,0,2):_mm_set1_epi16(2);
 __m128i next=_mm_add_epi16(_mm_set1_epi16((short)first),fan?_mm_setr_epi16(0,1,2,0,2,3,0,3):_mm_setr_epi16(0,1,2,2,1,3,2,3));
 GLushort *out=indices+n;
 for(int i=2;i<length;i+=2,out+=6) {
  _mm_storeu_si128((__m128i *)out,next);
  next=_mm_add_epi16(next,step);
 }
 return n+3*(length-2);
}

static inline void copy_three(float *to,const float *from) { memcpy(to,from,8);memcpy(to+2,from+2,4); }

// The vertices of one strip or fan of a part without dynamic lights: its texture
// coordinates, the colour of its normal and its place. chrome: see draw_mesh.
static void unlit_vertices(struct mesh_vertex *out,const int16_t *commands,int n,float scale_s,float scale_t,
                           const float *colors,float alpha,const float *positions,const int *chrome)
{
 const __m128d scale=_mm_setr_pd(scale_s,scale_t);
 for(int i=0;i<n;i++,commands+=4,out++) {
  const int normal=commands[1];
  __m128i at;
  if(chrome)at=_mm_loadl_epi64((const __m128i *)(chrome+2*normal));
  else {
   int both;
   memcpy(&both,commands+2,4);
   at=_mm_cvtsi32_si128(both);
   at=_mm_srai_epi32(_mm_unpacklo_epi16(at,at),16);
  }
  _mm_storel_pi((__m64 *)out->texcoord,_mm_cvtpd_ps(_mm_mul_pd(scale,_mm_cvtepi32_pd(at))));
  copy_three(out->color,colors+3*normal);
  out->color[3]=alpha;
  copy_three(out->position,positions+3*commands[0]);
 }
}

static void end_mesh_arrays(int used,int nindices,const struct mesh_vertex *last,int glow)
{
 glFlushMappedBufferRangeAPPLE(GL_ARRAY_BUFFER,(GLintptr)buffer_used*(GLintptr)sizeof *last,(GLsizeiptr)used*(GLsizeiptr)sizeof *last);
 glUnmapBuffer(GL_ARRAY_BUFFER);
 glBindBuffer(GL_ARRAY_BUFFER,gl_state.buffer);
 glBindVertexArrayAPPLE(glow?glow_vao:array_vao);
 glDrawElements(GL_TRIANGLES,nindices,GL_UNSIGNED_SHORT,indices);
 glBindVertexArrayAPPLE(gl_state.vao);
 buffer_used+=used;
 // Array draws leave the current attributes indeterminate.
 glTexCoord2fv(last->texcoord);
 if(!glow)glColor4fv(last->color);
 array_meshes++;
 array_vertices+=used;
}

// The engine has a loop for each: a plain part, a shiny one, whose texture
// coordinates come from the chrome table, and the shell of a glowing model, which
// takes them from there too and is all in the current colour.
enum mesh_kind { MESH_PLAIN, MESH_SHINY, MESH_GLOW };

static void draw_mesh(uint32_t *args,struct hres *r,enum mesh_kind kind)
{
 uint32_t *regs=G2H(args[0]);
 g32 pic=regs[4],frame=regs[2];
 const int16_t *commands=G2H(regs[6]+regs[5]);
 int count=*commands++;
 if(!count)return;
 float scale_s=*(float *)G2H(frame-0x4c),scale_t=*(float *)G2H(frame-0x50);
 g32 normals=*(g32 *)G2H(frame-0x54);
 int flip=*(int *)G2H(frame-0x5c),remaining=0;
 int limit=(int)*(uint8_t *)G2H(pic+0x1aca9b)<<11;
 if(kind==MESH_GLOW)limit=INT16_MAX+1;	// this loop does not look at the normals' numbers
 // These model/frame values are invariant across every command in this mesh.
 // Resolve them once instead of repeating guest address translation per vertex.
 float alpha=*(float *)G2H(*(g32 *)G2H(pic+0x1489ab));
 g32 positions=*(g32 *)G2H(*(g32 *)G2H(pic+0x148a13));
 int nlights=*(int *)G2H(numlights);
 int native_lights=nlights>0 && nlights<=3;
 int use_double=native_lights && lambert_rounding_supported();
 int used=0,nindices=0;
 struct mesh_vertex *out=NULL,last;
 if(use_mesh_arrays && on_main_thread() && nlights>=0 && nlights<=3 && mesh_array_state()) {
  int total=mesh_array_total(commands,count,limit);
  if(total)out=begin_mesh_arrays(total);
 }
 if(out && !nlights && kind!=MESH_GLOW) {
  const float *base=G2H(*(g32 *)G2H(pic+0x1aca97));
  int normal=0;
  do {
   const int length=count<0?-count:count;
   nindices=mesh_triangles(nindices,buffer_used+used,length,count<0);
   unlit_vertices(out+used,commands,length,scale_s,scale_t,base,alpha,G2H(positions),
                  kind==MESH_SHINY?G2H(pic+0x1c4a9f):NULL);
   commands+=4*length;used+=length;
   normal=commands[-3];
   count=*commands++;
  }while(count);
  // What the game's own loop leaves behind
  last=out[used-1];
  copy_three(G2H(frame-0x1c),base+3*normal);
  if(flip && kind==MESH_PLAIN) {
   const float *source=G2H(normals+12*normal);
   copy_three(G2H(frame-0x28),(float[]){source[0],-source[1],source[2]});
  }
 } else do {
  remaining=count<0?-count:count;
  if(out)nindices=mesh_triangles(nindices,buffer_used+used,remaining,count<0);
  else glBegin(count<0?GL_TRIANGLE_FAN:GL_TRIANGLE_STRIP);
  while(remaining>0 && commands[1]<limit) {
   int vertex=commands[0],normal=commands[1];
   int across=commands[2],down=commands[3];
   if(kind!=MESH_PLAIN) {
    // guest addresses wrap at 32 bits, so a broken model's numbers stay in the guest
    uint32_t index=kind==MESH_GLOW?*(uint32_t *)G2H(pic+0x17beab+4*(uint32_t)vertex):(uint32_t)normal;
    const int *at=G2H(pic+0x1c4a9f+8*index);
    across=at[0];down=at[1];
   }
   float s=(float)((double)scale_s*across);
   float t=(float)((double)scale_t*down);
   if(!out)glTexCoord2f(s,t);
   if(kind==MESH_GLOW) {
    const float *v=G2H(positions+12*vertex);
    if(out) {
     last=(struct mesh_vertex){{s,t},{0},{v[0],v[1],v[2]}};
     out[used++]=last;
    } else glVertex3f(v[0],v[1],v[2]);
    commands+=4;remaining--;
    continue;
   }
   g32 normal_ptr=normals+12*normal;
   if(flip && kind==MESH_PLAIN) {
    float *source=G2H(normal_ptr),*mirror=G2H(frame-0x28);
    mirror[0]=source[0];mirror[1]=-source[1];mirror[2]=source[2];
    normal_ptr=frame-0x28;
   }
   g32 base=*(g32 *)G2H(pic+0x1aca97)+12*normal;
   if(nlights==0)memcpy(G2H(frame-0x1c),G2H(base),12);
   else {
    uint32_t values[]={pic+0x1aca9f+48*vertex,normal_ptr,base,frame-0x1c};
    if(!native_lights)call_original(values,r);
    else native_lambert(values,nlights,use_double);
   }
   float *rgb=G2H(frame-0x1c);
   if(!out)glColor4f(rgb[0],rgb[1],rgb[2],alpha);
   float *v=G2H(positions+12*vertex);
   if(out) {
    last=(struct mesh_vertex){{s,t},{rgb[0],rgb[1],rgb[2],alpha},{v[0],v[1],v[2]}};
    out[used++]=last;
   } else {
    glVertex3f(v[0],v[1],v[2]);
   }
   commands+=4;remaining--;
  }
  if(!out)glEnd();
  count=*commands++;
 }while(count);
 if(out)end_mesh_arrays(used,nindices,&last,kind==MESH_GLOW);
 // esi and edi are the two loop-carried registers on exit.
 regs[1]=H2G(commands);regs[0]=remaining;
}
static void mesh(uint32_t *args,struct hres *r) { draw_mesh(args,r,MESH_PLAIN); }
static void shiny_mesh(uint32_t *args,struct hres *r) { draw_mesh(args,r,MESH_SHINY); }
static void glow_mesh(uint32_t *args,struct hres *r) { draw_mesh(args,r,MESH_GLOW); }
static struct hfn mesh_entry=R("mac32_native_studio_mesh",mesh);
static struct hfn shiny_entry=R("mac32_native_studio_shiny_mesh",shiny_mesh);
static struct hfn glow_entry=R("mac32_native_studio_glow_mesh",glow_mesh);
/* The engine's vertex loop applies three rows of a 3x4 matrix per vertex. */
static void transform(uint32_t *args,struct hres *r)
{
 uint32_t *regs=G2H(args[0]);
 float *src=G2H(regs[6]),*dst=G2H(regs[5]),*mat=G2H(regs[1]);
 uint32_t ebx=regs[4],edi=regs[0];
 g32 studio=*(g32 *)G2H(ebx+0x17bea7);
 int count=*(int *)G2H(studio+0x50);
 uint8_t *frame=G2H(regs[2]);
 uint8_t *indices=G2H(*(g32 *)(frame-0x4c));
 for(int i=(int)edi;i<count;i++) {
  const float *m=mat+12*indices[i];
  const double sx=src[0],sy=src[1],sz=src[2];
  /* Double intermediates mirror the x87 accumulator; each store rounds
     once to the same single precision destination as fstps. */
  dst[0]=(float)(sx*m[0]+sy*m[1]+sz*m[2]+m[3]);
  dst[1]=(float)(sx*m[4]+sy*m[5]+sz*m[6]+m[7]);
  dst[2]=(float)(sx*m[8]+sy*m[9]+sz*m[10]+m[11]);
  src+=3;dst+=3;
 }
 regs[0]=count; regs[5]=H2G(dst); regs[6]=H2G(src);
 regs[7]=studio;
 (void)r;
}
static struct hfn transform_entry=R("mac32_native_studio_transform",transform);
enum { STUDIO_LIGHT_BONES=128 };
static void studio_branch(g32 at,uint8_t opcode,g32 target)
{
 uint8_t *p=G2H(at);
 int32_t rel=target-(at+5);
 p[0]=opcode;
 memcpy(p+1,&rel,4);
}

static int sse_rounding_supported(void)
{
 uint16_t x87;
 __asm__ volatile("fnstcw %0" : "=m"(x87));
 return !(x87&0x0c00) && !(_mm_getcsr()&0xe040);
}

enum { STUDIO_NORMAL_CAPACITY=2048, STUDIO_NORMAL_WARMUP=16 };
enum normal_mode {
 NORMAL_NO_CHROME, NORMAL_CHROME_LIT, NORMAL_MIXED_LIT,
 NORMAL_CHROME_BLEND, NORMAL_MIXED_BLEND, NORMAL_MODE_COUNT
};
enum normal_local {
 NORMAL_INTENSITY, NORMAL_DESTINATION, NORMAL_VECTOR, NORMAL_BONE,
 NORMAL_FLAGS, NORMAL_MESH_COUNT_PTR, NORMAL_CHROME, NORMAL_MESH_INDEX,
 NORMAL_RENDER_CVAR, NORMAL_RENDER_THRESHOLD, NORMAL_LOCAL_COUNT
};
struct normal_handoff {
 uint32_t registers[8],locals[NORMAL_LOCAL_COUNT],arguments[4];
};
static const unsigned normal_locals[NORMAL_LOCAL_COUNT]={
 [NORMAL_INTENSITY]=0x2c,[NORMAL_DESTINATION]=0x4c,[NORMAL_VECTOR]=0x50,[NORMAL_BONE]=0x54,
 [NORMAL_FLAGS]=0x58,[NORMAL_MESH_COUNT_PTR]=0x5c,[NORMAL_CHROME]=0x60,[NORMAL_MESH_INDEX]=0x74,
 [NORMAL_RENDER_CVAR]=0x78,[NORMAL_RENDER_THRESHOLD]=0x7c,
};
static struct normal_handoff normal_expected;
static float normal_rgb[STUDIO_NORMAL_CAPACITY][3];
static g32 normal_output,normal_frame,normal_pending,normal_chrome_batch,normal_chrome_calls;
static unsigned normal_count;
static int normal_disabled;
static enum normal_mode normal_pending_mode;
static uint64_t normal_checks[NORMAL_MODE_COUNT],normal_applied[NORMAL_MODE_COUNT],normal_fallbacks;
static const char *const normal_mode_names[NORMAL_MODE_COUNT]={
 [NORMAL_NO_CHROME]="no chrome",
 [NORMAL_CHROME_LIT]="lit chrome",
 [NORMAL_MIXED_LIT]="mixed lit chrome",
 [NORMAL_CHROME_BLEND]="constant-color chrome",
 [NORMAL_MIXED_BLEND]="mixed constant-color chrome",
};
static const double studio_gamma_scale=0x1.0040100401004p-10;
static float studio_gamma_lut[1024];
static int studio_gamma_lut_ready;
static void studio_gamma_lut_init(void)
{
 for(int g=0;g<1024;g++) studio_gamma_lut[g]=(float)(g*studio_gamma_scale);
 studio_gamma_lut_ready=1;
}

static int studio_light_value(const float *normal,const float *light,int flags,int ambient,
                              float shade,float lambert,const int *gamma,float *result)
{
 long double illumination=ambient;
 if(flags&1) {
  illumination=(float)(illumination+(long double)shade*0.8);
 } else {
  long double dot=(long double)normal[0]*light[0]+(long double)normal[1]*light[1];
  dot+=(long double)normal[2]*light[2];
  if(!isfinite(dot))return 0;
  if(dot>1)dot=1;
  if(lambert<1) {
   long double portion=((long double)lambert-dot)/(1+(long double)lambert);
   if(portion>0)illumination+=portion*shade;
  } else {
   illumination+=shade;
   float portion=(float)((dot+((long double)lambert-1))/lambert);
   if(portion>0)illumination-=(long double)portion*shade;
  }
  if(illumination<0)illumination=0;
 }
 if(!isfinite(illumination) || illumination<0)return 0;
 int index=illumination<255 ? (int)(illumination*4) : 1020;
 *result=(float)((long double)gamma[index]*studio_gamma_scale);
 return 1;
}

static int studio_light_index_fast(const float *normal,const float *light,int flags,int ambient,
                                   float shade,float lambert)
{
 double illumination=ambient;
 if(flags&1) {
  illumination=(float)(illumination+shade*0.8);
 } else {
  double x=(double)normal[0]*light[0],y=(double)normal[1]*light[1],z=(double)normal[2]*light[2];
  if(!(fabs(x)+fabs(y)+fabs(z)<=4))return -1;
  double dot=x+y+z;
  if(dot>1)dot=1;
  if(lambert<1) {
   double portion=((double)lambert-dot)/(1+(double)lambert);
   if(portion<-0.001)return 4*ambient;
   if(portion>0)illumination+=portion*shade;
  } else {
   illumination+=shade;
   float portion=(float)((dot+((double)lambert-1))/lambert);
   if(portion<-0.001f && (double)shade*4==(int)(shade*4))
    return illumination>=255 ? 1020 : (int)(illumination*4);
   if(portion>0)illumination-=(double)portion*shade;
  }
 }
 // Under the input bounds, one float ULP changes the scaled lighting by less than 0.00013.
 const double index_margin=0.001;
 double scaled=illumination*4;
 if(scaled>1020+index_margin)return 1020;
 if(scaled<-index_margin)return 0;
 int index=(int)scaled;
 double fraction=scaled-index;
 return fraction>index_margin && fraction<1-index_margin ? index : -1;
}

// The same for every normal of a part, four at a time where it can: less exact, so
// with a wider margin, and what falls inside goes the way above. -1: not even that is sure.
static int normal_index[STUDIO_NORMAL_CAPACITY];
static void studio_light_indices(const float *normals,const uint8_t *bones,const float *light_vectors,int n,
                                 int flags,int ambient,float shade,float lambert)
{
 int i=0;
 if(!(flags&1) && lambert>=1) {
  const float all=ambient+shade;	// where no light arrives from; shades are whole numbers
  const __m128 unlit=_mm_set1_ps(4*all),slope=_mm_set1_ps(4*shade/lambert),offset=_mm_set1_ps(lambert-1);
  const __m128i behind=_mm_set1_epi32((double)shade*4==(int)(shade*4) ? (all>=255 ? 1020 : (int)(4*all)) : -1);
  const __m128 margin=_mm_set1_ps(.005f),top=_mm_set1_ps(1020),one=_mm_set1_ps(1),sign=_mm_set1_ps(-0.f);
  for(;i+4<n;i+=4) {	// reads one float past the fourth
   __m128 a=_mm_loadu_ps(normals+3*i),b=_mm_loadu_ps(normals+3*i+3),c=_mm_loadu_ps(normals+3*i+6),d=_mm_loadu_ps(normals+3*i+9);
   _MM_TRANSPOSE4_PS(a,b,c,d);
   __m128 x=_mm_loadu_ps(light_vectors+3*bones[i]),y=_mm_loadu_ps(light_vectors+3*bones[i+1]);
   __m128 z=_mm_loadu_ps(light_vectors+3*bones[i+2]),w=_mm_loadu_ps(light_vectors+3*bones[i+3]);
   _MM_TRANSPOSE4_PS(x,y,z,w);
   x=_mm_mul_ps(x,a);y=_mm_mul_ps(y,b);z=_mm_mul_ps(z,c);
   const __m128 size=_mm_add_ps(_mm_add_ps(_mm_andnot_ps(sign,x),_mm_andnot_ps(sign,y)),_mm_andnot_ps(sign,z));
   const __m128 lit=_mm_add_ps(_mm_min_ps(_mm_add_ps(_mm_add_ps(x,y),z),one),offset);
   const __m128 scaled=_mm_sub_ps(unlit,_mm_mul_ps(_mm_max_ps(lit,_mm_setzero_ps()),slope));
   const __m128i whole=_mm_cvttps_epi32(scaled);
   const __m128 fraction=_mm_sub_ps(scaled,_mm_cvtepi32_ps(whole));
   const __m128 inside=_mm_and_ps(_mm_and_ps(_mm_cmpgt_ps(fraction,margin),_mm_cmplt_ps(fraction,_mm_sub_ps(one,margin))),_mm_cmplt_ps(scaled,top));
   const __m128 above=_mm_cmpgt_ps(scaled,_mm_add_ps(top,margin));
   const __m128 away=_mm_cmplt_ps(lit,_mm_set1_ps(-.01f));
   __m128i index=_mm_or_si128(_mm_and_si128(_mm_castps_si128(inside),whole),_mm_andnot_si128(_mm_castps_si128(inside),_mm_set1_epi32(-1)));
   index=_mm_or_si128(_mm_and_si128(_mm_castps_si128(above),_mm_set1_epi32(1020)),_mm_andnot_si128(_mm_castps_si128(above),index));
   index=_mm_or_si128(_mm_and_si128(_mm_castps_si128(away),behind),_mm_andnot_si128(_mm_castps_si128(away),index));
   index=_mm_or_si128(index,_mm_castps_si128(_mm_cmpnle_ps(size,_mm_set1_ps(4))));
   _mm_storeu_si128((__m128i *)(normal_index+i),index);
   for(int k=i;_mm_movemask_ps(_mm_castsi128_ps(index)) && k<i+4;k++)
    if(normal_index[k]<0)normal_index[k]=studio_light_index_fast(normals+3*k,light_vectors+3*bones[k],flags,ambient,shade,lambert);
  }
 }
 for(;i<n;i++)normal_index[i]=studio_light_index_fast(normals+3*i,light_vectors+3*bones[i],flags,ambient,shade,lambert);
}

static void studio_normal_loop(uint32_t *args,struct hres *r)
{
 uint32_t *regs=G2H(args[0]);
 g32 pic=regs[4],frame=regs[2],studio=regs[7];
 uint16_t cw;
 __asm__ volatile("fnstcw %0" : "=m"(cw));
 r->rax=0;
 if(!on_main_thread() || normal_disabled)return;
 int meshes=*(int *)G2H(studio+0x48),count=*(int *)G2H(studio+0x5c);
 if(meshes<=0 || meshes>STUDIO_NORMAL_CAPACITY || count<0 || count>STUDIO_NORMAL_CAPACITY ||
    (cw&0x0f3f)!=0x033f || !sse_rounding_supported())goto fallback;

 g32 output=*(g32 *)G2H(pic+0x1aca97),render_cvar=*(g32 *)G2H(pic+0x1489b7);
 g32 entity=*(g32 *)G2H(*(g32 *)G2H(frame-0x6c));
 int constant_color=*(int *)G2H(entity+0x2f8)==5;
 float threshold=*(float *)G2H(pic+0x12cfe7);
 int mask=*(float *)G2H(render_cvar+12)>=threshold ? ~3 : ~0;
 const int *mesh=G2H(*(g32 *)G2H(frame-0x70));
 const int16_t *skin=G2H(*(g32 *)G2H(frame-0x68));
 g32 textures=*(g32 *)G2H(frame-0x64),bones=*(g32 *)G2H(frame-0x54);
 g32 normals=*(g32 *)G2H(frame-0x50);
 int entity_flags=*(int *)G2H(pic+0x1a077f);
 unsigned capacity=(unsigned)*(uint8_t *)G2H(pic+0x1aca9b)<<11;
 g32 light_pic=pic-0x52d7;
 int ambient=*(const int *)G2H(*(g32 *)G2H(light_pic+0x14dcee));
 float shade=*(const float *)G2H(*(g32 *)G2H(light_pic+0x14dd06));
 float lambert=*(const float *)G2H(*(g32 *)G2H(light_pic+0x14dcb2));
 const float *light_vectors=G2H(*(g32 *)G2H(light_pic+0x14dcf6));
 const int *gamma=G2H(*(g32 *)G2H(light_pic+0x14dc26));
 const float *color=G2H(*(g32 *)G2H(pic+0x148a23));
 float blend=*(const float *)G2H(*(g32 *)G2H(pic+0x1489ab));
 if(!isfinite(shade) || !isfinite(lambert) || lambert==-1 ||
    !isfinite(blend) || !isfinite(color[0]) || !isfinite(color[1]) || !isfinite(color[2]))goto fallback;

 int bounded=ambient>=0 && ambient<=255 && shade>=0 && shade<=255 && lambert>=0 && lambert<=4;
 struct normal_handoff *end=&normal_expected;
 memcpy(end->registers,regs,sizeof end->registers);
 for(unsigned i=0;i<NORMAL_LOCAL_COUNT;i++)
  end->locals[i]=*(uint32_t *)G2H(frame-normal_locals[i]);
 memcpy(end->arguments,G2H(regs[3]),sizeof end->arguments);
 memcpy(&end->locals[NORMAL_RENDER_THRESHOLD],&threshold,4);
 end->locals[NORMAL_RENDER_CVAR]=render_cvar;
 unsigned written=0,chrome_count=0;
 uint32_t (*chrome_calls)[3]=G2H(normal_chrome_calls);
 g32 chrome_output=pic+0x1c4a9f;
 for(int m=0;m<meshes;m++,mesh+=5) {
  int flags=(entity_flags|*(int *)G2H(textures+80*skin[mesh[2]]+0x40))&mask;
  int n=mesh[3];
  g32 normal_limit=H2G(mesh+3);
  end->locals[NORMAL_DESTINATION]=20*m;
  end->locals[NORMAL_FLAGS]=flags;
  end->locals[NORMAL_MESH_COUNT_PTR]=normal_limit;
  end->registers[0]=normal_limit;
  if(n<=0)continue;
  int chrome=flags&2;
  if((chrome && !normal_chrome_batch) || written+(unsigned)n>(unsigned)count || written+(unsigned)n>capacity)goto fallback;
  end->registers[0]=n;
  if(constant_color) {
   end->locals[NORMAL_FLAGS]=chrome;
   unsigned bone=0;
   if(chrome) {
    bone=*(const uint8_t *)G2H(bones);
    if(bone>=STUDIO_LIGHT_BONES)goto fallback;
   }
   for(int i=0;i<n;i++,written++) {
    normal_rgb[written][0]=blend;
    normal_rgb[written][1]=blend;
    normal_rgb[written][2]=blend;
    if(chrome) {
     chrome_calls[chrome_count][0]=chrome_output+8*written;
     chrome_calls[chrome_count][1]=bone;
     chrome_calls[chrome_count][2]=normals;
     chrome_count++;
    }
   }
   if(chrome) {
    end->locals[NORMAL_DESTINATION]=output+12*(written-1);
    memcpy(end->arguments,chrome_calls[chrome_count-1],sizeof chrome_calls[0]);
   }
   continue;
  }
  end->locals[NORMAL_CHROME]=chrome;
  unsigned bone=0;
  float value=0;
  const uint8_t *bp=(const uint8_t *)G2H(bones);
  for(int i=0;i<n;i++)bone|=bp[i];
  if(bone>=STUDIO_LIGHT_BONES)goto fallback;
  if(bounded) {
   if(!studio_gamma_lut_ready)studio_gamma_lut_init();
   studio_light_indices(G2H(normals),bp,light_vectors,n,flags,ambient,shade,lambert);
  }
  if(bounded && !chrome) {
   const float cr=color[0],cg=color[1],cb=color[2];
   const float *np=(const float *)G2H(normals);
   float (*rgb)[3]=normal_rgb+written;
   for(int i=0;i<n;i++) {
    int index=normal_index[i];
    if(index>=0) {
     unsigned g=(unsigned)gamma[index];
     if(g<=1023) {
      value=studio_gamma_lut[g];
      rgb[i][0]=value*cr;
      rgb[i][1]=value*cg;
      rgb[i][2]=value*cb;
      continue;
     }
    }
    if(!studio_light_value(np+3*i,light_vectors+3*bp[i],flags,ambient,shade,lambert,gamma,&value))goto fallback;
    rgb[i][0]=value*cr;
    rgb[i][1]=value*cg;
    rgb[i][2]=value*cb;
   }
   bone=bp[n-1];
   written+=(unsigned)n;
   bones+=(g32)n;
   normals+=(g32)(12*n);
  } else {
   const float cr=color[0],cg=color[1],cb=color[2];
   for(int i=0;i<n;i++,written++,bones++,normals+=12) {
    bone=*(const uint8_t *)G2H(bones);
    const float *normal=G2H(normals),*light=light_vectors+3*bone;
    int index=bounded ? normal_index[i] : -1;
    if(index>=0 && (unsigned)gamma[index]<=1023) {
     // The 10-bit gamma values round to the same float using either intermediate precision.
     value=studio_gamma_lut[(unsigned)gamma[index]];
    } else if(!studio_light_value(normal,light,flags,ambient,shade,lambert,gamma,&value))goto fallback;
    normal_rgb[written][0]=value*cr;
    normal_rgb[written][1]=value*cg;
    normal_rgb[written][2]=value*cb;
    if(chrome) {
     chrome_calls[chrome_count][0]=chrome_output+8*written;
     chrome_calls[chrome_count][1]=bone;
     chrome_calls[chrome_count][2]=normals;
     chrome_count++;
    }
   }
  }
  memcpy(&end->locals[NORMAL_INTENSITY],&value,4);
  end->locals[NORMAL_DESTINATION]=output+12*(written-1);
  end->arguments[0]=frame-0x2c;
  end->arguments[1]=bone;
  end->arguments[2]=flags;
  end->arguments[3]=normals-12;
  if(chrome)memcpy(end->arguments,chrome_calls[chrome_count-1],sizeof chrome_calls[0]);
 }
 end->locals[NORMAL_VECTOR]=normals;
 end->locals[NORMAL_BONE]=bones;
 end->locals[NORMAL_MESH_INDEX]=meshes-1;
 end->registers[5]=normals;
 end->registers[6]=meshes;
 end->registers[1]=output+12*written;
 enum normal_mode mode=NORMAL_NO_CHROME;
 if(chrome_count==written && chrome_count)
  mode=constant_color ? NORMAL_CHROME_BLEND : NORMAL_CHROME_LIT;
 else if(chrome_count)
  mode=constant_color ? NORMAL_MIXED_BLEND : NORMAL_MIXED_LIT;
 if(normal_checks[mode]<STUDIO_NORMAL_WARMUP) {
  normal_pending_mode=mode;
  normal_output=output;
  normal_count=written;
  normal_frame=frame;
  *(uint32_t *)G2H(normal_pending)=1;
  return;
 }

 // Replay only after the draw is accepted. Chrome updates the guest's per-bone cache.
 if(chrome_count) {
  uint32_t chrome_args[]={normal_chrome_calls,H2G(chrome_calls+chrome_count)};
  gcallv(normal_chrome_batch,2,chrome_args,NULL);
 }
 memcpy(G2H(output),normal_rgb,12*written);
 memcpy(G2H(regs[3]),end->arguments,sizeof end->arguments);
 for(unsigned i=0;i<NORMAL_LOCAL_COUNT;i++)
  memcpy(G2H(frame-normal_locals[i]),&end->locals[i],4);
 memcpy(regs,end->registers,sizeof end->registers);
 uint64_t applied=++normal_applied[mode];
 if(applied==1 || !(applied%4096))
  fprintf(stderr,"[studio-normals] native draws=%llu (%s) fallback draws=%llu\n",
          (unsigned long long)applied,normal_mode_names[mode],(unsigned long long)normal_fallbacks);
 r->rax=1;
 return;

fallback:
 normal_fallbacks++;
 if(normal_fallbacks==1 || !(normal_fallbacks%4096))
  fprintf(stderr,"[studio-normals] fallback draws=%llu\n",(unsigned long long)normal_fallbacks);
}

static void verify_studio_normals(uint32_t *args,struct hres *r)
{
 const uint32_t *regs=G2H(args[0]);
 if(!on_main_thread() || regs[2]!=normal_frame)return;
 *(uint32_t *)G2H(normal_pending)=0;
 const struct normal_handoff *end=&normal_expected;
 int colors=memcmp(G2H(normal_output),normal_rgb,12*normal_count)!=0;
 unsigned registers=0;
 for(unsigned i=0;i<8;i++)if(regs[i]!=end->registers[i])registers|=1u<<i;
 unsigned locals=0;
 for(unsigned i=0;i<NORMAL_LOCAL_COUNT;i++)
  if(*(uint32_t *)G2H(normal_frame-normal_locals[i])!=end->locals[i])locals|=1u<<i;
 int arguments=memcmp(G2H(regs[3]),end->arguments,sizeof end->arguments)!=0;
 if(colors || registers || locals || arguments)normal_disabled=1;
 uint64_t checks=++normal_checks[normal_pending_mode];
 if(normal_disabled || checks==1 || checks==STUDIO_NORMAL_WARMUP || !(checks%4096))
  fprintf(stderr,"[studio-normals] verified draws=%llu (%s) RGB mismatch=%d register mismatch=0x%x local mismatch=0x%x argument mismatch=%d%s\n",
          (unsigned long long)checks,normal_mode_names[normal_pending_mode],colors,registers,locals,
          arguments,normal_disabled ? " (guest fallback enabled)" : "");
 (void)r;
}

static struct hfn normal_entry=R("mac32_native_studio_normals",studio_normal_loop);
static struct hfn normal_verify_entry=R("mac32_verify_studio_normals",verify_studio_normals);

static int normal_calls_chrome(g32 call,g32 chrome)
{
 int32_t relative;
 memcpy(&relative,G2H(call+1),sizeof relative);
 return *(const uint8_t *)G2H(call)==0xe8 && call+5+relative==chrome;
}

static void install_normal_chrome(g32 batch,g32 render,g32 chrome)
{
 if(!chrome || chrome!=render-0x4210 ||
    !normal_calls_chrome(render+0x3e6,chrome) || !normal_calls_chrome(render+0x499,chrome))return;

 // cdecl batch(start,end): reserve aligned outgoing arguments and call Chrome in order.
 const uint8_t loop[]={
  0x56,0x57,                             // push esi; push edi
  0x83,0xec,0x14,                        // sub esp, 20
  0x8b,0x74,0x24,0x20,                   // mov esi, [esp+32]
  0x8b,0x7c,0x24,0x24,                   // mov edi, [esp+36]
  0x8b,0x06,0x89,0x04,0x24,              // mov eax, [esi]; mov [esp], eax
  0x8b,0x46,0x04,0x89,0x44,0x24,0x04,    // mov eax, [esi+4]; mov [esp+4], eax
  0x8b,0x46,0x08,0x89,0x44,0x24,0x08,    // mov eax, [esi+8]; mov [esp+8], eax
  0xe8,0,0,0,0,                         // call R_StudioChrome
  0x83,0xc6,0x0c,0x39,0xfe,0x75,0xe1,    // add esi, 12; cmp esi, edi; jne loop
  0x83,0xc4,0x14,0x5f,0x5e,0xc3,         // add esp, 20; pop edi; pop esi; ret
 };
 normal_chrome_calls=low_pages(STUDIO_NORMAL_CAPACITY*3*sizeof(uint32_t),PROT_READ|PROT_WRITE);
 memcpy(G2H(batch),loop,sizeof loop);
 studio_branch(batch+32,0xe8,chrome);
 normal_chrome_batch=batch;
}

static int install_normal_loop(g32 render,g32 lighting,g32 chrome)
{
 const uint8_t begin[]={0x8b,0xb3,0x97,0xca,0x1a,0x00};
 const uint8_t end[]={0x8b,0x83,0x6f,0x89,0x14,0x00};
 const uint8_t lighting_entry[]={0x57,0x56,0x83,0xec,0x18,0xe8,0,0,0,0,0x59};
 g32 at=render+0x2e9,resume=render+0x513;
 if(!lighting || lighting!=render-0x52d0 || memcmp(G2H(lighting),lighting_entry,sizeof lighting_entry) ||
    memcmp(G2H(at),begin,sizeof begin) || memcmp(G2H(resume),end,sizeof end))return 0;

 g32 wrapper=low_pages(4096,PROT_READ|PROT_WRITE|PROT_EXEC);
 g32 verify_wrapper=wrapper+0x40,continue_draw=verify_wrapper+20;
 normal_pending=wrapper+0x80;
 install_normal_chrome(wrapper+0x90,render,chrome);
 *(uint32_t *)G2H(normal_pending)=0;

 const uint8_t push_regs[]={0x60,0x54};
 const uint8_t restore_regs[]={0x83,0xc4,0x04,0x61};
 const uint8_t select_native[]={0x83,0xc4,0x04,0x85,0xc0,0x74,0x06,0x61};
 uint8_t *p=G2H(wrapper);
 memcpy(p,push_regs,sizeof push_regs);
 studio_branch(wrapper+2,0xe8,hfn_stub(&normal_entry));
 memcpy(p+7,select_native,sizeof select_native);
 studio_branch(wrapper+15,0xe9,continue_draw);
 p[20]=0x61;
 memcpy(p+21,begin,sizeof begin);
 studio_branch(wrapper+27,0xe9,at+sizeof begin);

 p=G2H(verify_wrapper);
 p[0]=0x83;p[1]=0x3d;
 memcpy(p+2,&normal_pending,4);
 p[6]=0;p[7]=0x74;p[8]=11;
 memcpy(p+9,push_regs,sizeof push_regs);
 studio_branch(verify_wrapper+11,0xe8,hfn_stub(&normal_verify_entry));
 memcpy(p+16,restore_regs,sizeof restore_regs);
 memcpy(G2H(continue_draw),end,sizeof end);
 studio_branch(continue_draw+sizeof end,0xe9,resume+sizeof end);
 studio_branch(resume,0xe9,verify_wrapper);
 studio_branch(at,0xe9,wrapper);
 return 1;
}

static g32 copy_prologue(g32 at,unsigned n)
{
 g32 copy=low_pages(4096,PROT_READ|PROT_WRITE|PROT_EXEC);uint8_t *p=G2H(copy);
 memcpy(p,G2H(at),n);p[n]=0xe9;int32_t rel=at+n-(copy+n+5);memcpy(p+n+1,&rel,4);return copy;
}
static int apply(struct image *img)
{
 g32 light=macho_local_sym(img,"_R_LightLambert"),render=macho_local_sym(img,"_R_GLStudioDrawPoints");
 if(!light||!render)return 0;
 const uint8_t a[]={0x55,0x53,0x57,0x56,0x83,0xec,0x5c};
 const uint8_t b[]={0x55,0x89,0xe5,0x53,0x57,0x56,0x81,0xec,0x9c,0,0,0};
 if(memcmp(G2H(light),a,sizeof a)||memcmp(G2H(render),b,sizeof b))return 0;
 int installed=0;
 /* Each optional loop validates its own complete site before writing. A failed
  * validation should skip that feature, not make apply() report failure after
  * another feature has already been installed. */
 if(install_normal_loop(render,macho_local_sym(img,"_R_StudioLighting"),macho_local_sym(img,"_R_StudioChrome")))installed++;
 else fprintf(stderr,"[studio-normals] skipped (site validation failed)\n");
 numlights=light+12+0x187c64;
 radii=macho_local_sym(img,"_locallightR2");colors=radii+12;
 linear_gamma=macho_local_sym(img,"_lineargammatable");screen_gamma=macho_local_sym(img,"_screengammatable");
 gamma_scale=*(float *)G2H(light-0x39450+0x16aa58);
 if(!radii||!linear_gamma||!screen_gamma)return installed!=0;
 original_lambert=copy_prologue(light,sizeof a);
 {
  // Each loop starts with the commands' address in ecx+edx and the first count in ax
  // or yet to be read, and all go on at the same place.
  static const struct { unsigned at; uint8_t expected[9]; struct hfn *entry; } loops[]={
   {0x8a0,{0x66,0x8b,0x04,0x11,0x66,0x85,0xc0,0x0f,0x84},&mesh_entry},
   {0xa60,{0x66,0x85,0xc0,0x0f,0x84,0x47,0x01,0x00,0x00},&shiny_entry},
   {0x796,{0x66,0x85,0xc0,0x0f,0x84,0x11,0x04,0x00,0x00},&glow_entry},
  };
  enum { LOOPS=sizeof loops/sizeof loops[0] };
  g32 resume=render+0xbb0;
  const uint8_t continuation[]={0x83,0x7d,0x84,0};
  if(memcmp(G2H(resume),continuation,sizeof continuation))return installed!=0;
  for(int i=0;i<LOOPS;i++)
   if(memcmp(G2H(render+loops[i].at),loops[i].expected,sizeof loops[i].expected))return installed!=0;
  g32 wrapper=low_pages(4096,PROT_READ|PROT_WRITE|PROT_EXEC);
  for(int i=0;i<LOOPS;i++,wrapper+=32) {
   const uint8_t begin[]={0x60,0x54},end[]={0x83,0xc4,4,0x61};
   memcpy(G2H(wrapper),begin,sizeof begin);
   studio_branch(wrapper+2,0xe8,hfn_stub(loops[i].entry));
   memcpy(G2H(wrapper+7),end,sizeof end);
   studio_branch(wrapper+11,0xe9,resume);
   studio_branch(render+loops[i].at,0xe9,wrapper);
  }
  installed++;
 }
 {
  g32 at=render+0x210, resume=render+0x287;
  const uint8_t actual[]={
   0x8b,0x45,0xb4,0x0f,0xb6,0x04,0x38,0xd9,0x01,0x6b,0xc0,0x30,0xd8,0x0c,0x06,0xd9,
   0x41,0x04,0xd8,0x4c,0x06,0x04,0xde,0xc1,0xd9,0x41,0x08,0xd8,0x4c,0x06,0x08,0xde,
   0xc1,0xd8,0x44,0x06,0x0c,0xd9,0x1a,0xd9,0x01,0xd8,0x4c,0x06,0x10,0xd9,0x41,0x04,
   0xd8,0x4c,0x06,0x14,0xde,0xc1,0xd9,0x41,0x08,0xd8,0x4c,0x06,0x18,0xde,0xc1,0xd8,
   0x44,0x06,0x1c,0xd9,0x5a,0x04,0xd9,0x01,0xd8,0x4c,0x06,0x20,0xd9,0x41,0x04,0xd8,
   0x4c,0x06,0x24,0xde,0xc1,0xd9,0x41,0x08,0xd8,0x4c,0x06,0x28,0xde,0xc1,0xd8,0x44,
   0x06,0x2c,0xd9,0x5a,0x08,0x47,0x8b,0x83,0xa7,0xbe,0x17,0x00,0x83,0xc1,0x0c,0x83,
   0xc2,0x0c,0x3b,0x78,0x50,0x7c,0x89
  };
  const uint8_t continuation[]={0x83,0x78,0x50,0x00,0x7e};
  if(memcmp(G2H(at),actual,sizeof actual)||memcmp(G2H(resume),continuation,sizeof continuation))return installed!=0;
  g32 wrapper=low_pages(4096,PROT_READ|PROT_WRITE|PROT_EXEC);uint8_t *p=G2H(wrapper);int32_t rel;
  g32 stub=hfn_stub(&transform_entry);p[0]=0x60;p[1]=0x54;p[2]=0xe8;rel=stub-(wrapper+7);memcpy(p+3,&rel,4);
  const uint8_t tail[]={0x83,0xc4,4,0x61,0xe9};memcpy(p+7,tail,5);rel=resume-(wrapper+16);memcpy(p+12,&rel,4);
  p=G2H(at);p[0]=0xe9;rel=wrapper-(at+5);memcpy(p+1,&rel,4);
  installed++;
 }
 return installed!=0;
}
const struct guest_patch patch_goldsrc_lambert={
 .library="hw.dylib",.sha256="df2a9e439cd6bbd0110741336e96b97824c777e092e6c4cb8e6fce75c41fbd6a", .cs16_only = 1,
 .game="GoldSrc",.what="native studio mesh, vertex transform and normal lighting",.apply=apply,
};
