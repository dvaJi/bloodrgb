// Windows mDNS (DNS-SD) response parser and live browse shim for bloodrgb.
// Uses the Winsock library already linked by the package (ws2_32); no new
// import libraries are required.
//
// Exports:
//   int32_t mdns_parse_response(const uint8_t *buf, size_t len, char *out, int32_t cap)
//   int32_t mdns_browse(const char *service_name, int32_t timeout_ms, char *out, int32_t cap)
//   int32_t mdns_resolve(const char *hostname, int32_t timeout_ms, char *out, int32_t cap)
//
// JSON contract: bytes written (excluding the trailing NUL) on success,
// -(needed) when `cap` is too small, negative on bad arguments or failure.
// Malformed/truncated DNS packets produce the empty result document
// {"records":[],"services":[]} rather than failing.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#define MDNS_MAX_NAME 255
#define MDNS_MAX_RECS 8192
#define MDNS_MAX_TXTS 1024
#define MDNS_MAX_KV 64
#define MDNS_MAX_PACKETS 32
#define MDNS_MAX_TIMEOUT_MS 60000
#define MDNS_DEFAULT_TIMEOUT_MS 1000

// ---------------------------------------------------------------- string builder

typedef struct {
    char *p;
    size_t len, cap;
    int oom;
} Sb;

static int sb_reserve(Sb *s, size_t extra) {
    if (s->oom) return 0;
    if (s->len + extra + 1u <= s->cap) return 1;
    size_t nc = s->cap ? s->cap * 2u : 1024u;
    while (nc < s->len + extra + 1u) {
        if (nc > ((size_t)1 << 30)) {
            s->oom = 1;
            return 0;
        }
        nc *= 2u;
    }
    char *np = (char *)realloc(s->p, nc);
    if (!np) {
        s->oom = 1;
        return 0;
    }
    s->p = np;
    s->cap = nc;
    return 1;
}

static void sb_putc(Sb *s, char c) {
    if (!sb_reserve(s, 1u)) return;
    s->p[s->len++] = c;
    s->p[s->len] = 0;
}

static void sb_puts(Sb *s, const char *t) {
    size_t n = strlen(t);
    if (!sb_reserve(s, n)) return;
    memcpy(s->p + s->len, t, n);
    s->len += n;
    s->p[s->len] = 0;
}

static void sb_putjson_n(Sb *s, const char *t, size_t n) {
    sb_putc(s, '"');
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)t[i];
        switch (c) {
            case '"': sb_puts(s, "\\\""); break;
            case '\\': sb_puts(s, "\\\\"); break;
            case '\n': sb_puts(s, "\\n"); break;
            case '\r': sb_puts(s, "\\r"); break;
            case '\t': sb_puts(s, "\\t"); break;
            default:
                if (c < 0x20u) {
                    char tmp[8];
                    snprintf(tmp, sizeof tmp, "\\u%04x", (unsigned)c);
                    sb_puts(s, tmp);
                } else {
                    sb_putc(s, (char)c);
                }
        }
    }
    sb_putc(s, '"');
}

static void sb_putjson(Sb *s, const char *t) {
    sb_putjson_n(s, t, strlen(t));
}

static void sb_putu(Sb *s, unsigned v) {
    char tmp[32];
    snprintf(tmp, sizeof tmp, "%u", v);
    sb_puts(s, tmp);
}

// ---------------------------------------------------------------- DNS model

typedef enum {
    MDNS_K_PTR = 0,
    MDNS_K_SRV,
    MDNS_K_TXT,
    MDNS_K_A,
} MdnsKind;

static const char *mdns_kind_name(MdnsKind k) {
    switch (k) {
        case MDNS_K_PTR: return "PTR";
        case MDNS_K_SRV: return "SRV";
        case MDNS_K_TXT: return "TXT";
        default: return "A";
    }
}

typedef struct {
    char *s;
    uint16_t len;
} MdnsTxtStr;

typedef struct {
    char name[MDNS_MAX_NAME + 1];
    MdnsKind kind;
    uint32_t ttl;
    char target[MDNS_MAX_NAME + 1];
    uint16_t port;
    uint16_t priority;
    uint16_t weight;
    char ip[16];
    MdnsTxtStr *txt;
    size_t ntxt;
} MdnsRec;

typedef struct {
    MdnsRec *recs;
    size_t n;
    size_t cap;
} MdnsModel;

static void model_init(MdnsModel *m) {
    memset(m, 0, sizeof *m);
}

static void rec_free_txt(MdnsRec *r) {
    if (r->txt) {
        for (size_t i = 0; i < r->ntxt; i++) {
            free(r->txt[i].s);
        }
        free(r->txt);
    }
    r->txt = NULL;
    r->ntxt = 0;
}

static void model_free(MdnsModel *m) {
    if (m->recs) {
        for (size_t i = 0; i < m->n; i++) {
            rec_free_txt(&m->recs[i]);
        }
        free(m->recs);
    }
    memset(m, 0, sizeof *m);
}

static MdnsRec *model_new_rec(MdnsModel *m) {
    if (m->n >= MDNS_MAX_RECS) return NULL;
    if (m->n == m->cap) {
        size_t nc = m->cap ? m->cap * 2u : 16u;
        if (nc > MDNS_MAX_RECS) nc = MDNS_MAX_RECS;
        MdnsRec *np = (MdnsRec *)realloc(m->recs, nc * sizeof(MdnsRec));
        if (!np) return NULL;
        m->recs = np;
        m->cap = nc;
    }
    MdnsRec *r = &m->recs[m->n++];
    memset(r, 0, sizeof *r);
    return r;
}

static int rec_add_txt(MdnsRec *r, const uint8_t *p, size_t n) {
    if (n > 255u || r->ntxt >= MDNS_MAX_TXTS) return 0;
    MdnsTxtStr *np = (MdnsTxtStr *)realloc(r->txt, (r->ntxt + 1u) * sizeof(MdnsTxtStr));
    if (!np) return 0;
    r->txt = np;
    char *s = (char *)malloc(n + 1u);
    if (!s) return 0;
    memcpy(s, p, n);
    s[n] = 0;
    r->txt[r->ntxt].s = s;
    r->txt[r->ntxt].len = (uint16_t)n;
    r->ntxt++;
    return 1;
}

static int model_append_copy(MdnsModel *dst, const MdnsRec *src) {
    MdnsRec *r = model_new_rec(dst);
    if (!r) return 0;
    *r = *src;
    r->txt = NULL;
    r->ntxt = 0;
    if (src->ntxt > 0u) {
        r->txt = (MdnsTxtStr *)malloc(src->ntxt * sizeof(MdnsTxtStr));
        if (!r->txt) return 0;
        memset(r->txt, 0, src->ntxt * sizeof(MdnsTxtStr));
        for (size_t i = 0; i < src->ntxt; i++) {
            size_t len = (size_t)src->txt[i].len;
            char *s = (char *)malloc(len + 1u);
            if (!s) return 0;
            memcpy(s, src->txt[i].s, len);
            s[len] = 0;
            r->txt[i].s = s;
            r->txt[i].len = src->txt[i].len;
            r->ntxt = i + 1u;
        }
    }
    return 1;
}

// ---------------------------------------------------------------- name / packet parsing

static uint16_t get_u16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t get_u32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

// Reads a DNS name at `off` into `out` (dotted, no trailing dot, preserving
// case). Follows 0xC0 label-compression pointers with a bounded jump budget.
// Returns 1 on success and sets *next to the offset just past the name in the
// original stream (after the first pointer, if any).
static int mdns_read_name(const uint8_t *buf, size_t len, size_t off,
                          char *out, size_t outcap, size_t *next) {
    if (!buf || !out || outcap < 2u || off >= len) return 0;
    size_t pos = off;
    size_t outlen = 0;
    size_t first_next = 0;
    int have_next = 0;
    int jumps = 0;
    while (1) {
        if (pos >= len) return 0;
        uint8_t b = buf[pos];
        if ((b & 0xC0u) == 0xC0u) {
            if (pos + 1u >= len) return 0;
            size_t ptr = ((size_t)(b & 0x3Fu) << 8) | (size_t)buf[pos + 1u];
            if (!have_next) {
                first_next = pos + 2u;
                have_next = 1;
            }
            if (jumps >= 32) return 0;
            jumps++;
            if (ptr >= len) return 0;
            pos = ptr;
            continue;
        }
        if ((b & 0xC0u) != 0u) return 0;
        if (b == 0u) {
            if (!have_next) {
                first_next = pos + 1u;
                have_next = 1;
            }
            break;
        }
        if (pos + 1u + (size_t)b > len) return 0;
        size_t add = (outlen ? 1u : 0u) + (size_t)b;
        if (outlen + add > MDNS_MAX_NAME || outlen + add + 1u > outcap) return 0;
        if (outlen) out[outlen++] = '.';
        memcpy(out + outlen, buf + pos + 1u, b);
        outlen += (size_t)b;
        pos += 1u + (size_t)b;
    }
    out[outlen] = 0;
    if (next) *next = first_next;
    return 1;
}

static int ieq(const char *a, const char *b) {
    while (*a && *b) {
        unsigned char ca = (unsigned char)*a;
        unsigned char cb = (unsigned char)*b;
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb - 'A' + 'a');
        if (ca != cb) return 0;
        a++;
        b++;
    }
    return *a == 0 && *b == 0;
}

// Parses one DNS message and appends its PTR/SRV/TXT/A records to `m` in
// packet order. Questions are skipped. Unknown record types (AAAA, NSEC, ...)
// are skipped. Returns 1 on success, 0 on any malformed/truncated input.
static int mdns_parse_packet(const uint8_t *buf, size_t len, MdnsModel *m) {
    if (!buf || len < 12u) return 0;
    uint16_t qd = get_u16(buf + 4u);
    uint16_t an = get_u16(buf + 6u);
    uint16_t ns = get_u16(buf + 8u);
    uint16_t ar = get_u16(buf + 10u);
    size_t off = 12u;

    for (uint32_t i = 0; i < (uint32_t)qd; i++) {
        char tmp[MDNS_MAX_NAME + 1];
        size_t next = 0;
        if (!mdns_read_name(buf, len, off, tmp, sizeof tmp, &next)) return 0;
        if (next + 4u > len) return 0;
        off = next + 4u; // qtype + qclass
    }

    uint32_t total = (uint32_t)an + (uint32_t)ns + (uint32_t)ar;
    for (uint32_t i = 0; i < total; i++) {
        char name[MDNS_MAX_NAME + 1];
        size_t next = 0;
        if (!mdns_read_name(buf, len, off, name, sizeof name, &next)) return 0;
        if (next + 10u > len) return 0;
        off = next;
        uint16_t type = get_u16(buf + off);
        uint32_t ttl = get_u32(buf + off + 4u);
        uint16_t rdlen = get_u16(buf + off + 8u);
        off += 10u;
        if (off + (size_t)rdlen > len) return 0;
        size_t rstart = off;
        size_t rend = off + (size_t)rdlen;

        if (type == 12u) {
            char target[MDNS_MAX_NAME + 1];
            size_t tnext = 0;
            if (!mdns_read_name(buf, len, rstart, target, sizeof target, &tnext)) return 0;
            if (tnext > rend) return 0;
            MdnsRec *r = model_new_rec(m);
            if (!r) return 0;
            memcpy(r->name, name, sizeof r->name);
            r->kind = MDNS_K_PTR;
            r->ttl = ttl;
            memcpy(r->target, target, sizeof r->target);
        } else if (type == 33u) {
            if (rdlen < 6u) return 0;
            uint16_t prio = get_u16(buf + rstart);
            uint16_t weight = get_u16(buf + rstart + 2u);
            uint16_t port = get_u16(buf + rstart + 4u);
            char target[MDNS_MAX_NAME + 1];
            size_t tnext = 0;
            if (!mdns_read_name(buf, len, rstart + 6u, target, sizeof target, &tnext)) return 0;
            if (tnext > rend) return 0;
            MdnsRec *r = model_new_rec(m);
            if (!r) return 0;
            memcpy(r->name, name, sizeof r->name);
            r->kind = MDNS_K_SRV;
            r->ttl = ttl;
            r->priority = prio;
            r->weight = weight;
            r->port = port;
            memcpy(r->target, target, sizeof r->target);
        } else if (type == 16u) {
            MdnsRec *r = model_new_rec(m);
            if (!r) return 0;
            memcpy(r->name, name, sizeof r->name);
            r->kind = MDNS_K_TXT;
            r->ttl = ttl;
            size_t p = rstart;
            while (p < rend) {
                uint8_t sl = buf[p++];
                if (p + (size_t)sl > rend) return 0;
                if (!rec_add_txt(r, buf + p, (size_t)sl)) return 0;
                p += (size_t)sl;
            }
        } else if (type == 1u) {
            if (rdlen != 4u) {
                // Malformed A rdata: skip the record without breaking others.
            } else {
                MdnsRec *r = model_new_rec(m);
                if (!r) return 0;
                memcpy(r->name, name, sizeof r->name);
                r->kind = MDNS_K_A;
                r->ttl = ttl;
                snprintf(r->ip, sizeof r->ip, "%u.%u.%u.%u",
                         (unsigned)buf[rstart], (unsigned)buf[rstart + 1u],
                         (unsigned)buf[rstart + 2u], (unsigned)buf[rstart + 3u]);
            }
        }
        // Unknown types (AAAA 28, NSEC 47, ...) are skipped.
        off = rend;
    }
    return 1;
}

// ---------------------------------------------------------------- JSON emit

static void sb_put_ip(Sb *s, const char *ip) {
    sb_putjson(s, ip);
}

static void sb_txt_kv(Sb *s, const MdnsRec *r) {
    sb_puts(s, "{");
    int emitted = 0;
    for (size_t i = 0; i < r->ntxt && emitted < MDNS_MAX_KV; i++) {
        const char *str = r->txt[i].s;
        size_t len = (size_t)r->txt[i].len;
        size_t eq = len;
        for (size_t j = 0; j < len; j++) {
            if (str[j] == '=') {
                eq = j;
                break;
            }
        }
        if (eq == len || eq == 0u) continue; // no '=', or empty key
        // Skip duplicate keys (first occurrence wins).
        int dup = 0;
        for (size_t k = 0; k < i; k++) {
            const char *prev = r->txt[k].s;
            size_t plen = (size_t)r->txt[k].len;
            size_t peq = plen;
            for (size_t j = 0; j < plen; j++) {
                if (prev[j] == '=') {
                    peq = j;
                    break;
                }
            }
            if (peq == eq && memcmp(prev, str, eq) == 0) {
                dup = 1;
                break;
            }
        }
        if (dup) continue;
        if (emitted) sb_putc(s, ',');
        emitted++;
        sb_putjson_n(s, str, eq);
        sb_putc(s, ':');
        sb_putjson_n(s, str + eq + 1u, len - eq - 1u);
    }
    sb_puts(s, "}");
}

static void sb_record(Sb *s, const MdnsRec *r) {
    sb_puts(s, "{\"name\":");
    sb_putjson(s, r->name);
    sb_puts(s, ",\"type\":");
    sb_putjson(s, mdns_kind_name(r->kind));
    sb_puts(s, ",\"ttl\":");
    sb_putu(s, (unsigned)r->ttl);
    switch (r->kind) {
        case MDNS_K_PTR:
            sb_puts(s, ",\"target\":");
            sb_putjson(s, r->target);
            break;
        case MDNS_K_SRV:
            sb_puts(s, ",\"port\":");
            sb_putu(s, (unsigned)r->port);
            sb_puts(s, ",\"target\":");
            sb_putjson(s, r->target);
            sb_puts(s, ",\"priority\":");
            sb_putu(s, (unsigned)r->priority);
            sb_puts(s, ",\"weight\":");
            sb_putu(s, (unsigned)r->weight);
            break;
        case MDNS_K_TXT:
            sb_puts(s, ",\"txt\":[");
            for (size_t i = 0; i < r->ntxt; i++) {
                if (i) sb_putc(s, ',');
                sb_putjson_n(s, r->txt[i].s, (size_t)r->txt[i].len);
            }
            sb_puts(s, "],\"kv\":");
            sb_txt_kv(s, r);
            break;
        case MDNS_K_A:
            sb_puts(s, ",\"ip\":");
            sb_put_ip(s, r->ip);
            break;
    }
    sb_putc(s, '}');
}

static void sb_services(Sb *s, const MdnsModel *m) {
    sb_puts(s, "[");
    int first = 1;
    for (size_t i = 0; i < m->n; i++) {
        const MdnsRec *ptr = &m->recs[i];
        if (ptr->kind != MDNS_K_PTR) continue;
        const char *target = ptr->target;
        const MdnsRec *srv = NULL;
        const MdnsRec *txt = NULL;
        const MdnsRec *a = NULL;
        for (size_t j = 0; j < m->n; j++) {
            const MdnsRec *r = &m->recs[j];
            if (r->kind == MDNS_K_SRV && !srv && ieq(r->name, target)) srv = r;
            if (r->kind == MDNS_K_TXT && !txt && ieq(r->name, target)) txt = r;
        }
        const char *host = srv ? srv->target : "";
        if (host[0]) {
            for (size_t j = 0; j < m->n; j++) {
                const MdnsRec *r = &m->recs[j];
                if (r->kind == MDNS_K_A && ieq(r->name, host)) {
                    a = r;
                    break;
                }
            }
        }
        const char *ip = a ? a->ip : "";
        const char *dot = strchr(target, '.');
        size_t ilen = dot ? (size_t)(dot - target) : strlen(target);
        if (ilen > MDNS_MAX_NAME) ilen = MDNS_MAX_NAME;
        char instance[MDNS_MAX_NAME + 1];
        memcpy(instance, target, ilen);
        instance[ilen] = 0;

        if (!first) sb_putc(s, ',');
        first = 0;
        sb_puts(s, "{\"instance\":");
        sb_putjson(s, instance);
        sb_puts(s, ",\"service\":");
        sb_putjson(s, ptr->name);
        sb_puts(s, ",\"host\":");
        sb_putjson(s, host);
        sb_puts(s, ",\"port\":");
        sb_putu(s, srv ? (unsigned)srv->port : 0u);
        sb_puts(s, ",\"ip\":");
        sb_putjson(s, ip);
        sb_puts(s, ",\"txt\":[");
        if (txt) {
            for (size_t k = 0; k < txt->ntxt; k++) {
                if (k) sb_putc(s, ',');
                sb_putjson_n(s, txt->txt[k].s, (size_t)txt->txt[k].len);
            }
        }
        sb_puts(s, "]}");
    }
    sb_puts(s, "]");
}

static void sb_result(Sb *s, const MdnsModel *m) {
    sb_puts(s, "{\"records\":[");
    for (size_t i = 0; i < m->n; i++) {
        if (i) sb_putc(s, ',');
        sb_record(s, &m->recs[i]);
    }
    sb_puts(s, "],\"services\":");
    sb_services(s, m);
    sb_puts(s, "}");
}

static int32_t sb_finish(Sb *s, char *out, int32_t cap) {
    if (s->oom || !s->p) {
        free(s->p);
        return -3;
    }
    int32_t len = (int32_t)s->len;
    if (s->len + 1u > (size_t)cap) {
        free(s->p);
        return -(len + 1);
    }
    memcpy(out, s->p, s->len + 1u);
    free(s->p);
    return len;
}

// ---------------------------------------------------------------- exports

int32_t mdns_parse_response(const uint8_t *buf, size_t len, char *out, int32_t cap) {
    if (!out || cap <= 0) return -1;
    if (!buf && len > 0u) return -1;

    MdnsModel m;
    model_init(&m);
    int ok = 0;
    if (buf && len >= 12u) ok = mdns_parse_packet(buf, len, &m);
    if (!ok) model_free(&m); // malformed/truncated -> empty result

    Sb s = {0};
    sb_result(&s, &m);
    model_free(&m);
    return sb_finish(&s, out, cap);
}

// Builds the wire-format QNAME for a dotted service/host name (trailing dot
// allowed). Returns 0 on an empty name, empty label, label > 63 bytes, or an
// encoded name longer than 255 bytes.
static int mdns_build_qname(const char *name, uint8_t *out, size_t outcap, size_t *outlen) {
    if (!name || !name[0] || !out) return 0;
    size_t n = strlen(name);
    if (n > 253u) return 0;
    size_t outpos = 0;
    size_t start = 0;
    size_t pos = 0;
    while (pos <= n) {
        if (pos == n || name[pos] == '.') {
            size_t l = pos - start;
            if (pos == n && l == 0u) break; // trailing dot
            if (l == 0u || l > 63u) return 0;
            if (outpos + 1u + l + 1u > outcap) return 0;
            out[outpos++] = (uint8_t)l;
            memcpy(out + outpos, name + start, l);
            outpos += l;
            start = pos + 1u;
        }
        pos++;
    }
    if (outpos + 1u > outcap) return 0;
    out[outpos++] = 0;
    if (outpos > 255u) return 0;
    *outlen = outpos;
    return 1;
}

static int rec_same(const MdnsRec *a, const MdnsRec *b) {
    if (a->kind != b->kind) return 0;
    if (!ieq(a->name, b->name)) return 0;
    switch (a->kind) {
        case MDNS_K_PTR: return ieq(a->target, b->target);
        case MDNS_K_SRV: return a->port == b->port && ieq(a->target, b->target);
        case MDNS_K_A: return strcmp(a->ip, b->ip) == 0;
        default: return 1; // TXT: dedupe by name+type (first wins)
    }
}

static int model_has_rec(const MdnsModel *m, const MdnsRec *r) {
    for (size_t i = 0; i < m->n; i++) {
        if (rec_same(&m->recs[i], r)) return 1;
    }
    return 0;
}

static void mdns_addr4(unsigned a, unsigned b, unsigned c, unsigned d,
                       struct in_addr *out) {
    unsigned char *p = (unsigned char *)&out->s_addr;
    p[0] = (unsigned char)a;
    p[1] = (unsigned char)b;
    p[2] = (unsigned char)c;
    p[3] = (unsigned char)d;
}

// Sends one mDNS query (qname + qtype) to 224.0.0.251:5353, collects replies
// for up to timeout_ms or MDNS_MAX_PACKETS packets, and merges deduped records
// into `out`. Returns 0 on success, negative on bad args/Winsock failure.
static int32_t mdns_collect(const char *qname_src, uint16_t qtype,
                            int32_t timeout_ms, MdnsModel *out) {
    if (!qname_src || !qname_src[0] || !out) return -1;
    if (timeout_ms < 0) return -1;
    if (timeout_ms < 1) timeout_ms = 1;
    if (timeout_ms > MDNS_MAX_TIMEOUT_MS) timeout_ms = MDNS_MAX_TIMEOUT_MS;

    uint8_t qname[256];
    size_t qname_len = 0;
    if (!mdns_build_qname(qname_src, qname, sizeof qname, &qname_len)) return -1;

    size_t qlen = 12u + qname_len + 4u;
    uint8_t query[12 + 256 + 4];
    if (qlen > sizeof query) return -1;
    memset(query, 0, sizeof query);
    // Header: id 0, flags 0, qdcount 1, an/ns/ar 0.
    query[4] = 0;
    query[5] = 1;
    memcpy(query + 12u, qname, qname_len);
    size_t qoff = 12u + qname_len;
    query[qoff] = (uint8_t)(qtype >> 8);
    query[qoff + 1u] = (uint8_t)(qtype & 0xFFu);
    query[qoff + 2u] = 0;
    query[qoff + 3u] = 1; // class IN

    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return -2;

    int32_t rc = 0;
    SOCKET sock = INVALID_SOCKET;
    uint8_t *rbuf = NULL;
    int joined = 0;

    sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == INVALID_SOCKET) {
        rc = -3;
        goto done;
    }

    struct sockaddr_in local;
    memset(&local, 0, sizeof local);
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_ANY);
    local.sin_port = 0;
    if (bind(sock, (struct sockaddr *)&local, sizeof local) != 0) {
        rc = -4;
        goto done;
    }

    {
        struct ip_mreq mreq;
        memset(&mreq, 0, sizeof mreq);
        mdns_addr4(224u, 0u, 0u, 251u, &mreq.imr_multiaddr);
        mreq.imr_interface.s_addr = htonl(INADDR_ANY);
        if (setsockopt(sock, IPPROTO_IP, IP_ADD_MEMBERSHIP,
                       (const char *)&mreq, sizeof mreq) == 0) {
            joined = 1;
        }
        // Join failure is tolerated: legacy unicast replies still arrive.
    }

    rbuf = (uint8_t *)malloc(65535u);
    if (!rbuf) {
        rc = -6;
        goto done;
    }

    {
        struct sockaddr_in to;
        memset(&to, 0, sizeof to);
        to.sin_family = AF_INET;
        to.sin_port = htons(5353);
        mdns_addr4(224u, 0u, 0u, 251u, &to.sin_addr);
        if (sendto(sock, (const char *)query, (int)qlen, 0,
                   (struct sockaddr *)&to, sizeof to) == SOCKET_ERROR) {
            rc = -5;
            goto done;
        }
    }

    {
        ULONGLONG start = GetTickCount64();
        int received = 0;
        while (received < MDNS_MAX_PACKETS) {
            ULONGLONG now = GetTickCount64();
            ULONGLONG elapsed = now - start;
            if (elapsed >= (ULONGLONG)timeout_ms) break;
            long rem = (long)((ULONGLONG)timeout_ms - elapsed);
            fd_set rfds;
            FD_ZERO(&rfds);
            FD_SET(sock, &rfds);
            struct timeval tv;
            tv.tv_sec = rem / 1000;
            tv.tv_usec = (rem % 1000) * 1000;
            int sr = select(0, &rfds, NULL, NULL, &tv);
            if (sr <= 0) break;
            struct sockaddr_in from;
            int fromlen = (int)sizeof from;
            int n = recvfrom(sock, (char *)rbuf, 65535, 0,
                             (struct sockaddr *)&from, &fromlen);
            if (n <= 0) continue;
            received++;
            MdnsModel tmp;
            model_init(&tmp);
            if (mdns_parse_packet(rbuf, (size_t)n, &tmp)) {
                for (size_t i = 0; i < tmp.n; i++) {
                    if (!model_has_rec(out, &tmp.recs[i])) {
                        if (!model_append_copy(out, &tmp.recs[i])) {
                            model_free(&tmp);
                            rc = -6;
                            goto done;
                        }
                    }
                }
            }
            model_free(&tmp);
        }
    }

done:
    free(rbuf);
    if (sock != INVALID_SOCKET) {
        if (joined) {
            struct ip_mreq mreq;
            memset(&mreq, 0, sizeof mreq);
            mdns_addr4(224u, 0u, 0u, 251u, &mreq.imr_multiaddr);
            mreq.imr_interface.s_addr = htonl(INADDR_ANY);
            setsockopt(sock, IPPROTO_IP, IP_DROP_MEMBERSHIP,
                       (const char *)&mreq, sizeof mreq);
        }
        closesocket(sock);
    }
    WSACleanup();
    return rc;
}

int32_t mdns_browse(const char *service_name, int32_t timeout_ms, char *out, int32_t cap) {
    if (!out || cap <= 0) return -1;
    if (!service_name || !service_name[0]) return -1;

    MdnsModel m;
    model_init(&m);
    int32_t rc = mdns_collect(service_name, 12u, timeout_ms, &m);
    if (rc < 0) {
        model_free(&m);
        return rc;
    }
    Sb s = {0};
    sb_result(&s, &m);
    model_free(&m);
    return sb_finish(&s, out, cap);
}

// Resolves a hostname with a single A query; returns {"ip":"..."} or
// {"ip":""} when no A record arrives before the timeout.
int32_t mdns_resolve(const char *hostname, int32_t timeout_ms, char *out, int32_t cap) {
    if (!out || cap <= 0) return -1;
    if (!hostname || !hostname[0]) return -1;

    MdnsModel m;
    model_init(&m);
    int32_t rc = mdns_collect(hostname, 1u, timeout_ms, &m);
    if (rc < 0) {
        model_free(&m);
        return rc;
    }
    char want[MDNS_MAX_NAME + 1];
    size_t hl = strlen(hostname);
    while (hl > 0u && hostname[hl - 1u] == '.') hl--;
    if (hl > MDNS_MAX_NAME) hl = MDNS_MAX_NAME;
    memcpy(want, hostname, hl);
    want[hl] = 0;

    const char *ip = "";
    for (size_t i = 0; i < m.n; i++) {
        if (m.recs[i].kind == MDNS_K_A && ieq(m.recs[i].name, want)) {
            ip = m.recs[i].ip;
            break;
        }
    }
    Sb s = {0};
    sb_puts(&s, "{\"ip\":");
    sb_putjson(&s, ip);
    sb_puts(&s, "}");
    model_free(&m);
    return sb_finish(&s, out, cap);
}
