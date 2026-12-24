// Remembers the hit boxes of models for as long as a frame takes.
//
// A trace asks R_StudioHull for the hit boxes of every model near the shot, wherever it
// goes, and that works out the model's skeleton. The engine keeps the last ones, but only
// 128 boxes in 16 models: with seven monsters around it throws them away before they are
// asked for again. A shotgun has up to 20 pellets, each a trace of its own.
//
// What is remembered counts only in the same frame and for the very same arguments, more
// of them than the engine compares, so a trace gets what R_StudioHull has just returned.
#include "../src/patches.h"
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

// hull_t *R_StudioHull(model, frame, sequence, angles, origin, size, controller, blending, count, edict, without_shield)
enum { MODEL, FRAME, SEQUENCE, ANGLES, ORIGIN, SIZE, CONTROLLER, BLENDING, COUNT, EDICT, SHIELD, ARGS };
enum { MOST = 512, BOXES = 128, HULL = 0x28, PLANES = 6 * 0x14 };
struct key { uint32_t model, frame, sequence, edict, shield, vectors[9], controller; uint16_t blending, spare; };
struct entry { struct key key; int count; uint8_t *data; };
static struct entry entries[MOST];
static unsigned used, next;
static uint32_t at_frame;
static g32 original, frame_count, hulls, planes, groups, keeps;

static void hull_for(uint32_t *a, struct hres *r)
{
	const float keeping = *(float *)G2H(keeps);
	const uint32_t frame = *(uint32_t *)G2H(frame_count);
	const int mine = on_main_thread() && keeping != 0;
	struct key key = { a[MODEL], a[FRAME], a[SEQUENCE], a[EDICT], a[SHIELD], .spare = 0 };
	if (mine) {
		memcpy(key.vectors, G2H(a[ANGLES]), 12), memcpy(key.vectors + 3, G2H(a[ORIGIN]), 12), memcpy(key.vectors + 6, G2H(a[SIZE]), 12);
		memcpy(&key.controller, G2H(a[CONTROLLER]), 4), memcpy(&key.blending, G2H(a[BLENDING]), 2);
		if (frame != at_frame) at_frame = frame, used = next = 0;
		// Traces meet the same models in the same order, so the next one is mostly the one after the last
		for (unsigned i = 0; i < used; i++, next++) {
			if (next >= used) next = 0;
			const struct entry *e = &entries[next];
			if (memcmp(&e->key, &key, sizeof key)) continue;
			const size_t n = (size_t)e->count;
			memcpy(G2H(hulls), e->data, n * HULL);
			memcpy(G2H(planes), e->data + n * HULL, n * PLANES);
			memcpy(G2H(groups), e->data + n * (HULL + PLANES), n * 4);
			*(int *)G2H(a[COUNT]) = e->count;
			next++;
			r->rax = hulls;
			return;
		}
	}
	const g32 result = (g32)gcallv(original, ARGS, a, NULL);
	r->rax = result;
	const int count = *(int *)G2H(a[COUNT]);
	if (!mine || result != hulls || count < 0 || count > BOXES || used == MOST) return;
	struct entry *e = &entries[used];
	if (!e->data && !(e->data = malloc(BOXES * (HULL + PLANES + 4)))) return;
	const size_t n = (size_t)count;
	e->key = key, e->count = count;
	memcpy(e->data, G2H(hulls), n * HULL);
	memcpy(e->data + n * HULL, G2H(planes), n * PLANES);
	memcpy(e->data + n * (HULL + PLANES), G2H(groups), n * 4);
	next = ++used;
}

// Rosetta translates code when it first runs, and there is a lot of it here: the first shot
// of a game took 5 to 8 ms for that. So a few models are asked for when a level is loaded.
// Models can come from a server, so one that breaks the engine's limits is left alone.
struct file { const uint8_t *at; uint32_t length; };
static int32_t number(const uint8_t *at) { int32_t v; memcpy(&v, at, 4); return v; }
static struct file file_of(const uint8_t *header)
{
	enum { LENGTH = 0x48, HEADER = 0xf4, TEXTURES_AT = 0xb8, PIXELS_AT = 0xbc };
	uint32_t length = (uint32_t)number(header + LENGTH);
	const uint32_t pixels = (uint32_t)number(header + PIXELS_AT);
	if (number(header + TEXTURES_AT) && pixels < length) length = pixels;	// the engine does not keep the pixels
	return (struct file){ header, length >= HEADER && length <= 1 << 28 ? length : 0 };
}
static const uint8_t *table(struct file f, unsigned count_at, uint32_t size, uint32_t most, int32_t *count)
{
	enum { HEADER = 0xf4 };
	const uint32_t n = (uint32_t)number(f.at + count_at), at = (uint32_t)number(f.at + count_at + 4);
	*count = (int32_t)n;
	return f.length && n <= most && at >= HEADER && at <= f.length && (uint64_t)n * size <= f.length - at ? f.at + at : NULL;
}
// Are the runs of a bone's animation inside the file, up to the last frame?
// A run is two bytes, how many values follow and how many frames they last, and the values.
static int runs_inside(struct file f, int64_t at, int frames)
{
	for (int left = frames; left > 0;) {
		if (at < 0 || at + 2 > f.length) return 0;
		const int values = f.at[at], lasts = f.at[at + 1];
		if (!values || lasts < values) return 0;
		at += 2 + 2 * values, left -= lasts;
	}
	return at + 4 <= f.length;	// the next run's first value is looked at too
}
static int animation_inside(struct file f, int64_t at, int count, int frames)
{
	if (at < 0 || at + (int64_t)count * 12 > f.length) return 0;
	for (int i = 0; i < count; i++) for (int k = 0; k < 6; k++) {
		uint16_t offset;
		memcpy(&offset, f.at + at + i * 12 + k * 2, 2);
		if (offset && !runs_inside(f, at + i * 12 + offset, frames)) return 0;
	}
	return 1;
}
void goldsrc_hulls_ready(g32 model, g32 header)
{
	enum { BONES = 0x8c, CONTROLLERS = 0x94, HIT_BOXES = 0x9c, SEQUENCES = 0xa4, FILES = 0xac, MODELS = 6, POSES = 8,
		BONE_SIZE = 0x70, CONTROLLER_SIZE = 0x18, HIT_BOX_SIZE = 0x20, SEQUENCE_SIZE = 0xb0, FILE_SIZE = 0x68,
		BONE_PARENT = 0x20, BONE_CONTROLLERS = 0x28, CONTROLLER_INDEX = 0x14, FRAMES = 0x38, MOTION_BONE = 0x48, BLENDS = 0x78, ANIMATION = 0x7c, SEQUENCE_FILE = 0x9c, FILE_DATA = 0x64 };
	static int done;
	int32_t bones, controllers, boxes, count, files;
	const struct file f = file_of(G2H(header));
	const uint8_t *bone = table(f, BONES, BONE_SIZE, 128, &bones), *controller = table(f, CONTROLLERS, CONTROLLER_SIZE, 8, &controllers),
		*box = table(f, HIT_BOXES, HIT_BOX_SIZE, BOXES, &boxes), *sequences = table(f, SEQUENCES, SEQUENCE_SIZE, 2048, &count), *file = table(f, FILES, FILE_SIZE, 32, &files);
	if (!bone || !controller || !box || !sequences || !file) return;
	if (!original || done == MODELS || bones < 10 || boxes < 5 || !count || !files) return;
	for (int32_t i = 0; i < bones; i++, bone += BONE_SIZE) {
		if (number(bone + BONE_PARENT) < -1 || number(bone + BONE_PARENT) >= i) return;
		for (int k = 0; k < 6; k++) if (number(bone + BONE_CONTROLLERS + 4 * k) < -1 || number(bone + BONE_CONTROLLERS + 4 * k) >= controllers) return;
	}
	for (int32_t i = 0; i < controllers; i++, controller += CONTROLLER_SIZE) {
		if (number(controller) < -1 || number(controller) >= bones) return;
		if (number(controller + CONTROLLER_INDEX) < 0 || number(controller + CONTROLLER_INDEX) > 4) return;	// 4 is the mouth
	}
	for (int32_t i = 0; i < boxes; i++, box += HIT_BOX_SIZE) if (number(box) < 0 || number(box) >= bones) return;
	const int64_t data = number(file + FILE_DATA);
	done++;
	float *keeping = G2H(keeps), was = *keeping;
	const g32 room = gcalloc(1, 48);
	float *in = G2H(room);
	*keeping = 0;		// the engine is not to remember any of it
	for (uint32_t i = 0; i < POSES; i++) {
		const uint32_t sequence = i * 7 % (uint32_t)count;
		const uint8_t *s = sequences + sequence * SEQUENCE_SIZE;
		if (number(s + SEQUENCE_FILE)) continue;	// in a file of its own
		const int32_t frames = number(s + FRAMES), blends = number(s + BLENDS);
		if (frames < 1 || number(s + MOTION_BONE) < 0 || number(s + MOTION_BONE) >= bones || blends < 1 || blends > 16) continue;
		if (!animation_inside(f, data + number(s + ANIMATION), blends * bones, frames)) continue;
		for (int k = 0; k < 3; k++) in[k] = (float)(i * 23 % 90), in[3 + k] = (float)(i * 100), in[6 + k] = i & 1 ? 16 : 0;
		memset(in + 9, (int)(i * 31), 8);
		const float frame = (float)i * 30.5f;
		uint32_t a[ARGS] = { [MODEL] = model, [SEQUENCE] = sequence, [ANGLES] = room, [ORIGIN] = room + 12, [SIZE] = room + 24,
			[CONTROLLER] = room + 36, [BLENDING] = room + 40, [COUNT] = room + 44 };
		memcpy(&a[FRAME], &frame, 4);
		gcallv(original, ARGS, a, NULL);
	}
	*keeping = was;
	gfree(room);
}

static int apply_hulls(struct image *img)
{
	static const uint8_t begins[] = { 0x55, 0x89, 0xe5, 0x53, 0x57, 0x56, 0x83, 0xec, 0x4c };	// push ebp; mov ebp,esp; push ebx, edi, esi; sub esp,76
	static struct hfn native = R("mac32_goldsrc_studio_hull", hull_for);
	const g32 fn = macho_local_sym(img, "_R_StudioHull");
	hulls = macho_local_sym(img, "_studio_hull"), planes = macho_local_sym(img, "_studio_planes"), groups = macho_local_sym(img, "_studio_hull_hitgroup");
	frame_count = macho_local_sym(img, "_host_framecount"), keeps = macho_local_sym(img, "_r_cachestudio");
	if (!fn || !hulls || !planes || !groups || !frame_count || !keeps) return 0;
	keeps += 12;		// cvar_t's value
	const uint8_t *p = G2H(fn);
	uint32_t rel;
	if (*p == 0xe9) {	// goldsrc_x87_exact.c has made a copy
		memcpy(&rel, p + 1, 4);
		original = fn + 5 + rel;
	} else {
		if (memcmp(p, begins, sizeof begins)) return 0;
		original = low_pages(4096, PROT_READ | PROT_WRITE | PROT_EXEC);
		uint8_t *q = G2H(original);
		memcpy(q, begins, sizeof begins);
		rel = fn + sizeof begins - (original + sizeof begins + 5);
		q[sizeof begins] = 0xe9;
		memcpy(q + sizeof begins + 1, &rel, 4);
	}
	return patch_jump(img, "_R_StudioHull", &native);
}

const struct guest_patch patch_goldsrc_hulls = {
	.library = "hw.dylib",
	.sha256 = "df2a9e439cd6bbd0110741336e96b97824c777e092e6c4cb8e6fce75c41fbd6a", .tested_games = CS16 | HALF_LIFE,
	.game = "GoldSrc",
	.what = "hit boxes of models are worked out once a frame",
	.apply = apply_hulls,
};
