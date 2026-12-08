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

static RtTask *mk_task_in(RtScope *s) {
    tls_scope = s;
    RtFrame *fr = rt_task_new(polls, 128);
    RtTask *t = ((RtTask *)fr) - 1;
    t->started = 1;
    tls_task = t;
    return t;
}

int main(void) {
    /* case 1: drain-time trap — inner (pending==0) must orphan+teardown */
    {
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
     * own inner scope — the walk must orphan the child's chain before
     * free(c), else a late scope_done writes into freed frame memory */
    {
        RtScope base, outer, callsite, cinner;
        rt_scope_enter(&base);
        rt_scope_enter(&outer);
        RtTask *t = mk_task_in(&outer);
        rt_scope_enter(&callsite);        /* parent's inner scope */
        t->frame->cur_scope = &callsite;
        rt_scope_enter(&cinner);          /* child's scope: parent=callsite */
        RtFrame *c = calloc(1, sizeof(RtFrame));
        c->cur_scope = &cinner;
        t->frame->child = c;
        tls_task = NULL;
        task_release_frame(t, 1);
        assert(cinner.orphan == 1 && "child-frame scope must orphan");
        assert(cinner.dead == 1);
        assert(t->frame->child == NULL);
        printf("case9 child-frame orphan ok\n");
    }

    /* case 10: nested spine — grandchild's chain tops at a scope the
     * child's walk already marked; both must orphan */
    {
        RtScope base, outer, callsite, cinner, gcinner;
        rt_scope_enter(&base);
        rt_scope_enter(&outer);
        RtTask *t = mk_task_in(&outer);
        rt_scope_enter(&callsite);
        t->frame->cur_scope = &callsite;
        rt_scope_enter(&cinner);          /* child-level scope */
        rt_scope_enter(&gcinner);         /* grandchild: parent=cinner */
        RtFrame *gc = calloc(1, sizeof(RtFrame));
        gc->cur_scope = &gcinner;
        RtFrame *c = calloc(1, sizeof(RtFrame));
        c->cur_scope = &cinner;
        c->child = gc;
        t->frame->child = c;
        tls_task = NULL;
        task_release_frame(t, 1);
        assert(gcinner.orphan == 1 && gcinner.dead == 1);
        assert(cinner.orphan == 1 && cinner.dead == 1);
        printf("case10 grandchild spine ok\n");
    }

    /* case 11: child-frame scope with a live pending task — orphan
     * keeps pending (frame hold taken), late scope_done drains it */
    {
        RtScope base, outer, callsite, cinner;
        rt_scope_enter(&base);
        rt_scope_enter(&outer);
        RtTask *t = mk_task_in(&outer);
        rt_scope_enter(&callsite);
        t->frame->cur_scope = &callsite;
        rt_scope_enter(&cinner);
        cinner.pending = 1;              /* task spawned inside it lives */
        RtFrame *c = calloc(1, sizeof(RtFrame));
        c->cur_scope = &cinner;
        t->frame->child = c;
        tls_task = NULL;
        task_release_frame(t, 1);
        assert(cinner.orphan == 1);
        assert(cinner.dead == 0 && "live orphan stays for its children");
        scope_done(&cinner);             /* late child settle: pending->0 */
        assert(cinner.dead == 1);
        printf("case11 child live-orphan drain ok\n");
    }

    printf("probe_321: all cases pass\n");
    return 0;
}
