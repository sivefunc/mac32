// Render classic aspect ratios into the desktop fullscreen backbuffer.
#include "../src/patches.h"
#include <string.h>
#include <ApplicationServices/ApplicationServices.h>
static g32 video, addmode;
static void setup_modes(uint32_t *args, struct hres *r)
{
 (void)args;
 g32 object = *(g32 *)G2H(video);
 static const int sizes[][2] = {{640,480},{800,600},{1024,768},{1280,960},{1280,1024},{1600,1200},{1280,720},{1920,1080}};
 for (unsigned i=0;i<sizeof sizes/sizeof sizes[0];i++)
  gcall(addmode,4,object,sizes[i][0],sizes[i][1],32);
 CFArrayRef modes=CGDisplayCopyAllDisplayModes(CGMainDisplayID(),NULL);
 if(modes){
  for(CFIndex i=0;i<CFArrayGetCount(modes);i++){
   CGDisplayModeRef mode=(CGDisplayModeRef)CFArrayGetValueAtIndex(modes,i);
   gcall(addmode,4,object,(int)CGDisplayModeGetWidth(mode),(int)CGDisplayModeGetHeight(mode),32);
  }
  CFRelease(modes);
 }
 r->rax=0;
}
static struct hfn setup = R("mac32_goldsrc_video_modes",setup_modes);
static int apply(struct image *img)
{
 g32 fn=macho_local_sym(img,"__Z18SetupSDLVideoModesv");
 g32 change=macho_local_sym(img,"__ZN17CVideoMode_OpenGL33ChangeDisplaySettingsToFullscreenEv");
 addmode=macho_local_sym(img,"__ZN17CVideoMode_Common7AddModeEiii");
 if(!fn||!change||!addmode)return 0;
 uint8_t *p=G2H(change+0x29);
 static const uint8_t old[]={0xbf,1,0,0,0};
 if(memcmp(p,old,5))return 0;
 // Resolve the video object from this build's PIC load in SetupSDLVideoModes.
 video=fn + 0xe + 0x71a93e;
 if(!patch_jump(img,"__Z18SetupSDLVideoModesv",&setup))return 0;
 uint32_t desktop=0x1001;
 memcpy(p+1,&desktop,4);
 return 1;
}
const struct guest_patch patch_goldsrc_video={
 .library="hw.dylib", .sha256="df2a9e439cd6bbd0110741336e96b97824c777e092e6c4cb8e6fce75c41fbd6a",
 .game="GoldSrc", .what="offers classic render resolutions using desktop fullscreen", .apply=apply,
};
