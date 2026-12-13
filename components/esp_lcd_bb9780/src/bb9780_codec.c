// Tile encoders (raw and PackBits-style RLE on 16-bit pixels)
#include "bb9780_codec.h"

#include <string.h>

void bb9780_put_header(uint8_t *out, uint8_t type, uint32_t len)
{
    out[0] = type;
    out[1] = (uint8_t)(len >> 16);
    out[2] = (uint8_t)(len >> 8);
    out[3] = (uint8_t)len;
}

static inline void put_pixel(uint8_t *out, uint16_t px, bool big_endian)
{
    if (big_endian) {
        out[0] = (uint8_t)(px >> 8);
        out[1] = (uint8_t)px;
    }
    else {
        out[0] = (uint8_t)px;
        out[1] = (uint8_t)(px >> 8);
    }
}

size_t bb9780_raw_encode(const bb9780_rect_t *r, uint8_t *out)
{
    uint8_t *o = out;
    for (int y = 0; y < r->h; y++) {
        const uint16_t *row = r->pixels + (size_t)y * r->stride;
        // Fast path: little-endian, no inversion, is a plain copy
        if (!r->big_endian && r->xor_mask == 0) {
            memcpy(o, row, (size_t)r->w * 2);
            o += (size_t)r->w * 2;
            continue;
        }
        for (int x = 0; x < r->w; x++) {
            put_pixel(o, row[x] ^ r->xor_mask, r->big_endian);
            o += 2;
        }
    }
    return (size_t)(o - out);
}

// Encoder state: a pending literal (its control byte is reserved at lit_pos)
// and a pending run of rep copies of cur.
typedef struct {
    uint8_t *out;
    size_t cap, len;
    size_t lit_pos; // index of the open literal's control byte
    int lit_count;  // pixels in the open literal, 0 = none open
    bool big_endian;
    bool overflow;
} rle_t;

static void lit_close(rle_t *e)
{
    if (e->lit_count > 0) {
        e->out[e->lit_pos] = (uint8_t)(e->lit_count - 1);
        e->lit_count = 0;
    }
}

// Appends one pixel to the open literal, opening a new one if needed
static void lit_add(rle_t *e, uint16_t px)
{
    if (e->lit_count == 0) {
        if (e->len + 3 > e->cap) {
            e->overflow = true;
            return;
        }
        e->lit_pos = e->len++;
    }
    else if (e->len + 2 > e->cap) {
        e->overflow = true;
        return;
    }
    put_pixel(e->out + e->len, px, e->big_endian);
    e->len += 2;
    if (++e->lit_count == 128) {
        lit_close(e);
    }
}

// Emits rep copies of px: as a repeat run if rep >= 2, else into the literal
static void flush_run(rle_t *e, uint16_t px, int rep)
{
    if (rep == 1) {
        lit_add(e, px);
        return;
    }
    lit_close(e);
    if (e->len + 3 > e->cap) {
        e->overflow = true;
        return;
    }
    e->out[e->len++] = (uint8_t)(rep + 126);
    put_pixel(e->out + e->len, px, e->big_endian);
    e->len += 2;
}

size_t bb9780_rle_encode(const bb9780_rect_t *r, uint8_t *out, size_t cap)
{
    rle_t e = {.out = out, .cap = cap, .big_endian = r->big_endian};
    uint16_t cur = 0;
    int rep = 0;

    // Walk the pixels row by row as one sequence; runs may cross rows
    for (int y = 0; y < r->h && !e.overflow; y++) {
        const uint16_t *row = r->pixels + (size_t)y * r->stride;
        for (int x = 0; x < r->w; x++) {
            uint16_t px = row[x] ^ r->xor_mask;
            if (rep > 0 && px == cur && rep < 129) {
                rep++;
                continue;
            }
            if (rep > 0) {
                flush_run(&e, cur, rep);
                if (e.overflow) {
                    break;
                }
            }
            cur = px;
            rep = 1;
        }
    }
    if (!e.overflow && rep > 0) {
        flush_run(&e, cur, rep);
    }
    lit_close(&e);
    return e.overflow ? 0 : e.len;
}

bool bb9780_rle_decode(const uint8_t *in, size_t len, bool big_endian, uint16_t *out, size_t n)
{
    size_t i = 0, o = 0;
    while (i < len) {
        uint8_t c = in[i++];
        size_t count = (c < 128) ? (size_t)c + 1 : (size_t)c - 126;
        size_t bytes = (c < 128) ? count * 2 : 2;
        if (i + bytes > len || o + count > n) {
            return false;
        }
        // Literal: count pixels follow; repeat: one pixel, count times
        for (size_t k = 0; k < count; k++) {
            const uint8_t *p = in + i + ((c < 128) ? k * 2 : 0);
            out[o++] = big_endian ? (uint16_t)(p[0] << 8 | p[1]) : (uint16_t)(p[1] << 8 | p[0]);
        }
        i += bytes;
    }
    return o == n;
}

bool bb9780_diff_box(const uint16_t *now, const uint16_t *had, int stride, bb9780_box_t *b)
{
    bb9780_box_t out = {.x0 = b->x1 + 1, .y0 = -1, .x1 = -1, .y1 = -1};
    for (int j = b->y0; j <= b->y1; j++) {
        const uint16_t *n = now + (size_t)j * stride, *h = had + (size_t)j * stride;
        // First and last differing pixel of this row, if any
        int l = b->x0, r = b->x1;
        while (l <= r && n[l] == h[l]) {
            l++;
        }
        if (l > r) {
            continue;
        }
        while (n[r] == h[r]) {
            r--;
        }
        if (out.y0 < 0) {
            out.y0 = j;
        }
        out.y1 = j;
        out.x0 = l < out.x0 ? l : out.x0;
        out.x1 = r > out.x1 ? r : out.x1;
    }
    if (out.y0 < 0) {
        return false;
    }
    *b = out;
    return true;
}

// ---------------------------------------------------------------------------
// BB9780_ENC_PACK
//
// u8 P, then P palette colours (2 bytes each). P = 0: no palette, pixels are
// 2 bytes; otherwise pixels are 1-byte palette indexes. Then operations, each
// a control byte c: op = c >> 6, length n = (c & 63) + 1, or if (c & 63) == 63,
// n = 64 + the u16 (big-endian) that follows.
//   op 0: n literal pixels follow
//   op 1: one pixel follows, repeated n times
//   op 2: copy n pixels from one row up (invalid in the first row)

#define PACK_LIT 0
#define PACK_RUN 1
#define PACK_ABOVE 2
#define PACK_MAX_N (64 + 0xFFFF)
#define PACK_MIN_RUN 3   // shorter repeats stay inside literals
#define PACK_MIN_ABOVE 2

typedef struct {
    uint8_t *out;
    size_t cap, len;
    bool overflow;
} writer_t;

static inline bool room(writer_t *o, size_t n)
{
    if (o->len + n > o->cap) {
        o->overflow = true;
    }
    return !o->overflow;
}

// Control byte and length of one operation (n <= PACK_MAX_N)
static void put_op(writer_t *o, int op, size_t n)
{
    if (n <= 63) {
        if (room(o, 1)) {
            o->out[o->len++] = (uint8_t)(op << 6 | (n - 1));
        }
    }
    else if (room(o, 3)) {
        o->out[o->len++] = (uint8_t)(op << 6 | 63);
        o->out[o->len++] = (uint8_t)((n - 64) >> 8);
        o->out[o->len++] = (uint8_t)(n - 64);
    }
}

static inline size_t colour_slot(uint16_t c)
{
    return ((uint32_t)c * 2654435761u) >> 23; // 9 bits
}

// Palette index of a colour known to be in the table
static inline uint8_t palette_index(const bb9780_pack_work_t *wk, uint16_t c)
{
    size_t i = colour_slot(c);
    while (wk->colour[i] != c || !wk->used[i]) {
        i = (i + 1) & 511;
    }
    return wk->index[i];
}

// Collects the distinct colours; returns their number, or -1 past 255
static int build_palette(bb9780_pack_work_t *wk, const uint16_t *px, size_t n)
{
    memset(wk->used, 0, sizeof wk->used);
    int count = 0;
    for (size_t k = 0; k < n; k++) {
        if (k > 0 && px[k] == px[k - 1]) {
            continue;
        }
        size_t i = colour_slot(px[k]);
        while (wk->used[i] && wk->colour[i] != px[k]) {
            i = (i + 1) & 511;
        }
        if (!wk->used[i]) {
            if (count == 255) {
                return -1;
            }
            wk->used[i] = 1;
            wk->colour[i] = px[k];
            wk->index[i] = (uint8_t)count;
            wk->palette[count++] = px[k];
        }
    }
    return count;
}

static void put_pixels(writer_t *o, const bb9780_pack_work_t *pal, const uint16_t *px, size_t n, bool be)
{
    if (!room(o, pal ? n : n * 2)) {
        return;
    }
    for (size_t k = 0; k < n; k++) {
        if (pal) {
            o->out[o->len++] = palette_index(pal, px[k]);
        }
        else {
            put_pixel(o->out + o->len, px[k], be);
            o->len += 2;
        }
    }
}

// The operations: greedy, taking the longer of a repeat and a copy from above
static void pack_ops(writer_t *o, const bb9780_pack_work_t *pal, const uint16_t *px, int w, size_t n, bool be)
{
    size_t i = 0, lit = 0, lit_n = 0;
    while (i < n && !o->overflow) {
        size_t r = 1, a = 0;
        while (i + r < n && px[i + r] == px[i] && r < PACK_MAX_N) {
            r++;
        }
        if (i >= (size_t)w) {
            while (i + a < n && px[i + a] == px[i + a - w] && a < PACK_MAX_N) {
                a++;
            }
        }
        bool above = a >= PACK_MIN_ABOVE && a >= r, run = !above && r >= PACK_MIN_RUN;
        if (!above && !run) {
            if (lit_n == 0) {
                lit = i;
            }
            i++;
            // Close a literal at the longest length one op can carry
            if (++lit_n < PACK_MAX_N) {
                continue;
            }
        }
        if (lit_n > 0) {
            put_op(o, PACK_LIT, lit_n);
            put_pixels(o, pal, px + lit, lit_n, be);
            lit_n = 0;
        }
        if (above) {
            put_op(o, PACK_ABOVE, a);
            i += a;
        }
        else if (run) {
            put_op(o, PACK_RUN, r);
            put_pixels(o, pal, px + i, 1, be);
            i += r;
        }
    }
    if (lit_n > 0) {
        put_op(o, PACK_LIT, lit_n);
        put_pixels(o, pal, px + lit, lit_n, be);
    }
}

// Encodes with or without the palette; returns the size or 0 on overflow
static size_t pack_with(const bb9780_pack_work_t *pal, int ncolours, const uint16_t *px, int w, size_t n, bool be,
                        uint8_t *out, size_t cap)
{
    writer_t o = {.out = out, .cap = cap};
    if (room(&o, 1 + (size_t)ncolours * 2)) {
        out[o.len++] = (uint8_t)ncolours;
        for (int k = 0; k < ncolours; k++) {
            put_pixel(out + o.len, pal->palette[k], be);
            o.len += 2;
        }
    }
    pack_ops(&o, ncolours ? pal : NULL, px, w, n, be);
    return o.overflow ? 0 : o.len;
}

size_t bb9780_pack_encode(const bb9780_rect_t *r, bb9780_pack_work_t *work, uint16_t *px, uint8_t *out, size_t cap)
{
    // Gather the pixels into one packed block (also off slow PSRAM)
    size_t n = (size_t)r->w * r->h;
    for (int y = 0; y < r->h; y++) {
        const uint16_t *row = r->pixels + (size_t)y * r->stride;
        uint16_t *dst = px + (size_t)y * r->w;
        if (r->xor_mask == 0) {
            memcpy(dst, row, (size_t)r->w * 2);
            continue;
        }
        for (int x = 0; x < r->w; x++) {
            dst[x] = row[x] ^ r->xor_mask;
        }
    }

    // A palette halves literal pixels, but costs 2 bytes a colour: try both if it might not pay
    int ncolours = build_palette(work, px, n);
    if (ncolours < 0) {
        return pack_with(NULL, 0, px, r->w, n, r->big_endian, out, cap);
    }
    size_t with = pack_with(work, ncolours, px, r->w, n, r->big_endian, out, cap);
    if (with != 0 && (size_t)ncolours * 4 < n) {
        return with;
    }
    size_t limit = with ? with - 1 : cap;
    size_t without = pack_with(NULL, 0, px, r->w, n, r->big_endian, out, limit);
    if (without != 0) {
        return without;
    }
    return with ? pack_with(work, ncolours, px, r->w, n, r->big_endian, out, cap) : 0;
}

bool bb9780_pack_decode(const uint8_t *in, size_t len, bool big_endian, int w, uint16_t *out, size_t n)
{
    if (len < 1) {
        return false;
    }
    size_t ncolours = in[0], i = 1, o = 0;
    if (len < 1 + ncolours * 2) {
        return false;
    }
    const uint8_t *pal = in + 1;
    i += ncolours * 2;
    size_t px_bytes = ncolours ? 1 : 2;

    // Reads one pixel at in[i]
#define PIXEL(p)                                                                                                       \
    (ncolours ? (in[p] < ncolours ? (big_endian ? (uint16_t)(pal[in[p] * 2] << 8 | pal[in[p] * 2 + 1])              \
                                                : (uint16_t)(pal[in[p] * 2 + 1] << 8 | pal[in[p] * 2]))            \
                                  : (uint16_t)0xDEAD)                                                                  \
              : (big_endian ? (uint16_t)(in[p] << 8 | in[p + 1]) : (uint16_t)(in[p + 1] << 8 | in[p])))

    while (i < len) {
        uint8_t c = in[i++];
        int op = c >> 6;
        size_t count = (c & 63) + 1;
        if ((c & 63) == 63) {
            if (i + 2 > len) {
                return false;
            }
            count = 64 + ((size_t)in[i] << 8 | in[i + 1]);
            i += 2;
        }
        if (o + count > n) {
            return false;
        }
        if (op == PACK_LIT) {
            if (i + count * px_bytes > len) {
                return false;
            }
            for (size_t k = 0; k < count; k++, i += px_bytes) {
                if (ncolours && in[i] >= ncolours) {
                    return false;
                }
                out[o++] = PIXEL(i);
            }
        }
        else if (op == PACK_RUN) {
            if (i + px_bytes > len || (ncolours && in[i] >= ncolours)) {
                return false;
            }
            uint16_t v = PIXEL(i);
            i += px_bytes;
            for (size_t k = 0; k < count; k++) {
                out[o++] = v;
            }
        }
        else if (op == PACK_ABOVE) {
            if (o < (size_t)w) {
                return false;
            }
            for (size_t k = 0; k < count; k++, o++) {
                out[o] = out[o - w];
            }
        }
        else {
            return false;
        }
    }
#undef PIXEL
    return o == n;
}

// ---------------------------------------------------------------------------
// Moved content
//
// Both framebuffers are summarised as hashes of 32-pixel pieces: for vertical
// moves, pieces of rows ("lines" are rows, pieces split them by x); for
// horizontal moves, pieces of columns. A piece that changed and whose new hash
// appears exactly once among the old pieces of its column (or row) votes for
// that shift. The winning shift's region is then measured pixel by pixel.

#define PIECE 32
#define HASH_SEED 0x811C9DC5u
#define MIN_VOTES 3
#define MIN_GAIN 256 // pixels a move must fix, net

typedef struct {
    uint32_t key;
    int32_t line; // -1: several lines share this hash; INT32_MIN: empty
} slot_t;

static inline uint32_t mix(uint32_t h, uint16_t v)
{
    return (h ^ v) * 0x01000193u;
}

static size_t pieces(int n)
{
    return (size_t)(n + PIECE - 1) / PIECE;
}

static size_t table_size(int lines)
{
    size_t t = 64;
    while (t < (size_t)lines * 2) {
        t <<= 1;
    }
    return t;
}

size_t bb9780_move_work_size(int max_w, int max_h)
{
    int lines = max_w > max_h ? max_w : max_h;
    return 2 * (size_t)max_h * pieces(max_w) * sizeof(uint32_t)   // row-piece hashes, now and had
           + 2 * (size_t)max_w * pieces(max_h) * sizeof(uint32_t) // column-piece hashes
           + (size_t)(2 * lines) * sizeof(int32_t)                // votes per shift
           + table_size(lines) * sizeof(slot_t) + pieces(lines) * sizeof(int32_t) + (size_t)lines;
}

// One direction of the search. Pixel (line l, position p) of the area is at
// base + l * ls + p * ps in either framebuffer.
typedef struct {
    const uint16_t *now, *had;
    ptrdiff_t ls, ps;
    int nl, np, npc;            // lines, positions, pieces per line
    const uint32_t *hn, *hh;    // piece hashes [line * npc + piece]
} axis_t;

static inline bool piece_moved(const axis_t *a, int l, int c, int d)
{
    size_t i = (size_t)l * a->npc + c;
    return a->hn[i] != a->hh[i] && a->hn[i] == a->hh[(size_t)(l - d) * a->npc + c];
}

// Fraction (in eighths) of the pixels along line l, positions [p0, p1], that match the old line l - d
static bool line_matches(const axis_t *a, int l, int d, int p0, int p1)
{
    int hits = 0;
    for (int p = p0; p <= p1; p++) {
        hits += a->now[l * a->ls + p * a->ps] == a->had[(l - d) * a->ls + p * a->ps];
    }
    return hits * 8 >= (p1 - p0 + 1) * 7;
}

static bool position_matches(const axis_t *a, int p, int d, int l0, int l1)
{
    int hits = 0;
    for (int l = l0; l <= l1; l++) {
        hits += a->now[l * a->ls + p * a->ps] == a->had[(l - d) * a->ls + p * a->ps];
    }
    return hits * 8 >= (l1 - l0 + 1) * 7;
}

// Finds the best shift along one axis and the region it applies to (lines
// [*l0, *l1] of the new picture, positions [*p0, *p1]). Returns the shift, or 0.
static int search_axis(const axis_t *a, int32_t *votes, slot_t *tab, size_t tab_n, int32_t *piece_hits,
                       uint8_t *line_hit, int *l0, int *l1, int *p0, int *p1)
{
    // Votes
    memset(votes, 0, sizeof(int32_t) * (size_t)(2 * a->nl - 1));
    for (int c = 0; c < a->npc; c++) {
        for (size_t k = 0; k < tab_n; k++) {
            tab[k].line = INT32_MIN;
        }
        for (int l = 0; l < a->nl; l++) {
            uint32_t key = a->hh[(size_t)l * a->npc + c];
            size_t k = (key * 2654435761u) & (tab_n - 1);
            while (tab[k].line != INT32_MIN && tab[k].key != key) {
                k = (k + 1) & (tab_n - 1);
            }
            tab[k].line = (tab[k].line == INT32_MIN) ? l : -1;
            tab[k].key = key;
        }
        for (int l = 0; l < a->nl; l++) {
            uint32_t key = a->hn[(size_t)l * a->npc + c];
            if (key == a->hh[(size_t)l * a->npc + c]) {
                continue; // unchanged
            }
            size_t k = (key * 2654435761u) & (tab_n - 1);
            while (tab[k].line != INT32_MIN && tab[k].key != key) {
                k = (k + 1) & (tab_n - 1);
            }
            if (tab[k].line >= 0) {
                votes[l - tab[k].line + a->nl - 1]++;
            }
        }
    }
    int best = 0;
    for (int k = 0; k < 2 * a->nl - 1; k++) {
        if (votes[k] > votes[best]) {
            best = k;
        }
    }
    int d = best - (a->nl - 1);
    if (votes[best] < MIN_VOTES || d == 0) {
        return 0;
    }
    int lmin = d > 0 ? d : 0, lmax = d > 0 ? a->nl - 1 : a->nl - 1 + d; // lines whose source is in the area

    // Pieces: the contiguous band around the one that moved most
    int top = 0;
    for (int c = 0; c < a->npc; c++) {
        piece_hits[c] = 0;
        for (int l = lmin; l <= lmax; l++) {
            piece_hits[c] += piece_moved(a, l, c, d);
        }
        top = piece_hits[c] > piece_hits[top] ? c : top;
    }
    if (piece_hits[top] < 2) {
        return 0;
    }
    int c0 = top, c1 = top;
    while (c0 > 0 && piece_hits[c0 - 1] * 4 >= piece_hits[top]) {
        c0--;
    }
    while (c1 + 1 < a->npc && piece_hits[c1 + 1] * 4 >= piece_hits[top]) {
        c1++;
    }

    // Lines: the largest cluster of moved lines, allowing gaps of up to one piece
    for (int l = 0; l < a->nl; l++) {
        line_hit[l] = 0;
        for (int c = c0; c <= c1 && l >= lmin && l <= lmax; c++) {
            line_hit[l] |= piece_moved(a, l, c, d);
        }
    }
    int best_n = 0, n = 0, start = -1, last = -1;
    for (int l = lmin; l <= lmax + 1; l++) {
        bool hit = l <= lmax && line_hit[l];
        if (hit && (start < 0 || l - last > PIECE)) {
            // A new cluster begins
            if (start >= 0 && n > best_n) {
                best_n = n;
                *l0 = start;
                *l1 = last;
            }
            start = l;
            n = 0;
        }
        if (hit) {
            n++;
            last = l;
        }
    }
    if (start >= 0 && n > best_n) {
        best_n = n;
        *l0 = start;
        *l1 = last;
    }
    if (best_n == 0) {
        return 0;
    }
    *p0 = c0 * PIECE;
    *p1 = (c1 + 1) * PIECE - 1 < a->np - 1 ? (c1 + 1) * PIECE - 1 : a->np - 1;

    // Pixel-exact edges: grow while the next line or position still matches
    while (*p0 > 0 && position_matches(a, *p0 - 1, d, *l0, *l1)) {
        (*p0)--;
    }
    while (*p1 < a->np - 1 && position_matches(a, *p1 + 1, d, *l0, *l1)) {
        (*p1)++;
    }
    while (*l0 > lmin && line_matches(a, *l0 - 1, d, *p0, *p1)) {
        (*l0)--;
    }
    while (*l1 < lmax && line_matches(a, *l1 + 1, d, *p0, *p1)) {
        (*l1)++;
    }
    return d;
}

// Pixels a move fixes minus those it breaks
static long move_gain(const uint16_t *now, const uint16_t *had, int stride, const bb9780_move_t *m)
{
    long gain = 0;
    for (int j = 0; j < m->h; j++) {
        const uint16_t *n = now + (size_t)(m->dy + j) * stride + m->dx;
        const uint16_t *src = had + (size_t)(m->sy + j) * stride + m->sx;
        const uint16_t *old = had + (size_t)(m->dy + j) * stride + m->dx;
        for (int i = 0; i < m->w; i++) {
            gain += (n[i] == src[i]) - (n[i] == old[i]);
        }
    }
    return gain;
}

bool bb9780_find_move(const uint16_t *now, const uint16_t *had, int stride, const bb9780_box_t *area, void *work,
                      bb9780_move_t *m)
{
    const int aw = area->x1 - area->x0 + 1, ah = area->y1 - area->y0 + 1;
    if (aw < PIECE || ah < PIECE) {
        return false;
    }
    const int nxp = (int)pieces(aw), nyp = (int)pieces(ah), lines = aw > ah ? aw : ah;
    const size_t tab_n = table_size(lines);

    // Carve the work memory
    uint32_t *vn = work, *vh = vn + (size_t)ah * nxp; // row pieces
    uint32_t *hn = vh + (size_t)ah * nxp, *hh = hn + (size_t)aw * nyp; // column pieces
    int32_t *votes = (int32_t *)(hh + (size_t)aw * nyp);
    slot_t *tab = (slot_t *)(votes + 2 * lines);
    int32_t *piece_hits = (int32_t *)(tab + tab_n);
    uint8_t *line_hit = (uint8_t *)(piece_hits + pieces(lines));

    // Hash every piece, both framebuffers, in one row-major pass
    for (size_t k = 0; k < (size_t)ah * nxp; k++) {
        vn[k] = vh[k] = HASH_SEED;
    }
    for (size_t k = 0; k < (size_t)aw * nyp; k++) {
        hn[k] = hh[k] = HASH_SEED;
    }
    for (int y = 0; y < ah; y++) {
        const uint16_t *rn = now + (size_t)(area->y0 + y) * stride + area->x0;
        const uint16_t *rh = had + (size_t)(area->y0 + y) * stride + area->x0;
        uint32_t *vrn = vn + (size_t)y * nxp, *vrh = vh + (size_t)y * nxp;
        const int yp = y / PIECE;
        for (int x = 0; x < aw; x++) {
            vrn[x / PIECE] = mix(vrn[x / PIECE], rn[x]);
            vrh[x / PIECE] = mix(vrh[x / PIECE], rh[x]);
            hn[(size_t)x * nyp + yp] = mix(hn[(size_t)x * nyp + yp], rn[x]);
            hh[(size_t)x * nyp + yp] = mix(hh[(size_t)x * nyp + yp], rh[x]);
        }
    }

    const uint16_t *bn = now + (size_t)area->y0 * stride + area->x0, *bh = had + (size_t)area->y0 * stride + area->x0;
    const axis_t axes[2] = {
        // Vertical moves: lines are rows
        {.now = bn, .had = bh, .ls = stride, .ps = 1, .nl = ah, .np = aw, .npc = nxp, .hn = vn, .hh = vh},
        // Horizontal moves: lines are columns
        {.now = bn, .had = bh, .ls = 1, .ps = stride, .nl = aw, .np = ah, .npc = nyp, .hn = hn, .hh = hh},
    };
    long best_gain = 0;
    for (int k = 0; k < 2; k++) {
        int l0, l1, p0, p1;
        int d = search_axis(&axes[k], votes, tab, tab_n, piece_hits, line_hit, &l0, &l1, &p0, &p1);
        if (d == 0) {
            continue;
        }
        bb9780_move_t c;
        if (k == 0) {
            c = (bb9780_move_t){.sx = area->x0 + p0, .sy = area->y0 + l0 - d, .dx = area->x0 + p0,
                                .dy = area->y0 + l0, .w = p1 - p0 + 1, .h = l1 - l0 + 1};
        }
        else {
            c = (bb9780_move_t){.sx = area->x0 + l0 - d, .sy = area->y0 + p0, .dx = area->x0 + l0,
                                .dy = area->y0 + p0, .w = l1 - l0 + 1, .h = p1 - p0 + 1};
        }
        long gain = move_gain(now, had, stride, &c);
        if (gain > best_gain && gain >= MIN_GAIN && gain * 8 >= (long)c.w * c.h) {
            best_gain = gain;
            *m = c;
        }
    }
    return best_gain > 0;
}

void bb9780_apply_move(uint16_t *fb, int stride, const bb9780_move_t *m)
{
    // Copy rows in the order that never overwrites a source row before it is read
    bool up = m->dy <= m->sy;
    for (int k = 0; k < m->h; k++) {
        int j = up ? k : m->h - 1 - k;
        memmove(fb + (size_t)(m->dy + j) * stride + m->dx, fb + (size_t)(m->sy + j) * stride + m->sx,
                (size_t)m->w * 2);
    }
}
