#include "../src/patches.h"
#include <limits.h>
#include <math.h>
#include <xmmintrin.h>
#include <string.h>

// The engine returns four words through the i386 hidden result pointer.
struct light_color {
 uint32_t rgb[3], extra;
};

struct light_trace {
 const uint8_t *surfaces;
 const uint32_t *styles;
 g32 plane;
 float spot[3];
 int split;
};

static g32 original, client, lightspot, lightplane, styles;
static int verify, disabled;
static uint64_t checked, mismatches, fallbacks;

static inline g32 pointer_at(const uint8_t *base, unsigned offset)
{
 g32 value;
 memcpy(&value,base+offset,sizeof value);
 return value;
}

static inline uint16_t short_at(const uint8_t *base, unsigned offset)
{
 uint16_t value;
 memcpy(&value,base+offset,sizeof value);
 return value;
}

static inline long double dot(const float *point, const float *axis)
{
 return (long double)point[0]*axis[0]+(long double)point[1]*axis[1]+(long double)point[2]*axis[2];
}

static int finite_point(const float *point)
{
 return isfinite(point[0]) && isfinite(point[1]) && isfinite(point[2]);
}

static int sample_surface(struct light_trace *trace, const uint8_t *node,
                          const float *mid, struct light_color *color)
{
 unsigned count=short_at(node,0x32);
 const uint8_t *surface=trace->surfaces+0x5c*short_at(node,0x30);
 for(unsigned i=0;i<count;i++,surface+=0x5c) {
  if(surface[8]&0x20)continue;
  const float *axes=G2H(pointer_at(surface,0x2c));
  long double s=dot(mid,axes)+axes[3],t=dot(mid,axes+4)+axes[7];
  if(!(s>INT_MIN && s<=INT_MAX && t>INT_MIN && t<=INT_MAX))return -1;
  int64_t ds=(int64_t)(int)s-(int16_t)short_at(surface,0x14);
  int64_t dt=(int64_t)(int)t-(int16_t)short_at(surface,0x16);
  int width=(int16_t)short_at(surface,0x18), height=(int16_t)short_at(surface,0x1a);
  if(ds<0 || ds>width || dt<0 || dt>height)continue;
  g32 samples=pointer_at(surface,0x54);
  // An unlit matching surface ends this branch without a color hit.
  if(!samples)return 1;
  unsigned row=(width>>4)+1, layer=3*row*((height>>4)+1);
  g32 address=samples+3*((dt>>4)*row+(ds>>4));
  for(unsigned k=0;k<4 && surface[0x3c+k]!=255;k++,address+=layer) {
   const uint8_t *pixel=G2H(address);
   uint32_t scale=trace->styles[surface[0x3c+k]];
   for(unsigned c=0;c<3;c++)color->rgb[c]+=pixel[c]*scale;
  }
  for(unsigned c=0;c<3;c++)color->rgb[c]>>=8;
  if(!color->rgb[0])color->rgb[0]=1;
  return 1;
 }
 return 0;
}

static int trace_bsp(struct light_trace *trace, const uint8_t *node, const float *start,
                     const float *end, struct light_color *color, unsigned depth)
{
 for(;depth<256;depth++) {
  if((int32_t)pointer_at(node,0)<0)return 1;
  g32 plane=pointer_at(node,0x24);
  const float *axis=G2H(plane);
  unsigned dimension=((const uint8_t *)axis)[16];
  // For a positive unit normal, comparing that coordinate directly gives
  // the same side as the extended dot product minus the plane distance.
  if(dimension<3 && axis[dimension]==1 &&
     axis[(dimension+1)%3]==0 && axis[(dimension+2)%3]==0 && isfinite(axis[3])) {
   unsigned side=start[dimension]<axis[3];
   if(side==(end[dimension]<axis[3])) {
    node=G2H(pointer_at(node,0x28+4*side));
    continue;
   }
  }
  // Keep the plane arithmetic extended until the original float stores.
  long double front=dot(start,axis)-axis[3],back=dot(end,axis)-axis[3];
  unsigned side=front<0;
  if(side==(back<0)) {
   node=G2H(pointer_at(node,0x28+4*side));
   continue;
  }

  long double fraction=front/(front-back);
  float mid[3];
  for(unsigned c=0;c<3;c++)
   mid[c]=(float)(start[c]+((long double)end[c]-start[c])*fraction);
  if(!finite_point(mid) ||
     !trace_bsp(trace,G2H(pointer_at(node,0x28+4*side)),start,mid,color,depth+1))
   return 0;
  if(color->rgb[0] || color->rgb[1] || color->rgb[2])return 1;

  trace->plane=plane;
  memcpy(trace->spot,mid,sizeof mid);
  trace->split=1;
  int sampled=sample_surface(trace,node,mid,color);
  if(sampled)return sampled>0;
  return trace_bsp(trace,G2H(pointer_at(node,0x28+4*(side^1))),mid,end,color,depth+1);
 }
 return 0;
}

static void recursive_light(uint32_t *args, struct hres *r)
{
 r->flags=F_POP4;
 uint16_t mode;
 __asm__ volatile("fnstcw %0" : "=m"(mode));
 g32 model=pointer_at(G2H(client),0x1a34ec);
 struct light_trace trace={.surfaces=G2H(pointer_at(G2H(model),0xb4)),.styles=G2H(styles)};
 struct light_color color={0};
 if(disabled || (mode&0x0f3f)!=0x033f || (_mm_getcsr()&0x1fc0)!=0x1f80 ||
    !finite_point(G2H(args[2])) || !finite_point(G2H(args[3])) ||
    !trace_bsp(&trace,G2H(args[1]),G2H(args[2]),G2H(args[3]),&color,0)) {
  if(verify && ++fallbacks==1)
   fprintf(stderr,"[studio-dynlight] fallback x87=%#x\n",mode);
  r->rax=gcallv(original,4,args,NULL);
  return;
 }
 if(verify) {
  if(!trace.split) {
   trace.plane=*(g32 *)G2H(lightplane);
   memcpy(trace.spot,G2H(lightspot),sizeof trace.spot);
  }
  r->rax=gcallv(original,4,args,NULL);
  checked++;
  if(memcmp(G2H(args[0]),&color,sizeof color) || trace.plane!=*(g32 *)G2H(lightplane) ||
     memcmp(G2H(lightspot),trace.spot,sizeof trace.spot)) {
   mismatches++;
   disabled=1;
  }
  if(checked==1 || !(checked%10000) || mismatches)
   fprintf(stderr,"[studio-dynlight] checked=%llu mismatches=%llu fallbacks=%llu x87=%#x\n",
           (unsigned long long)checked,(unsigned long long)mismatches,
           (unsigned long long)fallbacks,mode);
  return;
 }
 memcpy(G2H(args[0]),&color,sizeof color);
 if(trace.split) {
  *(g32 *)G2H(lightplane)=trace.plane;
  memcpy(G2H(lightspot),trace.spot,sizeof trace.spot);
 }
 r->rax=args[0];
}

static struct hfn entry={
 .name="mac32_recursive_light",.kind='R',.fn=recursive_light,.keep_gl_batch=1,
};

static int matches_call(g32 at, g32 target)
{
 const uint8_t *code=G2H(at);
 return code[0]==0xe8 && at+5+pointer_at(code,1)==target &&
        !memcmp(code+5,"\x83\xec\x04",3);
}

static int apply(struct image *img)
{
 const char *enabled=getenv("MAC32_STUDIO_DYNLIGHT");
 verify=getenv("MAC32_STUDIO_DYNLIGHT_VERIFY")!=NULL;
 if(!verify && (!enabled || strcmp(enabled,"1")))return 0;
 original=macho_local_sym(img,"_RecursiveLightPoint");
 g32 vec=macho_local_sym(img,"_R_LightVec"), point=macho_local_sym(img,"_R_LightPoint");
 static const uint8_t prologue[]={0x55,0x89,0xe5,0x53,0x57,0x56,0x83,0xec,0x6c,0xe8,0,0,0,0,0x59};
 if(!original || !vec || !point || memcmp(G2H(original),prologue,sizeof prologue))return 0;
 client=macho_local_sym(img,"_cl");
 styles=macho_local_sym(img,"_d_lightstylevalue");
 lightplane=macho_local_sym(img,"_lightplane");
 lightspot=macho_local_sym(img,"_lightspot");
 // Route external callers to the host and leave guest recursion intact for verification.
 g32 sites[]={vec+0x45,point+0x67};
 if(!client || !styles || !lightplane || !lightspot ||
    !matches_call(sites[0],original) || !matches_call(sites[1],original))return 0;
 g32 thunk=hfn_stub(&entry);
 for(unsigned i=0;i<sizeof sites/sizeof sites[0];i++) {
  uint32_t rel=thunk-(sites[i]+5);
  memcpy(G2H(sites[i]+1),&rel,sizeof rel);
 }
 return 1;
}

const struct guest_patch patch_goldsrc_dynlight={
 .library="hw.dylib",.sha256="df2a9e439cd6bbd0110741336e96b97824c777e092e6c4cb8e6fce75c41fbd6a",
 .game="GoldSrc",.what="native BSP light sampling (MAC32_STUDIO_DYNLIGHT)",.apply=apply,
};
