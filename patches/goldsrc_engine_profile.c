// Optional stage timings for the exact GoldSrc engine build: inclusive totals
// per five seconds, plus per-frame exclusive (self) times dumped when a frame
// runs long (MAC32_SPIKE_MS, default 12) so spikes can be attributed to the
// stage that caused them.
#include "../src/patches.h"
#include <string.h>
#include <sys/mman.h>
#include <time.h>
struct stage {
 const char *name; uint32_t stack; int args;
 const uint8_t *pat; uint8_t patlen;   // explicit prologue when non-standard
 int frame;                            // reset the per-frame table on exit
 double watch_ms;                      // dump when this stage exceeds it
 g32 original; uint64_t count; double total; double self;
};
// Prologues that deviate from push ebp;mov esp,ebp;push ebx;edi;esi;sub esp.
static const uint8_t p_addlights[]={0x55,0x53,0x57,0x56,0x83,0xec,0x54};
static const uint8_t p_smoke[]={0x55,0x89,0xe5,0x57,0x56,0x83,0xec,0x10};
static const uint8_t p_rendermodel[]={0x55,0x89,0xe5,0x57,0x56,0x83,0xec,0x10};
static const uint8_t p_clear[]={0x55,0x89,0xe5,0x56,0x83,0xec,0x14};
// Small leaf/UI routines with non-standard prologues. Keep copied bytes before
// any PC-relative call so the trampoline does not inherit a stale displacement.
static const uint8_t p_client_triangles[]={0x55,0x89,0xe5,0x56,0x50};
static const uint8_t p_scr_fps[]={0x55,0x89,0xe5,0x56,0x83,0xec,0x34};
static const uint8_t p_extra_update[]={0x55,0x89,0xe5,0x56,0x50};
static const uint8_t p_vgui_paint[]={0x55,0x89,0xe5,0x83,0xec,0x08};
static struct stage stages[]={
 {"_SV_Frame",0x2c,0},{"_SCR_UpdateScreen",0x6c,0},{"_S_Update",0x2c,4},{"_R_RenderView",0x3c,0},{"_R_RenderScene",0x1c,0},
 {"_R_SetFrustum",0x4c,0},{"_R_SetupFrame",0x4c,0},{"_R_SetupGL",0xcc,0},{"_R_MarkLeaves",0x101c,0},
 {"_S_ExtraUpdate",0x0,0,.pat=p_extra_update,.patlen=5},
 {"_ClientDLL_DrawNormalTriangles",0x0,0,.pat=p_client_triangles,.patlen=sizeof p_client_triangles},
 {"_SCR_DrawCenterString",0x8c,0},{"_SCR_DrawPause",0x0c,0},{"_SCR_DrawDownloadText",0xcc,0},
 {"_SCR_DrawFPS",0x0,0,.pat=p_scr_fps,.patlen=sizeof p_scr_fps},
 {"_VGui_Paint",0x0,0,.pat=p_vgui_paint,.patlen=sizeof p_vgui_paint},
 {"_Sbar_Draw",0x8c,0},{"_GL_EndRendering",0xbc,0},{"_SCR_NetGraph",0x16c,0},
 {"_R_DrawWorld",0xbdc,0},{"_R_DrawEntitiesOnList",0x1c,0},{"_R_DrawViewModel",0x8c,0},{"_R_PreDrawViewModel",0x0c,0},{"_R_DrawParticles",0x16c,0},
 {"_R_GLStudioDrawPoints",0x9c,0},{"_DrawTextureChains",0x1c,0},{"_R_BlendLightmaps",0x6c,0},{"_R_DrawDecals",0x5c,1},
 {"_R_RecursiveWorldNode",0x3c,1},{"_R_DrawSequentialPoly",0x7c,1},{"_R_DrawBrushModel",0x7c,1},{"_R_DrawSkyBox",0x3c,0},
 {"_R_RenderDlights",0x2c,0},{"_R_PolyBlend",0x6c,0},{"_R_DrawSpriteModel",0x9c,1},{"_R_DrawAliasModel",0x7c,1},
 {"_R_DrawTEntitiesOnList",0x2c,1},
 {"_R_StudioSetupSkin",0x14c,2},{"_R_StudioChrome",0x6c,3},{"_R_StudioRenderFinal",0x4c,0},
 {"_R_StudioDrawPlayer",0xc3c,2},{"_R_StudioDynamicLight",0x1bc,2},
 {"_R_StudioSetupBones",0xdc,0},{"_R_RenderBrushPoly",0x1c,1},
 // Spike suspects: dynamic lightmaps, decals and effect spawning on shots.
 // Arity verified against the call sites / prologues in this exact build; gcallv
 // copies exactly this many words, so under-declaring feeds the callee garbage.
 {"_R_ReUploadLightmap",0x2c,1},{"_R_BuildLightMap",0x7c,3},{"_R_AddDynamicLights",0,1,.pat=p_addlights,.patlen=7},
 {"_R_MarkLights",0x3c,3},{"_R_PushDlights",0x0c,0},
 {"_R_DecalShoot_",0x4c,7},{"_R_DecalShoot",0x1c,5},
 {"_R_MuzzleFlash",0x2c,3},{"_R_SparkEffect",0x1c,4},{"_R_Sprite_Smoke",0x10,3,.pat=p_smoke,.patlen=8},
 {"_R_StudioDrawModel",0x1bc,1},{"_R_StudioRenderModel",0x10,0,.pat=p_rendermodel,.patlen=8},
 {"_R_Clear",0x14,0,.pat=p_clear,.patlen=7},
 {"_SequentialPolyTexSubImage2D",0,9},
};
enum { NSTAGES = sizeof stages / sizeof stages[0], TEXSUB_STAGE = NSTAGES - 1 };
#define MAXCALLS 160
static __thread struct { struct stage *s; double start, child; } cstack[MAXCALLS];
static __thread int cdepth;
static double epoch, spike_ms=12, sv_ms=5, s_ms=3;
static int dump_all;
static g32 findvar, capname, overridename;
static double now(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return t.tv_sec+t.tv_nsec/1e9;}
static void dump_frame(const char *what,double sec)
{
 unsigned idx[NSTAGES],m=0;
 for(unsigned i=0;i<NSTAGES;i++)if(stages[i].self>0.00002)idx[m++]=i;
 for(unsigned a=0;a<m;a++)for(unsigned b=a+1;b<m;b++)if(stages[idx[b]].self>stages[idx[a]].self){unsigned t=idx[a];idx[a]=idx[b];idx[b]=t;}
 fprintf(stderr,"[engine-spike] %.6f %s %.2f ms:",now(),what,sec*1000);
 for(unsigned a=0;a<m&&a<10;a++)fprintf(stderr," %s %.2f",stages[idx[a]].name+1,stages[idx[a]].self*1000);
 if(!m)fprintf(stderr," (no instrumented stage)");
 fprintf(stderr,"\n");
}
static void measure_stage(struct stage *s,g32 original,uint32_t *args,struct hres *r)
{
 double start=now();
 int pushed=0;
 if(cdepth<MAXCALLS){cstack[cdepth].s=s;cstack[cdepth].start=start;cstack[cdepth].child=0;cdepth++;pushed=1;}
 r->rax=gcallv(original,s->args,args,NULL);
 double end=now();
 s->total+=end-start;s->count++;
 if(pushed){
  cdepth--;
  double self=(end-start)-cstack[cdepth].child;
  if(self>0)s->self+=self;
  if(cdepth>0)cstack[cdepth-1].child+=end-start;
  double ms=(end-start)*1000;
  if(s->watch_ms&&ms>s->watch_ms)dump_frame(s->name+1,end-start);
  if(dump_all&&s->frame)dump_frame(s->name+1,end-start);
  if(s->frame)for(unsigned i=0;i<NSTAGES;i++)stages[i].self=0;
 }
 if(!epoch)epoch=end;
 if(end-epoch<5)return;
 if(findvar) {
  g32 cap=(g32)gcall(findvar,1,capname), override=(g32)gcall(findvar,1,overridename);
  fprintf(stderr,"[engine-profile] active fps_max=%.1f fps_override=%.1f\n",cap?*(float *)G2H(cap+12):-1,override?*(float *)G2H(override+12):-1);
 }
 for(unsigned i=0;i<NSTAGES;i++){
  struct stage *p=&stages[i];
  fprintf(stderr,"[engine-profile] %s: %llu calls, %.2f ms inclusive, %.3f ms/call\n",p->name,(unsigned long long)p->count,p->total*1000,p->count?p->total*1000/p->count:0);
  p->count=0;p->total=0;
 }
 epoch=end;
}
static void measure(struct hfn *fn,uint32_t *args,struct hres *r)
{
 struct stage *s=(struct stage *)fn->ctx;
 measure_stage(s,s->original,args,r);
}
static void measure_texsub(struct hfn *fn,uint32_t *args,struct hres *r)
{
 (void)fn;
 measure_stage(&stages[TEXSUB_STAGE],args[0],args+2,r);
}
static int install_texsub(g32 sequential_poly)
{
 static const uint8_t expected[]={0x8b,0x45,0xc4,0xff,0x10};
 if(!sequential_poly)return 0;
 g32 site=sequential_poly+0x6b8;
 if(memcmp(G2H(site),expected,sizeof expected))return 0;
 static struct hfn entry={.name="_SequentialPolyTexSubImage2D",.kind='C',.fn=(void *)measure_texsub};
 g32 host=hfn_stub(&entry);
 if(!host)return 0;
 g32 stub=low_pages(4096,PROT_READ|PROT_WRITE|PROT_EXEC);
 // Read the original QGL target and prepend it to the caller's arguments.
 uint8_t code[]={0x8b,0x45,0xc4,0xff,0x30,0xe8,0,0,0,0,0x83,0xc4,4,0xc3};
 uint32_t rel=host-(stub+10);
 memcpy(code+6,&rel,4);
 memcpy(G2H(stub),code,sizeof code);
 uint8_t call[]={0xe8,0,0,0,0};
 rel=stub-(site+sizeof call);
 memcpy(call+1,&rel,4);
 memcpy(G2H(site),call,sizeof call);
 return 1;
}
static struct hfn entries[NSTAGES];
static int apply(struct image *img)
{
 if(!getenv("MAC32_PROFILE_ENGINE"))return PATCH_OFF;
 const char *e;
 if((e=getenv("MAC32_SPIKE_MS")))spike_ms=atof(e);
 if((e=getenv("MAC32_SPIKE_SV")))sv_ms=atof(e);
 if((e=getenv("MAC32_SPIKE_S")))s_ms=atof(e);
 dump_all=getenv("MAC32_SPIKE_ALL")!=NULL;
 for(unsigned i=0;i<NSTAGES;i++)if(!strcmp(stages[i].name,"_SCR_UpdateScreen")){stages[i].frame=1;stages[i].watch_ms=spike_ms;}
 else if(!strcmp(stages[i].name,"_SV_Frame"))stages[i].watch_ms=sv_ms;
 else if(!strcmp(stages[i].name,"_S_Update"))stages[i].watch_ms=s_ms;
 findvar=macho_local_sym(img,"_Cvar_FindVar");capname=gstrdup("fps_max");overridename=gstrdup("fps_override");
 g32 addresses[NSTAGES];
 for(unsigned i=0;i<TEXSUB_STAGE;i++){
  addresses[i]=macho_local_sym(img,stages[i].name);
  uint8_t expected[12];
  const uint8_t *pat=stages[i].pat;
  unsigned n=stages[i].patlen;
  if(!pat){
   n=stages[i].stack>127?12:9;
   memcpy(expected,"\x55\x89\xe5\x53\x57\x56\x83\xec",8);
   if(n==12){expected[6]=0x81;memcpy(expected+8,&stages[i].stack,4);}
   else expected[8]=(uint8_t)stages[i].stack;
   pat=expected;
  }
  if(!addresses[i]||memcmp(G2H(addresses[i]),pat,n)){fprintf(stderr,"[engine-profile] skip %s (not found or prologue mismatch)\n",stages[i].name);continue;}
  g32 at=addresses[i],copy=low_pages(4096,PROT_READ|PROT_WRITE|PROT_EXEC);
  uint8_t *p=G2H(copy);memcpy(p,G2H(at),n);p[n]=0xe9;
  int32_t rel=(int32_t)((at+n)-(copy+n+5));memcpy(p+n+1,&rel,4);
  stages[i].original=copy;
  entries[i]=(struct hfn){.name=stages[i].name,.kind='C',.fn=(void *)measure,.ctx=&stages[i]};
  // Keep going when one hook cannot be written: earlier stages are already
  // installed, and reporting failure would mislabel a partial profiler as
  // unapplied (the pattern fixed for the Lambert patch).
  if(!patch_jump(img,stages[i].name,&entries[i]))fprintf(stderr,"[engine-profile] skip %s (hook install failed)\n",stages[i].name);
 }
 if(!install_texsub(macho_local_sym(img,"_R_DrawSequentialPoly")))
  fprintf(stderr,"[engine-profile] skip sequential poly glTexSubImage2D site\n");
 return 1;
}
const struct guest_patch patch_goldsrc_engine_profile={
 .library="hw.dylib",.sha256="df2a9e439cd6bbd0110741336e96b97824c777e092e6c4cb8e6fce75c41fbd6a",
 .game="GoldSrc",.what="measures engine stages and slow frames (MAC32_PROFILE_ENGINE)",.apply=apply,
};
