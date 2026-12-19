// Optional inclusive stage timings for the exact GoldSrc engine build.
#include "../src/patches.h"
#include <string.h>
#include <sys/mman.h>
#include <time.h>
struct stage { const char *name; uint32_t stack; g32 original; uint64_t count; double total; };
static struct stage stages[]={{"_SV_Frame",0x2c},{"_SCR_UpdateScreen",0x6c},{"_S_Update",0x2c},{"_R_RenderView",0x3c},{"_R_RenderScene",0x1c},{"_R_DrawWorld",0xbdc},{"_R_DrawEntitiesOnList",0x1c},{"_R_DrawViewModel",0x8c},{"_R_PreDrawViewModel",0x0c},{"_R_GLStudioDrawPoints",0x9c},{"_DrawTextureChains",0x1c},{"_R_BlendLightmaps",0x6c},{"_R_DrawDecals",0x5c}};
static double epoch;
static g32 findvar, capname, overridename;
static double now(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return t.tv_sec+t.tv_nsec/1e9;}
static void measure(struct hfn *fn,uint32_t *args,struct hres *r)
{
 struct stage *s=(struct stage *)fn->ctx;
 double start=now();
 r->rax=gcallv(s->original,strcmp(s->name,"_S_Update")==0?4:strcmp(s->name,"_R_DrawDecals")==0?1:0,args,NULL);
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
  if(!addresses[i]||memcmp(G2H(addresses[i]),expected,lengths[i]))return 0;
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
