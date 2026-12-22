// GoldSrc's unversioned SteamFriends caller predates the shipped Steam API:
// the scoreboard avatar code calls SteamFriends()->vtable[28], which in the
// SteamFriends017 layout is ActivateGameOverlay. Both call sites that fetch a
// player's avatar image are rewritten to call GetSmallFriendAvatar (slot 34)
// through a thunk instead.
//
// The scoreboard stores the handle before it loads the image and rebuilds the
// image only when the handle changes, so a handle whose image cannot be read
// yet would stay blank. The thunk reports such a handle as 0 (no avatar), and
// a later scoreboard update tries again. src/steam.c asks Steam on another thread, so a
// player's first answer is always "not yet"; the scoreboard then updates once more as
// soon as there is something new to show, not a second later.
#include "../src/patches.h"
#include <string.h>
#include <time.h>
static g32 steam_utils;	// the client's import stub for SteamUtils()
// src/steam.c: these calls may answer "not yet" and ask Steam on another thread
extern int steam_later;
extern g32 steam_later_return;
extern void (*steam_answers_came)(void);
static g32 next_update;	// when an open scoreboard updates next; it does so once a second
static void answers_came(void) { *(float *)G2H(next_update) = 0; }

static int image_ready(g32 handle)
{
 static g32 size;	// guest memory for width and height
 g32 utils = (g32)gcall(steam_utils, 0);
 if (!utils) return 0;
 if (!size && !(size = gcalloc(2, 4))) return 0;
 uint32_t *wh = G2H(size);
 wh[0] = wh[1] = 0;
 g32 get_image_size = ((g32 *)G2H(*(g32 *)G2H(utils)))[5];
 return (uint8_t)gcall(get_image_size, 4, utils, handle, size, size + 4) && wh[0] && wh[1];
}

// Steam user information is requested at most three times per player: at once,
// then 10 and 60 seconds later if Steam still has no answer.
static struct avatar_request { uint64_t id, first; unsigned tries; } requested[256];

static struct avatar_request *avatar_request_due(uint64_t id, uint64_t now)
{
 static const uint64_t delay[] = {0, 10000000000ull, 60000000000ull};
 static unsigned next;
 struct avatar_request *q = NULL;
 for (unsigned i = 0; i < 256 && !q; ++i)
  if (requested[i].id == id) q = &requested[i];
 if (!q) {
  q = &requested[next];
  next = (next + 1) % 256;
  *q = (struct avatar_request){ .id = id, .first = now };
 }
 if (q->tries >= sizeof delay / sizeof delay[0] || now - q->first < delay[q->tries]) return NULL;
 q->tries++;
 return q;
}

static void avatar(uint32_t *args, struct hres *r)
{
 g32 *vt = G2H(*(g32 *)G2H(A(0)));
 uint64_t id = (uint64_t)A(1) | ((uint64_t)A(2) << 32);
 static int told;	// which ISteamUtils to ask for the pictures
 steam_later = 1;
 if (!told) told = 1, image_ready(0);
 int32_t handle = (int32_t)gcall(vt[34], 3, A(0), A(1), A(2));
 RET(handle > 0 && image_ready((g32)handle) ? handle : 0);
 steam_later = 0;
 // only public individual accounts have a profile to ask for
 if (handle || !(id & 0xffffffffu) || id >> 32 != 0x01100001) return;
 struct avatar_request *q = avatar_request_due(id, clock_gettime_nsec_np(CLOCK_UPTIME_RAW));
 // false: Steam already has this player's data, so asking again is pointless
 if (!q) return;
 steam_later = 1;
 if (!(uint8_t)gcall(vt[37], 4, A(0), A(1), A(2), 0)) q->tries = ~0u;
 steam_later = 0;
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
 const uint8_t *call = G2H(scoreboard + 0x39);	// call _SteamUtils
 if (*call != 0xe8) return 0;
 int32_t rel;
 memcpy(&rel, call + 1, sizeof rel);
 steam_utils = scoreboard + 0x3e + (g32)rel;
 int ok = patch_avatar_call(scoreboard, 0x98);
 ok &= patch_avatar_call(avatar_image, 0x61);
 // UpdateFriendStatus asks again at every scoreboard update, so its first answer may be late
 g32 friend = macho_local_sym(img, "__ZN12CAvatarImage18UpdateFriendStatusEv");
 if (friend && !memcmp(G2H(friend + 0xcf), "\xff\xd1", 2)) steam_later_return = friend + 0xd1;
 g32 tick = macho_local_sym(img, "__ZN20TeamFortressViewport6OnTickEv"), viewport = macho_local_sym(img, "__ZL35__g_CounterStrikeViewport_singleton");
 static const uint8_t compare[] = {0xd9, 0x86, 0x14, 0x07, 0, 0};	// flds 0x714(%esi)
 if (tick && viewport && !memcmp(G2H(tick + 0xdb), compare, sizeof compare)) next_update = viewport + 0x714, steam_answers_came = answers_came;
 return ok;
}
const struct guest_patch patch_goldsrc_client = {
 .library="client.dylib",
 .sha256="f52ffe4e1058f08f3cc21e73a16ed3b9f3afb1fada4df05c260adb6e4242836b",
 .game="Counter-Strike 1.6", .what="maps the legacy scoreboard avatar calls to SteamFriends017", .apply=apply,
};
