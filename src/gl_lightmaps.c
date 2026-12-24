// Changes light maps ahead of the walls instead of between them.
//
// When light changes, with every muzzle flash, explosion and flickering lamp, the
// engine sends a wall's piece of a light map right before it draws the wall: up to 60
// times a frame. Each time the GPU has to end what it draws and start over, and such a
// frame took twice as long as others.
// So the queue (gl_batch.c) takes these changes too. When it is drawn, a change goes
// ahead of everything in the queue if no wall drawn before it uses one of the texels
// that are different afterwards, and no change that stays covers them. All others
// happen where the engine put them, and send no more than the rectangle that differs.
//
// To know which texels are different, the rows of a light map are kept as they were
// last sent. A row not sent yet, or changed in another way since, counts as different.
// They are kept a second time without the changes that stay: that is what goes ahead.
#include "gl_lightmaps.h"
#include "thunks.h"
#include <math.h>
#include <string.h>
#include <sys/mman.h>

enum { SIDE = 128, ROW = SIDE * 4, NAMES = 8192, PAGES = 256, USES = 16384, STRIPS = 4 << 20 };
struct page {
	GLenum format;
	uint8_t known[SIDE], texels[SIDE][ROW];
	uint8_t sure[SIDE], first[SIDE][ROW];	// the same without the changes that stay
	uint8_t apart[SIDE];			// rows of first that are not as in texels
	// for the queue at hand
	unsigned turn;
	int uses, held;				// first rectangle the walls use, first one a change that stays covers
	int all_used, stays, waiting;		// whether all changes stay; whether some go ahead
	uint8_t left[SIDE], right[SIDE];	// what goes ahead of row i: [left, right)
};
static struct page *pages[NAMES];
static uint8_t sized[NAMES];			// 128 by 128
static unsigned npages, turn, used_whole[NAMES];	// the last queue in which something may use all of it
static struct { uint8_t s0, s1, t0, t1; int next; } uses[USES];	// ends included
static int nuses, everything_stays;

static uint8_t *strips;				// STRIPS bytes, behind them room for each page
static uint32_t used;
static struct job { GLuint texture; GLenum format; int x, y, w, h; uint32_t at; } jobs[PAGES * SIDE / 2];
static unsigned njobs;
static uint32_t ahead;
static GLuint waiting[PAGES];
static unsigned nwaiting;

int lightmaps_take(const uint32_t *args, struct strip *strip)
{
	const uint32_t row = A(3), rows = A(5), format = A(6);
	if (A(0) != GL_TEXTURE_2D || A(1) || A(2) || A(4) != SIDE || !A(8) || A(7) != GL_UNSIGNED_BYTE) return 0;
	if ((format != GL_RGBA && format != GL_BGRA) || !rows || row >= SIDE || rows > SIDE - row) return 0;
	if (!strips) {
		strips = mmap(NULL, STRIPS + PAGES * SIDE * ROW, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
		if (strips == MAP_FAILED) { strips = NULL; return 0; }
	}
	if (used + rows * ROW > STRIPS) return 0;
	memcpy(strips + used, G2H(A(8)), rows * ROW);
	*strip = (struct strip) { .row = (uint8_t)row, .rows = (uint8_t)rows, .width = SIDE, .format = format, .pixels = used };
	used += rows * ROW;
	return 1;
}

void lightmaps_send(const struct strip *strip)
{
	gl_upload_buffer(strips + strip->pixels, (uint32_t)strip->rows * strip->width * 4);
	glTexSubImage2D(GL_TEXTURE_2D, 0, strip->left, strip->row, strip->width, strip->rows, strip->format, GL_UNSIGNED_BYTE, NULL);
	gl_upload_buffer(NULL, 0);
}

static struct page *page_of(GLuint texture)
{
	struct page *p = texture < NAMES ? pages[texture] : NULL;
	if (p && p->turn != turn) {
		p->turn = turn;
		p->uses = p->held = -1, p->all_used = p->stays = p->waiting = 0;
		for (int y = 0; y < SIDE; y++) if (p->apart[y]) memcpy(p->first[y], p->texels[y], ROW), p->apart[y] = 0;
		memcpy(p->sure, p->known, sizeof p->sure);
		memset(p->left, SIDE, sizeof p->left), memset(p->right, 0, sizeof p->right);
	}
	return p;
}

// Follows a texture from here on, if it can be a light map
static struct page *follow(GLuint texture)
{
	if (texture < NAMES && !pages[texture] && sized[texture] && npages < PAGES) {
		pages[texture] = calloc(1, sizeof **pages);
		if (!pages[texture]) return NULL;
		npages++;
		page_of(texture)->all_used = used_whole[texture] == turn;
	}
	return page_of(texture);
}

void lightmaps_begin(void)
{
	turn++;
	nuses = everything_stays = 0;
	njobs = nwaiting = 0, ahead = 0;
}

void lightmaps_all_used(GLuint texture)
{
	struct page *p = page_of(texture);
	if (texture < NAMES) used_whole[texture] = turn;
	if (p) p->all_used = 1;
}

// The texels a coordinate from lo to hi can touch, as up to two ranges with their ends:
// linear filtering takes the two around it, and past the edge it goes on at the other
// side. Light maps lie next to each other, and a wall ends in the middle of its outer
// texels. So the middle has to count as such in spite of rounding: 1/512 beside it the
// next texel has a weight that eight bits cannot show.
static int touched(float lo, float hi, uint8_t range[2][2])
{
	if (!(lo >= 0 && hi <= 1)) return 0;
	const int a = (int)floorf(lo * SIDE - .5f + 1.f / 512), b = (int)ceilf(hi * SIDE - .5f - 1.f / 512);
	if (b - a >= SIDE - 1) { range[0][0] = 0, range[0][1] = SIDE - 1; return 1; }
	const int first = a & (SIDE - 1), last = b & (SIDE - 1);
	range[0][0] = (uint8_t)first, range[0][1] = (uint8_t)(first <= last ? last : SIDE - 1);
	if (first <= last) return 1;
	range[1][0] = 0, range[1][1] = (uint8_t)last;
	return 2;
}

void lightmaps_used(GLuint texture, float s0, float t0, float s1, float t1)
{
	struct page *p = follow(texture);	// from the first wall, so that no use of it is missed
	if (!p || p->all_used) return;
	uint8_t s[2][2], t[2][2];
	const int ns = touched(s0, s1, s), nt = touched(t0, t1, t);
	if (!ns || !nt || nuses + 4 > USES) { p->all_used = 1; return; }
	for (int i = 0; i < ns; i++)
		for (int k = 0; k < nt; k++) {
			uses[nuses].s0 = s[i][0], uses[nuses].s1 = s[i][1];
			uses[nuses].t0 = t[k][0], uses[nuses].t1 = t[k][1];
			uses[nuses].next = p->uses, p->uses = nuses++;
		}
}

// Whether a change of the texels [left, right) of each row meets one of the rectangles
static int meets(int list, const struct strip *strip, const uint8_t *left, const uint8_t *right)
{
	for (; list >= 0; list = uses[list].next)
		for (int y = uses[list].t0 > strip->row ? uses[list].t0 : strip->row; y <= uses[list].t1 && y < strip->row + strip->rows; y++) {
			const int i = y - strip->row;
			if (left[i] < right[i] && left[i] <= uses[list].s1 && right[i] > uses[list].s0) return 1;
		}
	return 0;
}

// Leaves the rectangle that differs of a change that stays, and nothing else of it
static void cut(struct page *p, struct strip *strip, const uint8_t *left, const uint8_t *right)
{
	int top = strip->rows, bottom = 0, from = SIDE, to = 0;
	for (int i = 0; i < strip->rows; i++) {
		if (left[i] >= right[i]) continue;
		if (i < top) top = i;
		bottom = i + 1;
		if (left[i] < from) from = left[i];
		if (right[i] > to) to = right[i];
	}
	uint8_t *pixels = strips + strip->pixels;
	for (int i = top; i < bottom; i++) memmove(pixels + (i - top) * (to - from) * 4, pixels + i * ROW + from * 4, (size_t)(to - from) * 4);
	strip->row = (uint8_t)(strip->row + top), strip->rows = (uint8_t)(bottom - top);
	strip->left = (uint8_t)from, strip->width = (uint8_t)(to - from);
	if (nuses == USES) { p->stays = 1; return; }
	uses[nuses].s0 = strip->left, uses[nuses].s1 = (uint8_t)(to - 1);
	uses[nuses].t0 = strip->row, uses[nuses].t1 = (uint8_t)(strip->row + strip->rows - 1);
	uses[nuses].next = p->held, p->held = nuses++;
}

// Copies what goes ahead of a page
static void collect(GLuint texture, struct page *p)
{
	int top = SIDE, bottom = 0, left = SIDE, right = 0;
	for (int y = 0; y < SIDE; y++) {
		if (p->left[y] >= p->right[y]) continue;
		if (y < top) top = y;
		bottom = y + 1;
		if (p->left[y] < left) left = p->left[y];
		if (p->right[y] > right) right = p->right[y];
	}
	p->waiting = 0;
	if (top >= bottom) return;
	// A row in between may not have been sent yet; then there is nothing to copy from
	for (int y = top, from = top; y <= bottom; y++) {
		if (y < bottom && p->sure[y]) continue;
		if (y > from) {
			struct job *j = &jobs[njobs++];
			*j = (struct job) { texture, p->format, left, from, right - left, y - from, ahead };
			for (int row = from; row < y; row++, ahead += (uint32_t)(right - left) * 4)
				memcpy(strips + STRIPS + ahead, p->first[row] + left * 4, (size_t)(right - left) * 4);
		}
		from = y + 1;
	}
}

int lightmaps_change(GLuint texture, struct strip *strip)
{
	struct page *p = follow(texture);
	if (!p || !sized[texture]) return 0;
	const uint8_t *from = strips + strip->pixels;
	uint8_t left[SIDE], right[SIDE];
	int differ = 0;
	if (p->format != strip->format) {
		if (p->waiting || p->held >= 0) p->stays = 1;	// those are in the other order of colors
		if (p->waiting) collect(texture, p);
		p->format = strip->format;
		memset(p->known, 0, sizeof p->known), memset(p->sure, 0, sizeof p->sure);
		memset(p->left, SIDE, sizeof p->left), memset(p->right, 0, sizeof p->right);
	}
	for (int i = 0; i < strip->rows; i++) {
		const int y = strip->row + i;
		const uint32_t *new = (const uint32_t *)(from + i * ROW), *old = (const uint32_t *)p->texels[y];
		int l = 0, r = SIDE;
		if (p->known[y]) {
			if (!memcmp(new, old, ROW)) l = r;
			while (l < r && new[l] == old[l]) l++;
			while (r > l && new[r - 1] == old[r - 1]) r--;
		}
		left[i] = (uint8_t)l, right[i] = (uint8_t)r;
		differ |= l < r;
	}
	if (!differ) return 1;		// sends what is there already
	const int stays = p->stays || p->all_used || everything_stays || meets(p->uses, strip, left, right) || meets(p->held, strip, left, right);
	for (int i = 0; i < strip->rows; i++) {
		const int y = strip->row + i, l = left[i], r = right[i];
		if (l >= r) continue;
		memcpy(p->texels[y] + l * 4, from + i * ROW + l * 4, (size_t)(r - l) * 4), p->known[y] = 1;
		if (stays) { p->apart[y] = 1; continue; }
		// A row not known until now is all in [l, r)
		memcpy(p->first[y] + l * 4, from + i * ROW + l * 4, (size_t)(r - l) * 4), p->sure[y] = 1;
		if (l < p->left[y]) p->left[y] = (uint8_t)l;
		if (r > p->right[y]) p->right[y] = (uint8_t)r;
	}
	if (stays) cut(p, strip, left, right);
	else if (!p->waiting) p->waiting = 1, waiting[nwaiting++] = texture;
	return !stays;
}

void lightmaps_unknown_change(void)
{
	// It may be any page. What waits comes before it, and nothing after it may
	everything_stays = 1;
	lightmaps_forget(0);
}

int lightmaps_end(void)
{
	for (unsigned i = 0; i < nwaiting; i++) if (pages[waiting[i]]->waiting) collect(waiting[i], pages[waiting[i]]);
	return njobs != 0;
}

void lightmaps_send_ahead(void)
{
	gl_upload_buffer(strips + STRIPS, ahead);
	for (const struct job *j = jobs; j < jobs + njobs; j++) {
		if (j == jobs || j->texture != j[-1].texture) glBindTexture(GL_TEXTURE_2D, j->texture);
		glTexSubImage2D(GL_TEXTURE_2D, 0, j->x, j->y, j->w, j->h, j->format, GL_UNSIGNED_BYTE, (const void *)(uintptr_t)j->at);
	}
	gl_upload_buffer(NULL, 0);
	njobs = 0;
}

void lightmaps_done(void) { used = 0; }

void lightmaps_sized(GLuint texture, int width, int height)
{
	if (texture && texture < NAMES) sized[texture] = width == SIDE && height == SIDE;
	lightmaps_forget(texture);
}

static g32 source;
static uint32_t source_size;
void lightmaps_source(g32 at, uint32_t size) { source = at, source_size = size; }

// What the engine makes a light map from is known from the start
void lightmaps_made(GLuint texture, g32 from, GLenum format)
{
	if (from < source || from - source > source_size || source_size - (from - source) < SIDE * ROW) return;
	struct page *p = format == GL_RGBA || format == GL_BGRA ? follow(texture) : NULL;
	if (!p || !sized[texture]) return;
	p->format = format;
	memcpy(p->texels, G2H(from), sizeof p->texels);
	memset(p->known, 1, sizeof p->known), memset(p->apart, 1, sizeof p->apart);
	p->turn = 0;	// nothing noted of it counts any more
}

void lightmaps_forget(GLuint texture)
{
	for (GLuint i = texture ? texture : 1; i < (texture ? texture + 1 : NAMES) && i < NAMES; i++)
		if (pages[i]) memset(pages[i]->known, 0, sizeof pages[i]->known);
}
