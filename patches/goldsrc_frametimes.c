// Optional frame-delivery measurement for this SDL build.
#include "../src/patches.h"
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <stdlib.h>
#include <limits.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
static g32 original;
static double last, started, frames[4096];
static unsigned count;
static FILE *csv;
static int csv_checked;
static unsigned csv_count;
static const char *capture_dir;
static double capture_started,capture_last;
static unsigned capture_count;
static size_t capture_bytes;
static double capture_delay,capture_rate=15.0,capture_duration=7.0;
static unsigned char *capture_pixels;
static size_t capture_capacity;
enum { CAPTURE_MAX_WIDTH=4096, CAPTURE_MAX_HEIGHT=4096, CAPTURE_MAX_FRAMES=120, CAPTURE_MAX_BYTES=256*1024*1024 };
static int compare(const void *a,const void *b) { double x=*(const double *)a,y=*(const double *)b; return (x>y)-(x<y); }
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return t.tv_sec+t.tv_nsec/1e9; }
static void capture_frame(void)
{
 if(!capture_dir || capture_count>=CAPTURE_MAX_FRAMES)return;
 double stamp=now();
 if(!capture_started)capture_started=stamp;
 double elapsed=stamp-capture_started;
 if(elapsed<capture_delay || elapsed>=capture_delay+capture_duration ||
    (capture_last && stamp-capture_last<1.0/capture_rate))return;
 CGLContextObj context=CGLGetCurrentContext();
 if(!context)return;
 GLint viewport[4],render_mode=0,double_buffer=0,read_buffer=0,framebuffer=0;
 glGetIntegerv(GL_VIEWPORT,viewport);glGetIntegerv(GL_RENDER_MODE,&render_mode);
 glGetIntegerv(GL_DOUBLEBUFFER,&double_buffer);glGetIntegerv(GL_READ_BUFFER,&read_buffer);
 glGetIntegerv(GL_FRAMEBUFFER_BINDING_EXT,&framebuffer);
 int width=viewport[2],height=viewport[3]/2;
 if(render_mode!=GL_RENDER || !double_buffer || framebuffer || viewport[0]<0 || viewport[1]<0 ||
    width<1 || height<1 || width>CAPTURE_MAX_WIDTH || height*2>CAPTURE_MAX_HEIGHT)return;
 GLint alignment,row_length,skip_pixels,skip_rows,swap_bytes,lsb_first,pbo;
 glGetIntegerv(GL_PACK_ALIGNMENT,&alignment);glGetIntegerv(GL_PACK_ROW_LENGTH,&row_length);
 glGetIntegerv(GL_PACK_SKIP_PIXELS,&skip_pixels);glGetIntegerv(GL_PACK_SKIP_ROWS,&skip_rows);
 glGetIntegerv(GL_PACK_SWAP_BYTES,&swap_bytes);glGetIntegerv(GL_PACK_LSB_FIRST,&lsb_first);
 glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING,&pbo);
 size_t bytes=(size_t)width*(size_t)height*3;
 if(bytes>CAPTURE_MAX_WIDTH*(size_t)(CAPTURE_MAX_HEIGHT/2)*3)return;
 if(bytes+64>CAPTURE_MAX_BYTES-capture_bytes)return;
 if(bytes>capture_capacity) {
  unsigned char *next=realloc(capture_pixels,bytes);
  if(!next)return;
  capture_pixels=next;capture_capacity=bytes;
 }
 glBindBuffer(GL_PIXEL_PACK_BUFFER,0);
 glPixelStorei(GL_PACK_ALIGNMENT,1);glPixelStorei(GL_PACK_ROW_LENGTH,0);
 glPixelStorei(GL_PACK_SKIP_PIXELS,0);glPixelStorei(GL_PACK_SKIP_ROWS,0);
 glPixelStorei(GL_PACK_SWAP_BYTES,GL_FALSE);glPixelStorei(GL_PACK_LSB_FIRST,GL_FALSE);
 glReadBuffer(GL_BACK);
 glReadPixels(viewport[0],viewport[1],width,height,GL_RGB,GL_UNSIGNED_BYTE,capture_pixels);
 glReadBuffer((GLenum)read_buffer);
 glPixelStorei(GL_PACK_ALIGNMENT,alignment);glPixelStorei(GL_PACK_ROW_LENGTH,row_length);
 glPixelStorei(GL_PACK_SKIP_PIXELS,skip_pixels);glPixelStorei(GL_PACK_SKIP_ROWS,skip_rows);
 glPixelStorei(GL_PACK_SWAP_BYTES,swap_bytes);glPixelStorei(GL_PACK_LSB_FIRST,lsb_first);
 glBindBuffer(GL_PIXEL_PACK_BUFFER,(GLuint)pbo);
 struct timespec ts;clock_gettime(CLOCK_MONOTONIC,&ts);
 char path[PATH_MAX];int n=snprintf(path,sizeof path,"%s/viewmodel-%lld-%09ld.ppm",capture_dir,(long long)ts.tv_sec,ts.tv_nsec);
 if(n<0 || (size_t)n>=sizeof path)return;
 FILE *out=fopen(path,"wb");if(!out)return;
 fprintf(out,"P6\n%d %d\n255\n",width,height);
 for(int y=height-1;y>=0;y--)fwrite(capture_pixels+(size_t)y*width*3,3,(size_t)width,out);
 fclose(out);capture_bytes+=bytes+64;capture_count++;capture_last=stamp;
 fprintf(stderr,"[viewmodel-capture] %s (%d x %d, %u/%u)\n",path,width,height,capture_count,CAPTURE_MAX_FRAMES);
}
static void swap(uint32_t *args,struct hres *r)
{
 capture_frame();
 double pre=now();
 r->rax=gcall(original,1,A(0));
 double t=now();
 // A long present means the GL thread is behind: the wait lands here (inside
 // SCR_UpdateScreen) and shows up as SCR self time, not as a render stage.
 if(getenv("MAC32_SWAPSTATS")){
  double ms=(t-pre)*1000;
  if(ms>3)fprintf(stderr,"[swap-slow] %.6f swap %.2f ms\n",t,ms);
 }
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
 const char *dir=getenv("MAC32_FLICKER_CAPTURE_DIR");
 int frame_stats=getenv("MAC32_FRAMESTATS")!=NULL;
 if(!frame_stats && (!dir || !*dir))return PATCH_OFF;
 if(dir && *dir) {
  capture_dir=dir;
  const char *delay=getenv("MAC32_FLICKER_CAPTURE_DELAY"),*rate=getenv("MAC32_FLICKER_CAPTURE_FPS"),*duration=getenv("MAC32_FLICKER_CAPTURE_SECONDS");
  if(delay){double value=strtod(delay,NULL);if(value>=0 && value<=60)capture_delay=value;}
  if(rate){double value=strtod(rate,NULL);if(value>=1 && value<=30)capture_rate=value;}
  if(duration){double value=strtod(duration,NULL);if(value>=1 && value<=10)capture_duration=value;}
  fprintf(stderr,"[viewmodel-capture] enabled dir=%s delay=%.2fs fps=%.1f duration=%.2fs max_bytes=%u\n",capture_dir,capture_delay,capture_rate,capture_duration,CAPTURE_MAX_BYTES);
 }
 g32 at=macho_local_sym(img,"_SDL_GL_SwapWindow_REAL");
 if(!at)return 0;
 static const uint8_t prologue[]={0x55,0x89,0xe5,0x56,0x83,0xec,0x14};
 uint8_t *p=G2H(at);
 if(memcmp(p,prologue,7))return 0;
 original=low_pages(4096,PROT_READ|PROT_WRITE|PROT_EXEC);
 uint8_t *q=G2H(original);memcpy(q,p,7);q[7]=0xe9;
 int32_t rel=(int32_t)((at+7)-(original+12));memcpy(q+8,&rel,4);
 return patch_jump(img,"_SDL_GL_SwapWindow_REAL",&entry);
}
const struct guest_patch patch_goldsrc_frametimes={
 .library="libSDL2-2.0.0.dylib", .sha256="0c3b392c687a35c58f3b0f170312612a5cb56ad7c8d37a1ba0c53861309ef496",
 .game="GoldSrc SDL", .what="measures frame delivery (MAC32_FRAMESTATS)", .apply=apply,
};
