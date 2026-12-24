// Optional frame-delivery measurement for the SDL builds of GoldSrc and Source.
#include "../src/patches.h"
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <stdlib.h>
static g32 original;
static double last, started, frames[4096];
static unsigned count;
static FILE *csv;
static int csv_checked;
static unsigned csv_count;
static int compare(const void *a,const void *b) { double x=*(const double *)a,y=*(const double *)b; return (x>y)-(x<y); }
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return t.tv_sec+t.tv_nsec/1e9; }
static void swap(uint32_t *args,struct hres *r)
{
 r->rax=gcall(original,1,A(0));
 double t=now();
 if(!csv_checked){
  csv_checked=1;
  const char *path=getenv("MAC32_FRAMECSV");
  if(path)csv=fopen(path,"w");
 }
 if(csv && last){
  fprintf(csv,"%.9f,%.9f\n",t,(t-last)*1000);
  if(!(++csv_count%120))fflush(csv);
 }
 if(last && count<4096)frames[count++]=(t-last)*1000;
 last=t;
 if(!started)started=t;
 if(t-started<5 || !count)return;
 qsort(frames,count,sizeof *frames,compare);
 fprintf(stderr,"[frames] %.1f FPS; median %.2f ms; p99 %.2f ms; max %.2f ms (%u frames)\n",count/(t-started),frames[count/2],frames[(count-1)*99/100],frames[count-1],count);
 count=0;started=t;
}
static struct hfn entry=R("mac32_measure_swap",swap);
static int apply(struct image *img)
{
 if(!getenv("MAC32_FRAMESTATS"))return PATCH_OFF;
 g32 at=macho_local_sym(img,"_SDL_GL_SwapWindow_REAL");
 if(!at)return 0;
 static const uint8_t prologue[]={0x55,0x89,0xe5,0x56,0x83,0xec};	// then the size of the frame
 uint8_t *p=G2H(at);
 if(memcmp(p,prologue,6))return 0;
 original=low_pages(4096,PROT_READ|PROT_WRITE|PROT_EXEC);
 uint8_t *q=G2H(original);memcpy(q,p,7);q[7]=0xe9;
 int32_t rel=(int32_t)((at+7)-(original+12));memcpy(q+8,&rel,4);
 return patch_jump(img,"_SDL_GL_SwapWindow_REAL",&entry);
}
const struct guest_patch patch_goldsrc_frametimes={
 .library="libSDL2-2.0.0.dylib", .sha256="0c3b392c687a35c58f3b0f170312612a5cb56ad7c8d37a1ba0c53861309ef496",
 .game="GoldSrc SDL", .what="measures frame delivery (MAC32_FRAMESTATS)", .apply=apply,
};
const struct guest_patch patch_source_frametimes={
 .library="libSDL2-2.0.0.dylib", .sha256="9c071d1e3881b3d07c304edfcf92d9e5e6864187265fcb81b30924a367c149bc",
 .game="Counter-Strike: Source, Team Fortress 2 SDL", .what="measures frame delivery (MAC32_FRAMESTATS)", .apply=apply,
};
