// Changes light maps ahead of the walls instead of between them.
//
// When light changes, with every muzzle flash, explosion and flickering lamp, the
// engine sends a wall's piece of a light map right before it draws the wall: up to 60
// times a frame. Each time the GPU has to end what it draws and start over, and such a
// frame took twice as long as others.
// So the queue (gl_batch.c) takes these changes too. When it is drawn, a change goes
// ahead of everything in the queue if no wall drawn before it uses one of the texels
// that are different afterwards. All others happen where the engine put them.
//
// To know which texels are different, the rows of a light map are kept as they were
// last sent. A row not sent yet, or changed in another way since, counts as different.
#include "gl_lightmaps.h"
#include "thunks.h"
#include <math.h>
#include <string.h>
#include <sys/mman.h>

enum { SIDE = 128, ROW = SIDE * 4, NAMES = 8192, PAGES = 256, USES = 16384, STRIPS = 4 << 20 };
struct page {
	GLenum format;
	uint8_t known[SIDE], texels[SIDE][ROW];
	// for the queue at hand
	unsigned turn;
	int uses, all_used, stays, waiting;	// first use; whether changes stay in place; whether some go ahead
	uint8_t left[SIDE], right[SIDE];	// what goes ahead of row i: [left, right)
};
static struct page *pages[NAMES];
static uint8_t sized[NAMES];			// 128 by 128
static unsigned npages, turn;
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
	*strip = (struct strip) { row, rows, format, used };
	used += rows * ROW;
	return 1;
}

void lightmaps_send(const struct strip *strip)
{
	gl_upload_buffer(strips + strip->pixels, strip->rows * ROW);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, (GLint)strip->row, SIDE, (GLsizei)strip->rows, strip->format, GL_UNSIGNED_BYTE, NULL);
	gl_upload_buffer(NULL, 0);
}

static struct page *page_of(GLuint texture)
{
	struct page *p = texture < NAMES ? pages[texture] : NULL;
	if (p && p->turn != turn) {
		p->turn = turn;
		p->uses = -1, p->all_used = p->stays = p->waiting = 0;
		memset(p->left, SIDE, sizeof p->left), memset(p->right, 0, sizeof p->right);
	}
	return p;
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
	if (p) p->all_used = 1;
}

// The texels a coordinate from lo to hi can touch, as up to two ranges with their ends:
// linear filtering takes the two around it, and past the edge it goes on at the other
// side. One more on each side leaves room for rounding.
static int touched(float lo, float hi, uint8_t range[2][2])
{
	if (!(lo >= 0 && hi <= 1)) return 0;
	const int a = (int)floorf(lo * SIDE - .5f) - 1, b = (int)floorf(hi * SIDE - .5f) + 2;
	if (b - a >= SIDE - 1) { range[0][0] = 0, range[0][1] = SIDE - 1; return 1; }
	const int first = a & (SIDE - 1), last = b & (SIDE - 1);
	range[0][0] = (uint8_t)first, range[0][1] = (uint8_t)(first <= last ? last : SIDE - 1);
	if (first <= last) return 1;
	range[1][0] = 0, range[1][1] = (uint8_t)last;
	return 2;
}

void lightmaps_used(GLuint texture, float s0, float t0, float s1, float t1)
{
	struct page *p = page_of(texture);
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

// Copies what goes ahead of a page, as the page is now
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
		if (y < bottom && p->known[y]) continue;
		if (y > from) {
			struct job *j = &jobs[njobs++];
			*j = (struct job) { texture, p->format, left, from, right - left, y - from, ahead };
			for (int row = from; row < y; row++, ahead += (uint32_t)(right - left) * 4)
				memcpy(strips + STRIPS + ahead, p->texels[row] + left * 4, (size_t)(right - left) * 4);
		}
		from = y + 1;
	}
}

int lightmaps_change(GLuint texture, const struct strip *strip)
{
	if (texture < NAMES && !pages[texture] && sized[texture] && npages < PAGES) {
		pages[texture] = calloc(1, sizeof **pages);
		npages += pages[texture] != NULL;
		// What this queue drew with it so far was not noted
		if (pages[texture]) page_of(texture)->all_used = 1;
	}
	struct page *p = page_of(texture);
	if (!p || !sized[texture]) return 0;
	const uint8_t *from = strips + strip->pixels;
	uint8_t left[SIDE], right[SIDE];
	int differ = 0;
	if (p->format != strip->format) {
		if (p->waiting) collect(texture, p), p->stays = 1;	// in the other order of colors
		p->format = strip->format;
		memset(p->known, 0, sizeof p->known);
	}
	for (uint32_t i = 0; i < strip->rows; i++) {
		const uint32_t y = strip->row + i;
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
	int stays = p->stays || p->all_used || everything_stays;
	for (int u = p->uses; u >= 0 && !stays; u = uses[u].next)
		for (uint32_t y = uses[u].t0 > strip->row ? uses[u].t0 : strip->row; y <= uses[u].t1 && y < strip->row + strip->rows; y++) {
			const uint32_t i = y - strip->row;
			if (left[i] < right[i] && left[i] <= uses[u].s1 && right[i] > uses[u].s0) stays = 1;
		}
	if (stays && p->waiting) collect(texture, p);	// before the page is what comes later
	if (stays) p->stays = 1;
	for (uint32_t i = 0; i < strip->rows; i++) {
		const uint32_t y = strip->row + i;
		if (left[i] >= right[i]) continue;
		memcpy(p->texels[y], from + i * ROW, ROW), p->known[y] = 1;
		if (stays) continue;
		if (left[i] < p->left[y]) p->left[y] = left[i];
		if (right[i] > p->right[y]) p->right[y] = right[i];
	}
	if (!stays && !p->waiting) p->waiting = 1, waiting[nwaiting++] = texture;
	return !stays;
}

void lightmaps_unknown_change(void)
{
	// It may be any page. What waits was to come before it, and nothing after it may
	for (unsigned i = 0; i < nwaiting; i++) if (pages[waiting[i]]->waiting) collect(waiting[i], pages[waiting[i]]);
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

void lightmaps_forget(GLuint texture)
{
	for (GLuint i = texture ? texture : 1; i < (texture ? texture + 1 : NAMES) && i < NAMES; i++)
		if (pages[i]) memset(pages[i]->known, 0, sizeof pages[i]->known);
}
