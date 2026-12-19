// Optional inclusive stage timings for the exact GoldSrc engine build.
#include "../src/patches.h"
#include <string.h>
#include <sys/mman.h>
#include <time.h>
struct stage { const char *name; uint32_t stack; int args; g32 original; uint64_t count; double total; };
static struct stage stages[]={
 {"_SV_Frame",0x2c,0},{"_SCR_UpdateScreen",0x6c,0},{"_S_Update",0x2c,4},{"_R_RenderView",0x3c,0},{"_R_RenderScene",0x1c,0},
 {"_R_DrawWorld",0xbdc,0},{"_R_DrawEntitiesOnList",0x1c,0},{"_R_DrawViewModel",0x8c,0},{"_R_PreDrawViewModel",0x0c,0},
 {"_R_GLStudioDrawPoints",0x9c,0},{"_DrawTextureChains",0x1c,0},{"_R_BlendLightmaps",0x6c,0},{"_R_DrawDecals",0x5c,1},
 {"_R_RecursiveWorldNode",0x3c,1},{"_R_DrawSequentialPoly",0x7c,1},{"_R_DrawBrushModel",0x7c,1},{"_R_DrawSkyBox",0x3c,0},
 {"_R_RenderDlights",0x2c,0},{"_R_PolyBlend",0x6c,0},{"_R_DrawSpriteModel",0x9c,1},{"_R_DrawAliasModel",0x7c,1},
 {"_R_DrawTEntitiesOnList",0x2c,1},
 {"_R_StudioSetupSkin",0x14c,2},{"_R_StudioChrome",0x6c,3},{"_R_StudioRenderFinal",0x4c,0},
 {"_R_StudioDrawPlayer",0xc3c,2},{"_R_StudioDynamicLight",0x1bc,2},
 {"_R_StudioSetupBones",0xdc,0},{"_R_RenderBrushPoly",0x1c,1}
};
static double epoch;
static g32 findvar, capname, overridename;
static double now(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return t.tv_sec+t.tv_nsec/1e9;}
static void measure(struct hfn *fn,uint32_t *args,struct hres *r)
{
 struct stage *s=(struct stage *)fn->ctx;
 double start=now();
 r->rax=gcallv(s->original,s->args,args,NULL);
 double end=now();s->total+=end-start;s->count++;
 if(!epoch)epoch=end;
 if(end-epoch<5)return;
 if(findvar) {
  g32 cap=(g32)gcall(findvar,1,capname), override=(g32)gcall(findvar,1,overridename);
  fprintf(stderr,"[engine-profile] active fps_max=%.1f fps_override=%.1f\n",cap?*(float *)G2H(cap+12):-1,override?*(float *)G2H(override+12):-1);
 }
 for(unsigned i=0;i<sizeof stages/sizeof stages[0];i++){
  struct stage *p=&stages[i];
  fprintf(stderr,"[engine-profile] %s: %llu calls, %.2f ms inclusive, %.3f ms/call\n",p->name,(unsigned long long)p->count,p->total*1000,p->count?p->total*1000/p->count:0);
  p->count=0;p->total=0;
 }
 epoch=end;
}
enum { NSTAGES = sizeof stages / sizeof stages[0] };
static struct hfn entries[NSTAGES];
static int apply(struct image *img)
{
 if(!getenv("MAC32_PROFILE_ENGINE"))return 0;
 findvar=macho_local_sym(img,"_Cvar_FindVar");capname=gstrdup("fps_max");overridename=gstrdup("fps_override");
 g32 addresses[NSTAGES];
 unsigned lengths[NSTAGES];
 for(unsigned i=0;i<NSTAGES;i++){
  addresses[i]=macho_local_sym(img,stages[i].name);
  uint8_t expected[12]={0x55,0x89,0xe5,0x53,0x57,0x56,0x83,0xec};
  lengths[i]=stages[i].stack>127?12:9;
  if(lengths[i]==12){expected[6]=0x81;memcpy(expected+8,&stages[i].stack,4);}
  else expected[8]=(uint8_t)stages[i].stack;
  if(!addresses[i]||memcmp(G2H(addresses[i]),expected,lengths[i])){fprintf(stderr,"[engine-profile] patch check failed for %s at %x\n",stages[i].name,addresses[i]);return 0;}
 }
 for(unsigned i=0;i<NSTAGES;i++){
  g32 at=addresses[i],copy=low_pages(4096,PROT_READ|PROT_WRITE|PROT_EXEC);
  unsigned n=lengths[i];
  uint8_t *p=G2H(copy);memcpy(p,G2H(at),n);p[n]=0xe9;
  int32_t rel=(int32_t)((at+n)-(copy+n+5));memcpy(p+n+1,&rel,4);
  stages[i].original=copy;
  entries[i]=(struct hfn){.name=stages[i].name,.kind='C',.fn=(void *)measure,.ctx=&stages[i]};
  if(!patch_jump(img,stages[i].name,&entries[i]))return 0;
 }
 return 1;
}
const struct guest_patch patch_goldsrc_engine_profile={
 .library="hw.dylib",.sha256="df2a9e439cd6bbd0110741336e96b97824c777e092e6c4cb8e6fce75c41fbd6a",
 .game="GoldSrc",.what="measures engine stages (MAC32_PROFILE_ENGINE)",.apply=apply,
};
