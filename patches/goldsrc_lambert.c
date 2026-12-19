// Reuse exact Lambert outputs within one studio draw; original code handles misses.
#include "../src/patches.h"
#include <string.h>
#include <sys/mman.h>
#include <pthread.h>
#include <time.h>
#include <math.h>
#include <OpenGL/gl.h>
struct cached { uint32_t epoch,key[17],output[3],attenuation[3]; };
static struct cached cache[1024];
static uint32_t epoch;
static g32 original_lambert,original_draw,numlights,radii,colors,linear_gamma,screen_gamma;
static float gamma_scale;
static uint64_t calls,hits,verified,mismatches,original_ns,original_calls;
static void call_original(uint32_t *args,struct hres *r)
{
 struct timespec before,after;
 int timing=getenv("MAC32_LAMBERT_TIME")!=NULL;
 if(timing)clock_gettime(CLOCK_MONOTONIC,&before);
 r->rax=gcallv(original_lambert,4,args,NULL);
 if(timing){clock_gettime(CLOCK_MONOTONIC,&after);original_ns+=(after.tv_sec-before.tv_sec)*1000000000ull+after.tv_nsec-before.tv_nsec;original_calls++;}
}
static void native_lambert(uint32_t *args,int n)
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
  int value=(int)((long double)totals[c]+((int *)G2H(linear_gamma))[index]);
  output[c]=value>=1024?1:(float)((long double)((int *)G2H(screen_gamma))[value]/gamma_scale);
 }
}
static void lambert(uint32_t *args,struct hres *r)
{
 int n=*(int *)G2H(numlights);
 if(!pthread_main_np() || n<1 || n>3){call_original(args,r);return;}
 const char *native=getenv("MAC32_LAMBERT_NATIVE");
 if(native && !strcmp(native,"1")) {
  uint32_t saved_attenuation[3],native_attenuation[3],native_output[3];
  for(int i=0;i<n;i++)memcpy(&saved_attenuation[i],G2H(args[0]+16*i+12),4);
  native_lambert(args,n);calls++;
  if(getenv("MAC32_LAMBERT_VERIFY")) {
   memcpy(native_output,G2H(args[3]),12);
   for(int i=0;i<n;i++) {memcpy(&native_attenuation[i],G2H(args[0]+16*i+12),4);memcpy(G2H(args[0]+16*i+12),&saved_attenuation[i],4);}
   call_original(args,r);verified++;
   int different=memcmp(native_output,G2H(args[3]),12)!=0;
   for(int i=0;i<n;i++)if(memcmp(&native_attenuation[i],G2H(args[0]+16*i+12),4))different=1;
   if(different && !mismatches++)fprintf(stderr,"[lambert-cache] NATIVE OUTPUT MISMATCH\n");
  }
  return;
 }
 uint32_t key[17]={args[0],(uint32_t)n};
 memcpy(key+2,G2H(args[1]),12);memcpy(key+5,G2H(args[2]),12);
 for(int i=0;i<n;i++)memcpy(key+8+i*3,G2H(args[0]+i*16),12);
 uint32_t hash=2166136261u;for(unsigned i=0;i<17;i++)hash=(hash^key[i])*16777619;
 struct cached *entry=&cache[hash%1024];calls++;
 if(epoch && entry->epoch==epoch && !memcmp(entry->key,key,sizeof key)) {
  hits++;
  if(getenv("MAC32_LAMBERT_VERIFY")) {
   call_original(args,r);verified++;
   if(memcmp(G2H(args[3]),entry->output,12)) {
    if(!mismatches++)fprintf(stderr,"[lambert-cache] OUTPUT MISMATCH\n");
    return;
   }
  }
  memcpy(G2H(args[3]),entry->output,12);
  for(int i=0;i<n;i++)memcpy(G2H(args[0]+i*16+12),&entry->attenuation[i],4);
  return;
 }
 call_original(args,r);
 entry->epoch=epoch;memcpy(entry->key,key,sizeof key);memcpy(entry->output,G2H(args[3]),12);
 for(int i=0;i<n;i++)memcpy(&entry->attenuation[i],G2H(args[0]+i*16+12),4);
}
static void draw(uint32_t *args,struct hres *r)
{
 if(pthread_main_np()) {if(!++epoch){memset(cache,0,sizeof cache);epoch=1;}}
 r->rax=gcallv(original_draw,0,args,NULL);
 static unsigned draws;
 if(pthread_main_np() && !(++draws%200))fprintf(stderr,"[lambert-cache] calls=%llu hits=%llu verified=%llu mismatches=%llu original_calls=%llu original_ms=%.3f\n",(unsigned long long)calls,(unsigned long long)hits,(unsigned long long)verified,(unsigned long long)mismatches,(unsigned long long)original_calls,original_ns/1e6);
}
static uint64_t mesh_calls,mesh_vertices;
static void mesh(uint32_t *args,struct hres *r)
{
 uint32_t *regs=G2H(args[0]);
 g32 pic=regs[4],frame=regs[2];
 const int16_t *commands=G2H(regs[6]+regs[5]);
 int count=*commands++;mesh_calls++;
 if(!count)return;
 float scale_s=*(float *)G2H(frame-0x4c),scale_t=*(float *)G2H(frame-0x50);
 g32 normals=*(g32 *)G2H(frame-0x54);
 int flip=*(int *)G2H(frame-0x5c),remaining=0;
 int limit=(int)*(uint8_t *)G2H(pic+0x1aca9b)<<11;
 do {
  remaining=count<0?-count:count;
  glBegin(count<0?GL_TRIANGLE_FAN:GL_TRIANGLE_STRIP);
  while(remaining>0 && commands[1]<limit) {
   int vertex=commands[0],normal=commands[1];
   glTexCoord2f((float)((long double)scale_s*commands[2]),(float)((long double)scale_t*commands[3]));
   g32 normal_ptr=normals+12*normal;
   if(flip) {
    float *source=G2H(normal_ptr),*mirror=G2H(frame-0x28);
    mirror[0]=source[0];mirror[1]=-source[1];mirror[2]=source[2];
    normal_ptr=frame-0x28;
   }
   g32 base=*(g32 *)G2H(pic+0x1aca97)+12*normal;
   uint32_t values[]={pic+0x1aca9f+48*vertex,normal_ptr,base,frame-0x1c};
   int n=*(int *)G2H(numlights);
   if(n>=0 && n<=3)native_lambert(values,n);
   else call_original(values,r);
   float *rgb=G2H(frame-0x1c);
   glColor4f(rgb[0],rgb[1],rgb[2],*(float *)G2H(*(g32 *)G2H(pic+0x1489ab)));
   g32 positions=*(g32 *)G2H(*(g32 *)G2H(pic+0x148a13));
   float *v=G2H(positions+12*vertex);glVertex3f(v[0],v[1],v[2]);
   commands+=4;remaining--;mesh_vertices++;
  }
  glEnd();count=*commands++;
 }while(count);
 // esi and edi are the two loop-carried registers on exit.
 regs[1]=H2G(commands);regs[0]=remaining;
 if(!(mesh_calls%200))fprintf(stderr,"[studio-mesh] calls=%llu vertices=%llu\n",(unsigned long long)mesh_calls,(unsigned long long)mesh_vertices);
}
static struct hfn mesh_entry=R("mac32_native_studio_mesh",mesh);
static struct hfn light_entry=R("mac32_cached_lambert",lambert),draw_entry=R("mac32_lambert_epoch",draw);
static g32 copy_prologue(g32 at,unsigned n)
{
 g32 copy=low_pages(4096,PROT_READ|PROT_WRITE|PROT_EXEC);uint8_t *p=G2H(copy);
 memcpy(p,G2H(at),n);p[n]=0xe9;int32_t rel=at+n-(copy+n+5);memcpy(p+n+1,&rel,4);return copy;
}
static int apply(struct image *img)
{
 const char *enabled=getenv("MAC32_LAMBERT_CACHE"),*mesh_enabled=getenv("MAC32_STUDIO_MESH");
 int use_cache=enabled&&!strcmp(enabled,"1"),use_mesh=mesh_enabled&&!strcmp(mesh_enabled,"1");
 if(!use_cache&&!use_mesh)return 0;
 g32 light=macho_local_sym(img,"_R_LightLambert"),render=macho_local_sym(img,"_R_GLStudioDrawPoints");
 if(!light||!render)return 0;
 const uint8_t a[]={0x55,0x53,0x57,0x56,0x83,0xec,0x5c};
 const uint8_t b[]={0x55,0x89,0xe5,0x53,0x57,0x56,0x81,0xec,0x9c,0,0,0};
 if(memcmp(G2H(light),a,sizeof a)||memcmp(G2H(render),b,sizeof b))return 0;
 numlights=light+12+0x187c64;
 radii=macho_local_sym(img,"_locallightR2");colors=radii+12;
 linear_gamma=macho_local_sym(img,"_lineargammatable");screen_gamma=macho_local_sym(img,"_screengammatable");
 gamma_scale=*(float *)G2H(light-0x39450+0x16aa58);
 if(!radii||!linear_gamma||!screen_gamma)return 0;
 original_lambert=copy_prologue(light,sizeof a);original_draw=copy_prologue(render,sizeof b);
 if(use_mesh) {
  g32 at=render+0x8a0,resume=render+0xbb0;
  const uint8_t expected[]={0x66,0x8b,0x04,0x11,0x66,0x85,0xc0};
  const uint8_t continuation[]={0x83,0x7d,0x84,0};
  if(memcmp(G2H(at),expected,sizeof expected)||memcmp(G2H(resume),continuation,sizeof continuation))return 0;
  g32 wrapper=low_pages(4096,PROT_READ|PROT_WRITE|PROT_EXEC),stub=hfn_stub(&mesh_entry);
  uint8_t *p=G2H(wrapper);const uint8_t begin[]={0x60,0x54,0xe8};memcpy(p,begin,3);
  int32_t rel=stub-(wrapper+7);memcpy(p+3,&rel,4);
  const uint8_t end[]={0x83,0xc4,4,0x61,0xe9};memcpy(p+7,end,5);rel=resume-(wrapper+16);memcpy(p+12,&rel,4);
  p=G2H(at);p[0]=0xe9;rel=wrapper-(at+5);memcpy(p+1,&rel,4);
 }
 if(!use_cache)return 1;
 if(!patch_jump(img,"_R_GLStudioDrawPoints",&draw_entry))return 0;
 // A zero-light call stays entirely in guest mode, as its original body is tiny.
 g32 wrapper=low_pages(4096,PROT_READ|PROT_WRITE|PROT_EXEC),stub=hfn_stub(&light_entry);
 uint8_t *p=G2H(wrapper);p[0]=0x83;p[1]=0x3d;memcpy(p+2,&numlights,4);p[6]=0;
 p[7]=0x0f;p[8]=0x84;int32_t rel=original_lambert-(wrapper+13);memcpy(p+9,&rel,4);
 p[13]=0xe9;rel=stub-(wrapper+18);memcpy(p+14,&rel,4);
 p=G2H(light);p[0]=0xe9;rel=wrapper-(light+5);memcpy(p+1,&rel,4);return 1;
}
const struct guest_patch patch_goldsrc_lambert={
 .library="hw.dylib",.sha256="df2a9e439cd6bbd0110741336e96b97824c777e092e6c4cb8e6fce75c41fbd6a",
 .game="GoldSrc",.what="optional Lambert cache/native studio mesh submission",.apply=apply,
};
