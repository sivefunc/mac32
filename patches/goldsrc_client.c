// GoldSrc's unversioned SteamFriends caller predates the shipped Steam API:
// the scoreboard avatar code calls SteamFriends()->vtable[28], which in the
// SteamFriends017 layout is ActivateGameOverlay. Both call sites that fetch a
// player's avatar image are rewritten to call GetSmallFriendAvatar (slot 34)
// through a thunk instead.
#include "../src/patches.h"
#include <string.h>
static void avatar(uint32_t *args, struct hres *r)
{
 g32 vt = *(g32 *)G2H(A(0));
 g32 fn = ((g32 *)G2H(vt))[34];
 uint64_t id = (uint64_t)A(1) | ((uint64_t)A(2) << 32);
 r->rax = gcall(fn, 3, A(0), A(1), A(2));
 if ((int32_t)r->rax == 0 && (id & 0xffffffffu) &&
     ((id >> 52) & 15) == 1 && ((id >> 32) & 0xfffff) == 1 &&
     (id >> 56) == 1) {
  static struct { g32 friends; uint64_t id; } requested[256];
  static unsigned next;
  unsigned i;
  for (i = 0; i < 256; ++i)
   if (requested[i].friends == A(0) && requested[i].id == id) break;
  if (i == 256) {
   requested[next].friends = A(0);
   requested[next].id = id;
   next = (next + 1) % 256;
   g32 request = ((g32 *)G2H(vt))[37];
   gcall(request, 4, A(0), A(1), A(2), 0);
  }
 }
}
static struct hfn avatar_call = R("mac32_goldsrc_avatar", avatar);
// Replaces "mov ecx,[eax]; mov ecx,[ecx+0x70]" with "mov ecx,thunk"; the
// function's existing "call *ecx" then reaches the thunk.
static int patch_avatar_call(g32 fn, unsigned at)
{
 uint8_t *p = G2H(fn + at);
 static const uint8_t old[] = {0x8b, 0x08, 0x8b, 0x49, 0x70};
 if (memcmp(p, old, sizeof old)) return 0;
 g32 stub = hfn_stub(&avatar_call);
 p[0] = 0xb9;
 memcpy(p + 1, &stub, sizeof stub);
 return 1;
}
static int apply(struct image *img)
{
 g32 scoreboard = macho_local_sym(img, "__ZN25CCSClientScoreBoardDialog18UpdatePlayerAvatarEiP9KeyValues");
 g32 avatar_image = macho_local_sym(img, "__ZN12CAvatarImage16SetAvatarSteamIDE8CSteamID");
 if (!scoreboard || !avatar_image) return 0;
 int ok = patch_avatar_call(scoreboard, 0x98);
 ok &= patch_avatar_call(avatar_image, 0x61);
 return ok;
}
const struct guest_patch patch_goldsrc_client = {
 .library="client.dylib",
 .sha256="f52ffe4e1058f08f3cc21e73a16ed3b9f3afb1fada4df05c260adb6e4242836b",
 .game="Counter-Strike 1.6", .what="maps the legacy scoreboard avatar calls to SteamFriends017", .apply=apply,
};