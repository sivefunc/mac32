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
		if (memcmp(height, original, sizeof original)) return 0;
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
