/* Probe for oxl#321: task_release_frame must orphan the frame's
 * cur_scope chain on EVERY exit — a drain-time defer trap marks only
 * from t->scope upward, so the inner chain stays unmarked unless the
 * release walk runs regardless of `trapped`. */
#define main oxl_prog_main /* rt.c's entry — this TU has its own */
#include "../../runtime/rt.c"
#undef main
#include <assert.h>
#include <stdio.h>

/* emitted-program symbols rt.c references */
const RtTypeDesc o_desc_tab[] = {{0}};
const int64_t o_desc_tab_n = 1;
void oxl_main(void) {}

static int polls(RtFrame *fr, RtTask *t) {
    (void)fr; (void)t;
    return RT_PENDING;
}

static void probe_tls(RtScope *s) {
    /* rt_alloc follows the separate allocation cursor; probes that
     * hand-install a lexical scope must move both or allocations land
     * in the wrong arena. */
    tls_scope = s;
    tls_alloc_scope = s;
}

static RtTask *mk_task_in(RtScope *s) {
    probe_tls(s);
    RtFrame *fr = rt_task_new(polls, 128);
    RtTask *t = ((RtTask *)fr) - 1;
    t->started = 1;
    tls_task = t;
    return t;
}

#ifndef _WIN32 /* pthread symbols exist only on the POSIX leg */
static void *task_release_frame_1(void *v) {
    task_release_frame(v, 1);
    return NULL;
}
#endif

int main(void) {
    /* case 1: drain-time trap — inner (pending==0) must orphan+teardown */
    {
        probe_tls(NULL);
        RtScope base, outer, inner;
        rt_scope_enter(&base);
        rt_scope_enter(&outer);
        RtTask *t = mk_task_in(&outer);
        rt_scope_enter(&inner);   /* owner=t, parent=outer */
        t->frame->cur_scope = &inner;
        tls_task = NULL;
        task_release_frame(t, 1);
        assert(inner.orphan == 1 && "inner must be orphan-marked");
        assert(inner.dead == 1 && "pending==0 orphan tears down inline");
        printf("case1 drain-trap orphan ok\n");
    }

    /* case 2: live child — orphan keeps pending, frame hold taken */
    {
        probe_tls(NULL);
        RtScope base, outer, inner;
        rt_scope_enter(&base);
        rt_scope_enter(&outer);
        RtTask *t = mk_task_in(&outer);
        rt_scope_enter(&inner);
        inner.pending = 1; /* a spawned child still lives inside */
        t->frame->cur_scope = &inner;
        tls_task = NULL;
        task_release_frame(t, 1);
        assert(inner.orphan == 1);
        assert(inner.dead == 0 && "live orphan stays for its children");
        /* orphan hold: task outlives this settle until child drains */
        assert(t->holds == 1 && "run ref dropped, orphan hold remains");
        printf("case2 live-orphan hold ok\n");
        /* simulate the last child settling: scope_done drains it */
        scope_done(&inner);       /* pending 1->0 -> orphan drain */
        assert(inner.dead == 1);
        printf("case2 orphan drain ok\n");
    }

    /* case 3: post-poll-trap — cur_scope already torn down (dead,
     * parent NULL'd, mutex destroyed): the walk must not touch it */
    {
        probe_tls(NULL);
        RtScope base, outer, inner;
        rt_scope_enter(&base);
        rt_scope_enter(&outer);
        RtTask *t = mk_task_in(&outer);
        rt_scope_enter(&inner);
        t->frame->cur_scope = &inner;
        tls_task = NULL;
        /* simulate rt_trap's inline teardown of the whole chain */
        scope_teardown(&inner);   /* mu destroyed — walk must skip */
        task_release_frame(t, 1); /* must return without locking inner.mu */
        printf("case3 dead-scope skip ok\n");
    }

    /* case 4: baseline clean/cancel exit still walks (regression) */
    {
        probe_tls(NULL);
        RtScope base, outer, inner;
        rt_scope_enter(&base);
        rt_scope_enter(&outer);
        RtTask *t = mk_task_in(&outer);
        rt_scope_enter(&inner);
        t->frame->cur_scope = &inner;
        tls_task = NULL;
        task_release_frame(t, 0);
        assert(inner.orphan == 1 && inner.dead == 1);
        printf("case4 clean-exit walk ok\n");
    }

    /* case 5: deeper chain — inner + inner2 both orphan */
    {
        probe_tls(NULL);
        RtScope base, outer, inner, inner2;
        rt_scope_enter(&base);
        rt_scope_enter(&outer);
        RtTask *t = mk_task_in(&outer);
        rt_scope_enter(&inner);
        rt_scope_enter(&inner2);
        t->frame->cur_scope = &inner2; /* innermost */
        tls_task = NULL;
        task_release_frame(t, 1);
        assert(inner2.orphan == 1 && inner2.dead == 1);
        assert(inner.orphan == 1 && inner.dead == 1);
        printf("case5 nested chain ok\n");
    }

    /* case 6: already-armed live orphan (rt_trap's earlier mark) —
     * the walk must NOT re-mark: the owner hold is one-per-scope,
     * scope_orphan_free drops exactly once */
    {
        probe_tls(NULL);
        RtScope base, outer, inner;
        rt_scope_enter(&base);
        rt_scope_enter(&outer);
        RtTask *t = mk_task_in(&outer);
        rt_scope_enter(&inner);
        /* simulate rt_trap's armed live orphan: flag + owner hold +
         * one real pending child */
        inner.orphan = 1;
        inner.cancel = 1;
        task_ref(t);
        inner.pending = 1;
        t->frame->cur_scope = &inner;
        tls_task = NULL;
        task_release_frame(t, 1);
        /* run ref consumed by release; exactly the rt_trap hold stays —
         * a second task_ref here would strand the task+frame forever */
        assert(t->holds == 1 && "pre-armed orphan must not re-hold");
        scope_done(&inner);       /* child drain: pending->0 */
        assert(inner.dead == 1);
        printf("case6 armed-orphan skip ok\n");
    }

    /* case 7: dead but still LINKED (mid-teardown: dead committed under
     * s->mu before scope_unlink runs) — recheck under x->mu must skip */
    {
        probe_tls(NULL);
        RtScope base, outer, inner;
        rt_scope_enter(&base);
        rt_scope_enter(&outer);
        RtTask *t = mk_task_in(&outer);
        rt_scope_enter(&inner);
        t->frame->cur_scope = &inner;
        tls_task = NULL;
        oxl_mu_lock(&inner.mu);
        inner.dead = 1;           /* teardown committed; unlink pending */
        oxl_mu_unlock(&inner.mu);
        task_release_frame(t, 1); /* must skip inner, not re-tear down */
        assert(inner.orphan == 0 && "dead scope is never re-marked");
        scope_teardown(&inner);   /* finish the teardown once */
        printf("case7 dead-linked skip ok\n");
    }

    /* case 8: never-linked live scope (entered under an already-dead
     * parent — s->parent stays NULL): the walk must still orphan it
     * and tear it down inline */
    {
        probe_tls(NULL);
        RtScope base, outer, inner;
        rt_scope_enter(&base);
        rt_scope_enter(&outer);
        RtTask *t = mk_task_in(&outer);
        scope_teardown(&outer);   /* parent dead before inner enters */
        rt_scope_enter(&inner);   /* sees p->dead → s->parent = NULL */
        assert(inner.parent == NULL && inner.dead == 0);
        t->frame->cur_scope = &inner;
        tls_task = NULL;
        task_release_frame(t, 1);
        assert(inner.orphan == 1 && inner.dead == 1);
        printf("case8 never-linked orphan ok\n");
    }

    /* case 9 (oxl#325): a linked susp-call child frame parked in its
     * own inner scope — the walk must orphan the child's chain, and
     * the spine must stay malloc'd until the last orphan hold drops:
     * the scope is an inline field of the separately-malloc'd frame,
     * so an early free(c) frees a live scope. */
    {
        probe_tls(NULL);
        RtScope base, outer, callsite;
        rt_scope_enter(&base);
        rt_scope_enter(&outer);
        RtTask *t = mk_task_in(&outer);
        rt_scope_enter(&callsite);
        t->frame->cur_scope = &callsite;
        /* layout-faithful child: scope is a field of the frame block */
        struct cframe { RtFrame h; RtScope sc; } *cp = calloc(1, sizeof *cp);
        rt_scope_enter(&cp->sc);          /* parent = callsite */
        cp->h.cur_scope = &cp->sc;
        t->frame->child = &cp->h;
        probe_tls(&callsite);
        tls_task = NULL;
        task_ref(t);                      /* keep t+frame readable post-release */
        task_release_frame(t, 1);
        assert(cp->sc.orphan == 1 && "child-frame scope must orphan");
        assert(cp->sc.dead == 1);
        assert(t->frame->child == &cp->h && "spine stays linked until unref");
        task_unref(t);                    /* last hold: spine + task free */
        printf("case9 child-frame orphan ok\n");
    }

    /* case 10: nested spine — grandchild's chain tops at a scope the
     * child's walk already marked; both must orphan */
    {
        probe_tls(NULL);
        RtScope base, outer, callsite;
        rt_scope_enter(&base);
        rt_scope_enter(&outer);
        RtTask *t = mk_task_in(&outer);
        rt_scope_enter(&callsite);
        t->frame->cur_scope = &callsite;
        struct cframe { RtFrame h; RtScope sc; } *cp = calloc(1, sizeof *cp);
        rt_scope_enter(&cp->sc);          /* child-level scope */
        struct cframe *gp = calloc(1, sizeof *gp);
        rt_scope_enter(&gp->sc);          /* grandchild: parent = cp->sc */
        gp->h.cur_scope = &gp->sc;
        cp->h.cur_scope = &cp->sc;
        cp->h.child = &gp->h;
        t->frame->child = &cp->h;
        probe_tls(&callsite);
        tls_task = NULL;
        task_ref(t);
        task_release_frame(t, 1);
        assert(gp->sc.orphan == 1 && gp->sc.dead == 1);
        assert(cp->sc.orphan == 1 && cp->sc.dead == 1);
        task_unref(t);
        printf("case10 grandchild spine ok\n");
    }

    /* case 11: child-frame scope with a live pending task — orphan
     * keeps pending (task hold taken), the spine survives the release
     * so the late scope_done lands on live memory, then drains */
    {
        probe_tls(NULL);
        RtScope base, outer, callsite;
        rt_scope_enter(&base);
        rt_scope_enter(&outer);
        RtTask *t = mk_task_in(&outer);
        rt_scope_enter(&callsite);
        t->frame->cur_scope = &callsite;
        struct cframe { RtFrame h; RtScope sc; } *cp = calloc(1, sizeof *cp);
        rt_scope_enter(&cp->sc);
        cp->sc.pending = 1;              /* task spawned inside it lives */
        cp->h.cur_scope = &cp->sc;
        t->frame->child = &cp->h;
        probe_tls(&callsite);
        tls_task = NULL;
        task_ref(t);
        task_release_frame(t, 1);
        assert(cp->sc.orphan == 1);
        assert(cp->sc.dead == 0 && "live orphan stays for its children");
        /* the scope's frame is still allocated — the orphan hold keeps
         * t (and the spine) alive — so this late settle writes live
         * memory, not a freed block */
        scope_done(&cp->sc);             /* late child settle: pending->0 */
        assert(cp->sc.dead == 1);
        task_unref(t);                    /* orphan hold already dropped;
                                            * this frees t + the spine */
        printf("case11 child live-orphan drain ok\n");
    }

    /* case 12: stale join_task on the walked chain — a task cancelled
     * while parked at rt_scope_join_poll leaves its registration
     * behind; scope_done prefers join_task over the orphan drain and
     * would park_claim the released task, so the scope never drains.
     * The walk must clear it before arming the orphan. */
    {
        probe_tls(NULL);
        RtScope base, outer, inner;
        rt_scope_enter(&base);
        rt_scope_enter(&outer);
        RtTask *t = mk_task_in(&outer);
        rt_scope_enter(&inner);
        inner.pending = 1;      /* a spawned child still lives inside */
        inner.join_task = t;    /* stale registration naming the settler */
        t->frame->cur_scope = &inner;
        tls_task = NULL;
        task_release_frame(t, 1);
        assert(inner.orphan == 1);
        assert(inner.join_task == NULL && "stale joiner must be cleared");
        assert(inner.dead == 0 && "live orphan stays for its children");
        scope_done(&inner);       /* child drain: pending->0 -> orphan drain */
        assert(inner.dead == 1 && "orphan drain, not a stale-joiner wake");
        printf("case12 stale-joiner drain ok\n");
    }

    /* case 13: heap scope (rt_scope_new) on the walked chain — the
     * struct is a bump allocation in the enclosing scope's arena, so
     * creation took a pending hold on it; teardown must drop that hold
     * and the walk's ancestor pin must keep `up` live through the
     * chain reads (outer stays live: it is t->scope, never marked). */
    {
        probe_tls(NULL);
        RtScope base, outer;
        rt_scope_enter(&base);
        rt_scope_enter(&outer);
        RtTask *t = mk_task_in(&outer);
        probe_tls(&outer);
        RtScope *hs = rt_scope_new();
        assert(hs->parent == &outer && hs->arena_owner == &outer);
        assert(outer.pending == 1 && "arena hold on the owner");
        t->frame->cur_scope = hs;
        probe_tls(NULL);
        tls_task = NULL;
        task_release_frame(t, 1);
        /* outer is live, so its arena — and hs's struct — are still
         * allocated: reading them here is not UAF */
        assert(hs->orphan == 1 && hs->dead == 1);
        assert(outer.orphan == 0 && outer.dead == 0);
        assert(outer.pending == 0 && "arena hold + walk pin both dropped");
        printf("case13 heap-scope chain ok\n");
    }

#ifndef _WIN32 /* needs pthreads — POSIX-only leg */
    /* case 14: two sibling tasks settle CONCURRENTLY with a shared
     * ancestor (both spawn scopes are S) — ancestor pins must be
     * walk-private. link_mu serializes the mark section, so a staged
     * mid-walk stall can't interleave two walks (the stalled walk
     * still holds it); run the settles truly in parallel across many
     * rounds instead. A scratch link field on RtScope would let one
     * walk's writes truncate the other's hold list — stranded pins
     * (pending stuck, join hangs) or double-drops (premature
     * pending->0 teardown under a still-walking reader). */
    for (int r = 0; r < 5000; r++) {
        probe_tls(NULL);
        RtScope base, shared;
        rt_scope_enter(&base);
        rt_scope_enter(&shared);
        probe_tls(&shared);
        RtTask *t1 = mk_task_in(&shared);
        RtScope a1, a2;
        rt_scope_enter(&a1);          /* owner t1, parent shared */
        rt_scope_enter(&a2);          /* parent a1 */
        t1->frame->cur_scope = &a2;
        RtTask *t2 = mk_task_in(&shared);
        RtScope b1, mid;
        rt_scope_enter(&b1);          /* owner t2, parent shared */
        rt_scope_enter(&mid);         /* parent b1 */
        t2->frame->cur_scope = &mid;
        probe_tls(NULL);
        tls_task = NULL;
        pthread_t pb;
        pthread_create(&pb, NULL, task_release_frame_1, t2);
        task_release_frame(t1, 1);
        pthread_join(pb, NULL);
        assert(a2.dead == 1 && a1.dead == 1 && b1.dead == 1);
        assert(mid.orphan == 1 && mid.dead == 1);
        assert(mid.pending == 0 && b1.pending == 0 &&
               "every pin dropped exactly once");
        assert(shared.dead == 0 && shared.orphan == 0);
        assert(shared.pending == 0 && "both walks' pins on shared dropped");
    }
    printf("case14 concurrent shared-ancestor pins ok\n");
#endif

    /* case 15: a child frame's cur_scope IS a heap scope torn down by
     * the parent's own walk — if pins dropped at walk end, dropping
     * E's pin drains it and frees the arena holding H before the
     * child's walk reads H->parent. Pins must outlive EVERY frame's
     * walk in the settle. (Distinguishes under ASan: buggy ordering
     * reads freed arena memory.) */
    {
        probe_tls(NULL);
        RtScope base, outer, E;
        rt_scope_enter(&base);
        rt_scope_enter(&outer);
        RtTask *t = mk_task_in(&outer);
        rt_scope_enter(&E);               /* parent = outer */
        probe_tls(&E);
        RtScope *H = rt_scope_new();      /* heap scope in E's arena */
        t->frame->cur_scope = H;          /* parent chain: H -> E -> outer */
        /* child frame suspended at the same callsite scope */
        RtFrame *cf = calloc(1, sizeof *cf);
        cf->cur_scope = H;
        t->frame->child = cf;
        probe_tls(NULL);
        tls_task = NULL;
        task_release_frame(t, 1);
        /* the child walk ran over H before E's arena could free it;
         * E's orphan drain lands at the settle-end pin drop. H is
         * freed memory now — don't read it. */
        assert(E.dead == 1 && "orphan drain ran at the deferred drop");
        assert(E.pending == 0 && "pin + arena holds all dropped");
        assert(outer.dead == 0);
        printf("case15 cross-walk arena hold ok\n");
    }

    /* case 16: trap while parked inside heap scopes — rt_trap's
     * temp-drop pass tears orphans down inline and can free the arena
     * holding the chain BEFORE the settle's release walk reads it.
     * The release walk must run inside rt_trap while temp refs still
     * pin every marked scope. (Buggy ordering: the post-longjmp walk
     * reads freed arena memory — ASan-visible.) */
    {
        probe_tls(NULL);
        RtScope base, outer, E;
        rt_scope_enter(&base);
        rt_scope_enter(&outer);
        RtTask *t = mk_task_in(&outer);
        rt_scope_enter(&E);             /* parent = outer */
        probe_tls(&E);
        RtScope *H = rt_scope_new();    /* heap scope in E's arena */
        probe_tls(H);
        RtScope *H2 = rt_scope_new();   /* innermost, same arena */
        t->frame->cur_scope = H2;       /* chain: H2 -> H -> E -> outer */
        tls_task = t;
        if (setjmp(tls_jb) == 0)
            rt_trap(99);                /* marks, wakes, walks, drops */
        /* landed: temp refs dropped — under the buggy ordering E's
         * arena (holding H and H2) is already freed */
        task_release_frame(t, 1);
        assert(E.dead == 1 && "orphan drain ran at the temp drop");
        assert(E.pending == 0);
        assert(outer.dead == 0);
        printf("case16 trap-path arena hold ok\n");
    }

    printf("probe_321: all cases pass\n");
    return 0;
}
