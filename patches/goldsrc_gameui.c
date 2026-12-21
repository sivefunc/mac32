// This GoldSrc build ships layouts using "fit", but its parser accepts "scaled".
#include "../src/patches.h"
#include <string.h>
#include <strings.h>

static int layout_scale(const char *token, const char *expected)
{
	if (!strcasecmp(expected, "scaled") && !strcasecmp(token, "fit")) return 0;
	return strcasecmp(token, expected);
}

static struct hfn scale = G("mac32_goldsrc_layout_scale", layout_scale, "i:pp");

int goldsrc_patch_background_scale(g32 at, const uint8_t call[5])
{
	uint8_t *p = G2H(at);
	if (memcmp(p, call, 5)) return 0;
	int32_t rel = (int32_t)(hfn_stub(&scale) - (at + 5));
	memcpy(p + 1, &rel, sizeof rel);
	return 1;
}

// The Multiplayer page has its own OK, Cancel and Apply, which only the shorter
// dialog kept out of sight. The dialog has the same three buttons.
static g32 multiplayer_page, find_child, set_visible, button_names;
static const char *const buttons[] = {"ok", "OK", "Cancel", "Apply"};
static void multiplayer(uint32_t *args, struct hres *r)
{
	r->rax = gcall(multiplayer_page, 2, args[0], args[1]);
	for (unsigned i = 0; i < sizeof buttons / sizeof *buttons; i++) {
		g32 button = (g32)gcall(find_child, 3, args[0], button_names + 8 * i, 0);
		if (button) gcall(set_visible, 2, button, 0);
	}
}
static struct hfn multiplayer_entry = R("mac32_goldsrc_multiplayer_page", multiplayer);

static int apply(struct image *img)
{
	g32 fn = macho_local_sym(img, "__ZN10CBasePanel19ApplySchemeSettingsEPN5vgui27ISchemeE");
	if (!fn) return 0;
	static const uint8_t call[] = {0xe8, 0x0a, 0x7d, 0x09, 0x00};
	if (!goldsrc_patch_background_scale(fn + 0x43f, call)) return 0;
	g32 dialog = macho_local_sym(img, "__ZN14COptionsDialogC2EPN5vgui25PanelE");
	if (dialog) {
		// movl $406, 0x10(%esp): the height. Some pages have controls below it.
		uint8_t *height = G2H(dialog + 0x36);
		static const uint8_t original[] = {0xc7, 0x44, 0x24, 0x10, 0x96, 0x01, 0x00, 0x00};
		const uint32_t taller = 470;
		const char *constructor = "__ZN22COptionsSubMultiplayerC1EPN5vgui25PanelE";
		g32 page = macho_local_sym(img, constructor);
		multiplayer_page = macho_local_sym(img, "__ZN22COptionsSubMultiplayerC2EPN5vgui25PanelE");
		find_child = macho_local_sym(img, "__ZN5vgui25Panel15FindChildByNameEPKcb");
		set_visible = macho_local_sym(img, "__ZN5vgui25Panel10SetVisibleEb");
		if (memcmp(height, original, sizeof original) || !page || !multiplayer_page || !find_child || !set_visible) return 0;
		button_names = gcalloc(sizeof buttons / sizeof *buttons, 8);
		for (unsigned i = 0; i < sizeof buttons / sizeof *buttons; i++) strcpy(G2H(button_names + 8 * i), buttons[i]);
		if (!patch_jump(img, constructor, &multiplayer_entry)) return 0;
		memcpy(height + 4, &taller, sizeof taller);
	}
	return 1;
}

const struct guest_patch patch_goldsrc_gameui = {
	.library = "gameui.dylib",
	.sha256 = "c0366f1be3ee65834d3dca0c6afbe42a5308da6248fa75dd008665d844ca9109",
	.game = "GoldSrc (Counter-Strike 1.6)",
	.what = "accepts fit and scaled background tiles, scaling their edges together",
	.apply = apply,
};
