/* Probe for the ADR-0037 strcat cap-table: a registered buffer freed
 * mid-scope must drop its {ptr->cap} grant. Scope teardown is not the
 * only death path — scope-tracked heap blocks are individually
 * freeable (rt_free / rt_str_free / chan drop_elem). Without the drop
 * the table keeps authorizing in-place writes on a dead address, and
 * any unrelated allocation landing there gets clobbered past its real
 * capacity. */
#define main rt_entry_main /* rt.c's entry — this TU has its own */
#include "../../runtime/rt.c"
#undef main
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* emitted-program symbols rt.c references */
const RtTypeDesc o_desc_tab[] = {{0}};
const int64_t o_desc_tab_n = 1;
void oxl_main(void) {}

#ifndef __has_feature
#define __has_feature(x) 0
#endif
#if defined(__SANITIZE_ADDRESS__) || __has_feature(address_sanitizer) || \
    __has_feature(undefined_behavior_sanitizer)
#define PROBE_SAN 1
#else
#define PROBE_SAN 0
#endif

static int entry_for(const char *p) {
    RtCapEntry *e = rt_cap_tab[rt_cap_bucket(p)];
    for (; e; e = e->hnext)
        if (e->ptr == p) return 1;
    return 0;
}

int main(void) {
    RtScope sc;
    rt_scope_enter(&sc);
    /* materialize the lazy arena first (arena_buf stays NULL until the
     * first alloc), then exhaust it so the strcat buffer heap-tracks —
     * only hscope-listed blocks are freeable mid-scope */
    rt_alloc(16);
    while (sc.arena_off + (16 * 1024 + (int64_t)sizeof(ObjHdr)) <= sc.arena_cap)
        rt_alloc(16 * 1024);
    {
        int64_t rem;
        while ((rem = sc.arena_cap - sc.arena_off - (int64_t)sizeof(ObjHdr)) > 32)
            rt_alloc(rem - 32);
    }

    char *seed = malloc(4096);
    memset(seed, 's', 4096);
    OxlStr s = rt_strcat((OxlStr){seed, 64}, (OxlStr){seed, 64});
    while (s.n < 8192) s = rt_strcat(s, (OxlStr){seed, 4096});
    const char *sp = s.p;
    int64_t sn = s.n;

    if (!entry_for(sp)) { printf("SETUP FAIL: buffer not registered\n"); return 2; }
    if (!((ObjHdr *)sp - 1)->hscope) { printf("SETUP FAIL: not heap-tracked\n"); return 2; }

    rt_free((void *)s.p);
    if (entry_for(sp)) { printf("FAIL: cap grant survives rt_free\n"); return 1; }

#if !PROBE_SAN
    /* a stale OxlStr value concatenated afterward must take the
     * fresh-copy path — no in-place write through a dead grant. The
     * copy itself reads a.p, which is expected-dead memory under a
     * sanitizer, so this half runs on plain builds only. */
    OxlStr r = rt_strcat(s, rt_str("x"));
    if (r.n != sn + 1 || r.p[sn] != 'x') { printf("FAIL: concat result wrong\n"); return 1; }
#endif
    printf("strcap_drop: pass\n");
    return 0;
}
