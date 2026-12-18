// GoldSrc's unversioned SteamFriends caller predates the shipped Steam API.
#include "../src/patches.h"
#include <string.h>
static void avatar(uint32_t *args, struct hres *r)
{
 g32 vt = *(g32 *)G2H(A(0));
 g32 fn = ((g32 *)G2H(vt))[34];
 r->rax = gcall(fn, 3, A(0), A(1), A(2));
}
static struct hfn avatar_call = R("mac32_goldsrc_avatar", avatar);
static int apply(struct image *img)
{
 g32 fn = macho_local_sym(img, "__ZN25CCSClientScoreBoardDialog18UpdatePlayerAvatarEiP9KeyValues");
 if (!fn) return 0;
 uint8_t *p = G2H(fn + 0x98);
 static const uint8_t old[] = {0x8b, 0x08, 0x8b, 0x49, 0x70};
 if (memcmp(p, old, sizeof old)) return 0;
 g32 stub = hfn_stub(&avatar_call);
 p[0] = 0xb9; // mov ecx, avatar thunk; the existing indirect call uses ecx
 memcpy(p + 1, &stub, sizeof stub);
 return 1;
}
const struct guest_patch patch_goldsrc_client = {
 .library="client.dylib",
 .sha256="f52ffe4e1058f08f3cc21e73a16ed3b9f3afb1fada4df05c260adb6e4242836b",
 .game="Counter-Strike 1.6", .what="maps the legacy scoreboard avatar call to SteamFriends017", .apply=apply,
};
