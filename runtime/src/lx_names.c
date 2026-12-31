// Names on the card. Horizon takes them as UTF-8, but its FAT driver reads the bytes as Shift-JIS: most names with foreign letters cannot
// be made at all, and some are made and never found again. So such a name is kept as "xn--" and its Punycode (RFC 3492), as in web
// addresses. The program sees the real names.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "lx_names.h"

enum { BASE = 36, TMIN = 1, TMAX = 26, MAXNAME = 256 };

static unsigned adapt(unsigned delta, unsigned count, int first) {
    unsigned k = 0;
    delta /= first ? 700 : 2;
    for (delta += delta / count; delta > (BASE - TMIN) * TMAX / 2; k += BASE) delta /= BASE - TMIN;
    return k + (BASE - TMIN + 1) * delta / (delta + 38);
}
static unsigned limit(unsigned k, unsigned bias) { return k <= bias ? TMIN : k >= bias + TMAX ? TMAX : k - bias; }

static int from_utf8(const char *s, uint32_t *out) {   // the number of characters, -1: not UTF-8 or too long
    int n = 0;
    for (const uint8_t *c = (const uint8_t *)s; *c;) {
        int more = *c < 0x80 ? 0 : *c >= 0xc2 && *c < 0xe0 ? 1 : (*c & 0xf0) == 0xe0 ? 2 : *c >= 0xf0 && *c < 0xf5 ? 3 : -1;
        if (more < 0 || n == MAXNAME) return -1;
        uint32_t v = more ? *c & (0x3f >> more) : *c;
        for (c++; more; more--, c++) { if ((*c & 0xc0) != 0x80) return -1; v = v << 6 | (*c & 0x3f); }
        out[n++] = v;
    }
    return n;
}
static int to_utf8(const uint32_t *in, int n, char *out, size_t cap) {
    size_t o = 0;
    for (int i = 0; i < n; i++) {
        uint32_t v = in[i];
        int more = v < 0x80 ? 0 : v < 0x800 ? 1 : v < 0x10000 ? 2 : 3;
        if (o + more + 2 > cap) return -1;
        out[o++] = more ? (0xff00 >> (more + 1) & 0xff) | v >> 6 * more : v;
        while (more--) out[o++] = 0x80 | (v >> 6 * more & 0x3f);
    }
    out[o] = 0;
    return 0;
}

static int encode(const uint32_t *in, int len, char *out, size_t cap) {
    unsigned n = 0x80, delta = 0, bias = 72, done = 0, basic;
    size_t o = 0;
    #define PUT(c) do { if (o + 1 >= cap) return -1; out[o++] = (c); } while (0)
    #define DIGIT(d) PUT((d) < 26 ? 'a' + (d) : '0' + (d) - 26)
    for (int i = 0; i < len; i++) if (in[i] < 0x80) { PUT(in[i]); done++; }
    if ((basic = done)) PUT('-');
    while (done < (unsigned)len) {
        uint32_t next = UINT32_MAX;
        for (int i = 0; i < len; i++) if (in[i] >= n && in[i] < next) next = in[i];
        delta += (next - n) * (done + 1); n = next;
        for (int i = 0; i < len; i++) {
            if (in[i] < n) delta++;
            if (in[i] != n) continue;
            unsigned q = delta, t;
            for (unsigned k = BASE; q >= (t = limit(k, bias)); k += BASE) { DIGIT(t + (q - t) % (BASE - t)); q = (q - t) / (BASE - t); }
            DIGIT(q);
            bias = adapt(delta, done + 1, done == basic); delta = 0; done++;
        }
        delta++; n++;
    }
    out[o] = 0;
    return 0;
}
static int decode(const char *s, uint32_t *out) {
    const char *cut = strrchr(s, '-');
    unsigned n = 0x80, i = 0, bias = 72;
    int len = 0;
    if (cut) { for (; s < cut; s++) { if ((uint8_t)*s >= 0x80 || len == MAXNAME) return -1; out[len++] = *s; } s++; }
    while (*s) {
        unsigned old = i, w = 1, t, d;
        for (unsigned k = BASE;; k += BASE) {
            d = *s >= 'a' && *s <= 'z' ? *s - 'a' : *s >= '0' && *s <= '9' ? *s - '0' + 26 : BASE;
            if (d == BASE || d > (0x7fffffffu - i) / w) return -1;
            s++; i += d * w;
            if (d < (t = limit(k, bias))) break;
            if (w > 0x7fffffffu / (BASE - t)) return -1;
            w *= BASE - t;
        }
        if (len == MAXNAME) return -1;
        bias = adapt(i - old, len + 1, !old);
        n += i / (len + 1); i %= len + 1;
        if (n > 0x10ffff) return -1;
        memmove(out + i + 1, out + i, (len - i) * sizeof *out);
        out[i++] = n; len++;
    }
    return len;
}

int lx_name_plain(const char *s) {   // a name or a whole path that is the same on the card
    for (const char *p = s; *p; p++)
        if ((uint8_t)*p >= 0x80 || (*p == 'x' && (p == s || p[-1] == '/' || p[-1] == '.') && !strncmp(p, "xn--", 4))) return 0;
    return 1;
}
// Each part between the dots on its own, as in web addresses: a file keeps its ending
static int parts(const char *name, char *out, size_t cap, int to_card) {
    uint32_t c[MAXNAME];
    char part[4 * MAXNAME];
    for (size_t o = 0;; name++) {
        size_t k = strcspn(name, ".");
        if (k >= sizeof part || o + k + 2 > cap) return -1;
        memcpy(part, name, k); part[k] = 0; name += k;
        int coded = !lx_name_plain(part), n = !coded ? -1 : to_card ? from_utf8(part, c) : strncmp(part, "xn--", 4) ? -1 : decode(part + 4, c);
        if (n <= 0) strcpy(out + o, part);
        else if (to_card ? o + 5 > cap || encode(c, n, strcpy(out + o, "xn--") + 4, cap - o - 4) : to_utf8(c, n, out + o, cap - o)) return -1;
        o += strlen(out + o);
        if (!*name) return 0;
        if (o + 2 > cap) return -1;
        out[o++] = '.'; out[o] = 0;
    }
}
void lx_name_to_card(const char *name, char *out, size_t cap) {
    if (lx_name_plain(name) || parts(name, out, cap, 1)) snprintf(out, cap, "%s", name);
}
void lx_name_from_card(const char *card, char *out, size_t cap) {
    char again[4 * MAXNAME];
    if (!lx_name_plain(card) && !parts(card, out, cap, 0)) {   // only what lx_name_to_card() makes; any other file keeps its name
        lx_name_to_card(out, again, sizeof again);
        if (!strcmp(again, card)) return;
    }
    snprintf(out, cap, "%s", card);
}
