// Optional timing for CS client-side player model setup.
#include "../src/patches.h"
#include <string.h>
#include <sys/mman.h>
#include <time.h>
struct stage { const char *name; uint32_t stack, nargs; g32 original; unsigned count; double total; };
static struct stage stages[]={
 {"__ZN24CGameStudioModelRenderer20SetupClientAnimationEP14entity_state_s",0x3c,2},
 {"__ZN20CStudioModelRenderer16StudioMergeBonesEP7model_s",0x7c,2},
 {"__ZN24CGameStudioModelRenderer16StudioSetupBonesEv",0xac,1},
 {"__ZN24CGameStudioModelRenderer16StudioDrawPlayerEiP14entity_state_s",0x1c,3},
 {"__ZN24CGameStudioModelRenderer17_StudioDrawPlayerEiP14entity_state_s",0xc3c,3},
 {"__ZN20CStudioModelRenderer16StudioSetupBonesEv",0xcc,1},
 {"__ZN20CStudioModelRenderer15StudioDrawModelEi",0x1bc,2},
 {"__ZN20CStudioModelRenderer16StudioDrawPlayerEiP14entity_state_s",0xc0c,3},
 {"__ZN20CStudioModelRenderer17StudioRenderModelEv",0xc,1},
 {"__ZN20CStudioModelRenderer26StudioRenderFinal_HardwareEv",0x1c,1},
 {"__ZN20CStudioModelRenderer19StudioCalcRotationsEPA3_fPA4_fP16mstudioseqdesc_tP13mstudioanim_tf",0x8c,6},
 {"__ZN20CStudioModelRenderer16StudioSlerpBonesEPA4_fPA3_fS1_S3_f",0x3c,6},
};
enum { COUNT=sizeof stages/sizeof stages[0] };
static struct hfn entries[COUNT];
static double epoch;
static double now(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return t.tv_sec+t.tv_nsec/1e9;}
static void measure(struct hfn *fn,uint32_t *args,struct hres *r)
{
 struct stage *s=(struct stage *)fn->ctx;double before=now();
 r->rax=gcallv(s->original,s->nargs,args,NULL);
 double end=now();s->total+=end-before;s->count++;
 if(!epoch)epoch=end;
 if(end-epoch<5)return;
 for(unsigned i=0;i<COUNT;i++){
  struct stage *p=&stages[i];
  fprintf(stderr,"[client-profile] %s: %u calls %.2f ms inclusive %.3f ms/call\n",p->name,p->count,p->total*1000,p->count?p->total*1000/p->count:0);
  p->count=0;p->total=0;
 }
 epoch=end;
}
static int apply(struct image *img)
{
 if(!getenv("MAC32_PROFILE_CLIENT"))return PATCH_OFF;
 g32 addresses[COUNT];unsigned lengths[COUNT];
 for(unsigned i=0;i<COUNT;i++) {
  addresses[i]=macho_local_sym(img,stages[i].name);
  uint8_t expected[12]={0x55,0x89,0xe5,0x53,0x57,0x56,0x83,0xec};
  lengths[i]=stages[i].stack>127?12:9;
  if(lengths[i]==12){expected[6]=0x81;memcpy(expected+8,&stages[i].stack,4);}else expected[8]=stages[i].stack;
  if(!addresses[i]||memcmp(G2H(addresses[i]),expected,lengths[i]))return 0;
 }
 for(unsigned i=0;i<COUNT;i++) {
  unsigned n=lengths[i];g32 at=addresses[i],copy=low_pages(4096,PROT_READ|PROT_WRITE|PROT_EXEC);
  uint8_t *p=G2H(copy);memcpy(p,G2H(at),n);p[n]=0xe9;
  int32_t rel=(int32_t)((at+n)-(copy+n+5));memcpy(p+n+1,&rel,4);
  stages[i].original=copy;entries[i]=(struct hfn){.name=stages[i].name,.kind='C',.fn=(void *)measure,.ctx=&stages[i]};
  if(!patch_jump(img,stages[i].name,&entries[i]))return 0;
 }
 return 1;
}
const struct guest_patch patch_goldsrc_client_profile={
 .library="client.dylib",.sha256="f52ffe4e1058f08f3cc21e73a16ed3b9f3afb1fada4df05c260adb6e4242836b",
 .game="Counter-Strike 1.6",.what="client model timings (MAC32_PROFILE_CLIENT)",.apply=apply,
};
