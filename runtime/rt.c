/* oxl runtime — v0 implementation. See docs/semantics/. */
#define _DEFAULT_SOURCE /* keep POSIX/BSD decls visible under strict -std */
#include "rt.h"
#ifndef _WIN32
#include <arpa/inet.h>
#endif
#include <errno.h>
#include <math.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <sys/socket.h>
#include <sys/un.h>
#include <netdb.h>
#endif
#ifdef _WIN32
/* AF_UNIX lives in <afunix.h> on Win10-SDK toolchains; older MinGW
 * ships no such header, so spell the ABI then — WinSock's sockaddr_un
 * is layout-identical to POSIX ({u16 family; char path[108]}). The
 * struct is ours whenever the header wasn't: ws2def.h may define the
 * AF_UNIX constant without ever declaring the sockaddr form. */
#if defined(__has_include)
#if __has_include(<afunix.h>)
#include <afunix.h>
#define OXL_HAVE_AFUNIX_H 1
#endif
#endif
#ifndef OXL_HAVE_AFUNIX_H
#ifndef AF_UNIX
#define AF_UNIX 1
#endif
struct sockaddr_un { ADDRESS_FAMILY sun_family; char sun_path[108]; };
#endif
#endif
/* ENAMETOOLONG is POSIX-only in some errno.h spellings (older MSVC);
 * the value only needs to be a stable nonzero code — callers see the
 * -errno surface, never the literal */
#ifndef ENAMETOOLONG
#define ENAMETOOLONG 38
#endif
#include <time.h>
#ifndef _WIN32
#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
#include <sys/stat.h>
#ifndef _WIN32
#include <sys/ioctl.h>
#include <termios.h>
#endif
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
#ifdef _WIN32
#include <aclapi.h>
#include <sddl.h>
#endif

#define ARENA_CAP (1 << 20)

/* ---------------- allocation & checks ---------------- */

_Thread_local RtScope *tls_scope;
/* allocation cursor: normally tls_scope, but a return in a scope-draining
 * path redirects it to the surviving parent so result backing outlives
 * the drain. Keeping it separate from tls_scope preserves the live
 * lexical chain that cancellation cleanup walks. */
static _Thread_local RtScope *tls_alloc_scope;
static _Thread_local RtTask *tls_task;

/* raw-allocation policy: runtime internals abort on OOM like alloc_in —
 * no NULL returns to unchecked call sites */
static void *xmalloc(size_t n) {
    void *p = malloc(n);
    if (!p && n) { fprintf(stderr, "oxl: out of memory (%zu bytes)\n", n); abort(); }
    return p;
}
static void *xcalloc(size_t n, size_t sz) {
    void *p = calloc(n, sz);
    if (!p && n && sz) { fprintf(stderr, "oxl: out of memory (%zu bytes)\n", n * sz); abort(); }
    return p;
}
static void *xrealloc(void *p, size_t n) {
    void *q = realloc(p, n);
    if (!q && n) { fprintf(stderr, "oxl: out of memory (%zu bytes)\n", n); abort(); }
    return q;
}

#ifdef _WIN32
/* high tag bit marks GetLastError codes in the int64 error channel —
 * rt_errstr decodes via FormatMessage; untagged values stay errno */
#define RT_GLE_TAG ((int64_t)1 << 30)
#define RT_GLE() (-((int64_t)GetLastError() | RT_GLE_TAG))
#endif

static ObjHdr *hdr_of(void *obj) { return ((ObjHdr *)obj) - 1; }

/* alloc counters for the WI-0052 own-alloc audit (compile with
 * -DOXL_RT_STATS): per-class totals dumped at exit — the "alloc
 * counters on `oxl build` self-emit" gate. Zero cost when off. */
#ifdef OXL_RT_STATS
static int64_t rt_stats_own_n, rt_stats_own_b;     /* own=1 mallocs */
static int64_t rt_stats_arena_n, rt_stats_arena_b; /* arena bumps */
static int64_t rt_stats_heap_n, rt_stats_heap_b;   /* arena-miss, scope-tracked */
static int64_t rt_stats_unscoped_n;                /* non-own, no scope */
static int64_t rt_stats_free_n;                    /* explicit rt_free, heap blocks */
static int64_t rt_stats_bulk_n;                    /* scope_heap_free drains */
static void rt_stats_dump(void) {
    fprintf(stderr,
        "rt_stats: own=%lld (%lldB) arena=%lld (%lldB) heapmiss=%lld (%lldB)"
        " unscoped=%lld rt_free=%lld bulkfree=%lld\n",
        (long long)rt_stats_own_n, (long long)rt_stats_own_b,
        (long long)rt_stats_arena_n, (long long)rt_stats_arena_b,
        (long long)rt_stats_heap_n, (long long)rt_stats_heap_b,
        (long long)rt_stats_unscoped_n,
        (long long)rt_stats_free_n, (long long)rt_stats_bulk_n);
}
static void rt_stats_arm(void) {
    static int armed;
    if (__sync_bool_compare_and_swap(&armed, 0, 1)) atexit(rt_stats_dump);
}
#endif

static void *alloc_in(RtScope *s, int64_t size, int own) {
    size = (size + 15) & ~15LL;
    int64_t total = size + sizeof(ObjHdr);
    ObjHdr *h;
    /* several tasks can share one scope arena — the bump must be an
     * atomic claim or two allocs can land on the same offset */
    int64_t off = -1;
    if (!own && s && !s->dead) {
        char *abuf = __atomic_load_n(&s->arena_buf, __ATOMIC_ACQUIRE);
        if (!abuf) {
            /* lazy arena: rt_scope_enter leaves arena_buf NULL so a
             * scope that never allocates costs no ARENA_CAP malloc —
             * implicit per-iteration wraps (WI-0050) can run ~10^6
             * enter/leave pairs around scalar loops. The first alloc
             * claims it under s->mu — the lock the heap-list path
             * already takes; join waits on pending, so teardown can't
             * free the struct while an alloc is inside this scope. */
            oxl_mu_lock(&s->mu);
            abuf = s->arena_buf;
            if (!abuf) {
                abuf = xmalloc(ARENA_CAP);
                /* readers load arena_cap with ACQUIRE independently of
                 * arena_buf — a plain store here is a formal data race
                 * on weakly-ordered targets even though the buf release
                 * below happens to publish it today */
                __atomic_store_n(&s->arena_cap, ARENA_CAP, __ATOMIC_RELEASE);
                /* release-publish after cap is initialized: readers use
                 * acquire loads and never take s->mu */
                __atomic_store_n(&s->arena_buf, abuf, __ATOMIC_RELEASE);
            }
            oxl_mu_unlock(&s->mu);
        }
        int64_t acap = __atomic_load_n(&s->arena_cap, __ATOMIC_ACQUIRE);
        /* CAS claim, not fetch-and-add: a blind add can push arena_off
         * past cap (the pre-check raced a sibling claim), and the
         * overshoot can't be rolled back — subtracting would drop the
         * bump pointer below another thread's in-flight claim and
         * overlap live allocations. Claiming only what fits keeps the
         * counter monotonic AND leaves no permanent inflation. */
        int64_t aoff = __atomic_load_n(&s->arena_off, __ATOMIC_RELAXED);
        while (aoff + total <= acap) {
            if (__sync_bool_compare_and_swap(&s->arena_off, aoff, aoff + total)) {
                off = aoff;
                break;
            }
            aoff = __atomic_load_n(&s->arena_off, __ATOMIC_RELAXED);
        }
    }
    if (off >= 0) {
        h = (ObjHdr *)(__atomic_load_n(&s->arena_buf, __ATOMIC_ACQUIRE) + off);
        h->arena = 1;
        h->hscope = NULL;
#ifdef OXL_RT_STATS
        __sync_fetch_and_add(&rt_stats_arena_n, 1);
        __sync_fetch_and_add(&rt_stats_arena_b, total);
#endif
    } else {
        h = malloc(total);
        if (!h) { fprintf(stderr, "oxl: out of memory (%lld bytes)\n", (long long)total); abort(); }
        h->arena = 0;
        h->hscope = NULL;
        /* non-own allocs that miss the arena are still scope-lived:
         * track them so join_scope frees them with the arena */
        if (!own && s && !s->dead) {
            oxl_mu_lock(&s->mu);
            h->hscope = s;
            h->hnext = s->heap;
            s->heap = h;
            oxl_mu_unlock(&s->mu);
        }
#ifdef OXL_RT_STATS
        rt_stats_arm();
        if (own) {
            __sync_fetch_and_add(&rt_stats_own_n, 1);
            __sync_fetch_and_add(&rt_stats_own_b, total);
        } else if (s) {
            __sync_fetch_and_add(&rt_stats_heap_n, 1);
            __sync_fetch_and_add(&rt_stats_heap_b, total);
        } else {
            __sync_fetch_and_add(&rt_stats_unscoped_n, 1);
        }
#endif
    }
    static uint32_t gen = 1;
    h->gen = __sync_fetch_and_add(&gen, 1);
    h->borrow = 0;
    h->poisoned = 0;
    return h + 1;
}

static void rt_cap_drop(const char *ptr);

void *rt_alloc(int64_t size) { return alloc_in(tls_alloc_scope, size, 0); }
void *rt_alloc_own(int64_t size) { return alloc_in(tls_alloc_scope, size, 1); }

/* spawn trampoline argument records must live until the task settles.
 * They are marshalled before rt_spawn/rt_spawnb choose the task owner,
 * so generated code allocates them here rather than in the innermost
 * (possibly implicit iteration) scope. Outside any scope this is the
 * same unscoped heap allocation rt_alloc already produced. */
void *rt_alloc_taskarg(int64_t size);

void rt_free(void *obj) {
    if (!obj) return;
    ObjHdr *h = hdr_of(obj);
    if (!h->arena) {
        if (h->hscope) { /* scope-tracked: unlink before freeing */
            RtScope *s = h->hscope;
            oxl_mu_lock(&s->mu);
            ObjHdr **pp = &s->heap;
            while (*pp) {
                if (*pp == h) { *pp = h->hnext; break; }
                pp = &(*pp)->hnext;
            }
            oxl_mu_unlock(&s->mu);
        }
        /* a scope-tracked heap block can die mid-scope — its strcat
         * capacity entry would outlive the buffer and authorize
         * in-place writes into whatever reuses this address */
        rt_cap_drop((const char *)obj);
        free(h);
#ifdef OXL_RT_STATS
        __sync_fetch_and_add(&rt_stats_free_n, 1);
#endif
    }
    /* arena blocks free with their scope */
}

/* borrow tracking lives below RtTask — it is per-task */


/* ---------------- scopes, tasks, traps ---------------- */

/* serializes scope-tree membership: every parent link write and every
 * children-list traversal runs under link_mu. Children hold no pending
 * ref on their parent, so a parent can tear down under a live child —
 * teardown detaches its children under link_mu BEFORE its mutex dies,
 * and a surviving child's later unlink sees parent==NULL instead of
 * locking destroyed memory. Lock order: link_mu first, at most one
 * scope mu nested inside; never two scope mutexes under it. */
static oxl_mutex_t link_mu = OXL_MUTEX_INIT;

int64_t rt_scope_sizeof(void) {
    return (int64_t)sizeof(RtScope);
}

static int task_alloc_redirected(void);

static void rt_scope_enter_impl(RtScope *s, int implicit) {
    RtScope *old = tls_scope;
    memset(s, 0, sizeof *s);
    s->implicit = implicit;
    s->parent = old;
    oxl_mu_init(&s->mu, NULL);
    oxl_cv_init(&s->cv, NULL);
    /* arena_buf stays NULL — alloc_in mallocs it on first use. */
    s->owner = tls_task;
    if (s->parent) {
        /* link into the parent's descendant list so rt_trap can cancel
         * the whole subtree; a scope born under an already-cancelled
         * parent starts cancelled — its first suspend point dies
         * instead of outliving the trap that spawned it. A dead parent
         * (teardown already committed) takes no new children: stay
         * unlinked so our own unlink can't touch freed memory. link_mu
         * held first pins p: teardown can't reach mutex-destroy until
         * it wins unlink, so p->mu is alive for this whole section.
         * The local keeps p valid for the unlock after we detach. */
        RtScope *p = s->parent;
        oxl_mu_lock(&link_mu);
        oxl_mu_lock(&p->mu);
        if (p->cancel || p->dead) s->cancel = 1;
        if (p->dead) s->parent = NULL;
        else {
            s->sib = p->children;
            p->children = s;
        }
        oxl_mu_unlock(&p->mu);
        oxl_mu_unlock(&link_mu);
    }
    tls_scope = s;
    /* normal execution keeps the allocation cursor glued to the
     * lexical cursor. When a ret redirect moved it to an ancestor the
     * two differ, and inner enter/leave pairs inside the operand must
     * not erase that override. */
    if (!task_alloc_redirected() && tls_alloc_scope == old) tls_alloc_scope = s;
}

void rt_scope_enter(RtScope *s) {
    rt_scope_enter_impl(s, 0);
}

void rt_scope_enter_iter(RtScope *s) {
    rt_scope_enter_impl(s, 1);
}

/* async ownership boundary: implicit iteration scopes are reclamation
 * details, not task owners. Walking past them preserves the pre-WI-0050
 * ownership shape — the task joins the first explicit/task scope — while
 * an explicit scope nested inside the iteration still claims the task. */
static RtScope *task_owner_scope(RtScope *s) {
    while (s && s->implicit) s = s->parent;
    return s;
}

/* task ownership follows the allocation cursor when a return redirect has
 * separated it from the lexical cursor. Operands and defers run after the
 * lexical scope's join has started, so a worker owned there would pin (and
 * then settle through) memory the return finish is about to destroy; the
 * allocation cursor already names the surviving owner. Normal execution
 * keeps the cursors equal, so explicit scope ownership is unchanged. */
static RtScope *task_owner_current(void) {
    RtScope *s = tls_scope;
    if (tls_alloc_scope && tls_alloc_scope != tls_scope) s = tls_alloc_scope;
    return task_owner_scope(s);
}

void *rt_alloc_taskarg(int64_t size) {
    return alloc_in(task_owner_current(), size, 0);
}

/* ---- executor: frame-task work pool + blocking pool ----
 * Work pool: N=nproc workers on a shared queue driving frame tasks —
 * each poll() runs a suspendable fn's state machine until it returns
 * READY/PENDING/CANCEL. PENDING tasks are owned by their waker (chan,
 * scope join, timer thread) which re-enqueues them. Blocking pool:
 * a thread per task for FFI/blocking fns. Both decrement scope pending
 * on completion — the join protocol is unchanged. */

/* wakeup cell for tasks driven outside the work pool (root, blocking
 * pool): owned by the driver's stack, pointed at for the task's life */
typedef struct RtWake {
    oxl_mutex_t mu;
    oxl_cond_t cv;
    volatile int ready;
} RtWake;

/* one unwind target per driver thread — a task's setjmp is only valid
 * while its poll is on the C stack, so the target can live in TLS */
static _Thread_local jmp_buf tls_jb;

/* one live lexical borrow: an `own` value passed `mut`/`ref` is borrowed
 * for the call's duration. Borrow state is per-task, not on the object —
 * two tasks may borrow one object legitimately when their calls are
 * serialized by a mutex; an object-global flag lives outside whatever
 * synchronization the callers arranged, so it aliased lexical regions
 * across tasks and trapped correctly-synchronized code. */
typedef struct BorrowEnt {
    struct BorrowEnt *next;
    ObjHdr *h;
    int mode; /* 1 read, 2 mut */
} BorrowEnt;

struct RtTask {
    BorrowEnt *borrows;     /* live borrows, innermost first */
    BorrowEnt *borrow_pool; /* recycled entries */
    RtPoll poll;          /* frame tasks: driver fn */
    RtFrame *frame;       /* == (RtFrame *)(t + 1) for rt_task_new blocks */
    void *(*fn)(void *);  /* thread tasks: plain fn */
    void *arg;
    RtScope *scope;
    RtScope *alloc_scope; /* frame tasks: allocation cursor saved across parks */
    int alloc_redirect;   /* frame tasks: a ret redirect is active — the
                           * lexical cursor restore must not infer normal
                           * tracking from cursor equality */
    RtScope *alloc_redirect_scope; /* outermost scope whose finish ends it */
    struct RtTask *next;  /* pool queue / chan wait queue link */
    int is_frame;
    int external;         /* driven by rt_run_root / blocking thread */
    int is_root;          /* the task rt_run_root was ENTERED for on a
                           * task-free thread (oxl_main, test harness) —
                           * NOT spawn_fallback's nested re-entry, which
                           * can sit on a non-entry thread */
    RtWake *wk;           /* external wakeup, driver-stack-owned */
    int64_t chan_res;     /* channel delivery slot */
    /* parked-on-a-waitqueue bookkeeping: scope cancel enumerates the
     * scope's parked tasks and force-wakes them so the join can settle.
     * Wake ownership = CAS parked 1->0; queue unlink is hygiene. */
    volatile int parked;
    RtScope *park_scope;      /* scope whose `parked` list holds us */
    struct RtTask *pnext;     /* parked-list link */
    void *waitobj;            /* RtChan* | RtScope* | RtSel* */
    int waitkind;             /* WK_* below */
    struct RtSel *sel;        /* live select wait, if any */
    int sel_arm;              /* winning select arm */
    /* wake-vs-park protocol: ONSTACK while poll runs;
     * a waker swaps PARKED->WAKE_REQ or plants WAKE_REQ for the driver
     * to self-enqueue when it actually leaves the C stack */
    volatile int wstate;
    volatile int started;   /* the body/poll ran at least once — defers
        may be registered; the cancel-before-start skip is only safe
        once this is set (never-run tasks carry no defers to drain) */
    struct RtDefer *defers;  /* fn-scope defer stack (LIFO) */
    /* one hold per still-open inner scope + one self-hold taken while
     * settling — the frame frees when the last hold drops, so children
     * that outlive their parent's trap never scope_done into dead
     * frame memory */
    volatile int holds;
};
#define WK_RECV 1
#define WK_SEND 2
#define WK_SEL 3
#define WK_JOIN 4
#define WK_TRECV 5
#define WK_TSEND 6
#define WK_SLEEP 7

/* task lifetime: `holds` is the allocation's refcount — one "run" ref
 * taken at spawn and dropped at settle, plus one per queue membership
 * (scope parked list, chan recvq/sendq node, select arm node, the
 * RtSel itself) and per live orphan scope. A waker inherits the ref of
 * whatever node it removes, so claimed-or-not the task stays valid
 * memory across claim+wake; the last dropper frees task+frame. */
static void task_ref(RtTask *t) { __sync_add_and_fetch(&t->holds, 1); }
static void task_unref(RtTask *t) {
    if (__sync_sub_and_fetch(&t->holds, 1) == 0) {
        for (BorrowEnt *e = t->borrows, *n; e; e = n) {
            n = e->next;
            /* the flag is advisory and h may already be freed (defers or
             * a chan drop_elem ran first) — never write through it here */
            free(e);
        }
        for (BorrowEnt *e = t->borrow_pool, *n; e; e = n) {
            n = e->next;
            free(e);
        }
        /* abandoned susp-call child frames survive task_release_frame:
         * their scopes are inline fields, and a live orphan's scope
         * stays live until its last child's scope_done — the orphan
         * holds (task_ref) that keep t allocated are exactly what
         * keeps the spine allocated, so the free lands here where
         * every scope in it is provably dead. */
        if (t->is_frame && t->frame) {
            for (RtFrame *c = t->frame->child, *n; c; c = n) {
                n = c->child;
                free(c);
            }
        }
        free(t);
    }
}

/* ---------------- per-task borrow tracking ----------------
 * Same-task conflicts trap: mut over any live borrow of mine, read over
 * my mut borrow. Cross-task overlap is the mutex/chan model's concern —
 * the flag check never saw it reliably anyway (flag set outside every
 * caller's serialization). Foreign threads (no tls_task) get a
 * per-thread list. */

static BorrowEnt **borrow_list(void) {
    static _Thread_local BorrowEnt *fb;
    RtTask *t = tls_task;
    return t ? &t->borrows : &fb;
}

static BorrowEnt **borrow_pool(void) {
    static _Thread_local BorrowEnt *fp;
    RtTask *t = tls_task;
    return t ? &t->borrow_pool : &fp;
}

static void borrow_push(void *obj, int mode) {
    ObjHdr *h = hdr_of(obj);
    if (h->poisoned) rt_trap(2); /* moved-from */
    BorrowEnt **lp = borrow_list();
    for (BorrowEnt *e = *lp; e; e = e->next)
        if (e->h == h && (mode == 2 || e->mode == 2)) rt_trap(2); /* aliasing */
    BorrowEnt **pp = borrow_pool();
    BorrowEnt *e = *pp;
    if (e) *pp = e->next; else e = xmalloc(sizeof *e);
    e->h = h;
    e->mode = mode;
    e->next = *lp;
    *lp = e;
    h->borrow = mode; /* advisory only — see BorrowEnt comment */
}

void rt_borrow_read(void *obj) { if (obj) borrow_push(obj, 1); }
void rt_borrow_mut(void *obj)  { if (obj) borrow_push(obj, 2); }

void rt_unborrow(void *obj) {
    if (!obj) return;
    ObjHdr *h = hdr_of(obj);
    BorrowEnt **lp = borrow_list();
    for (BorrowEnt **pp = lp; *pp; pp = &(*pp)->next) {
        if ((*pp)->h == h) {
            BorrowEnt *e = *pp;
            *pp = e->next;
            BorrowEnt **pl = borrow_pool();
            e->next = *pl;
            *pl = e;
            h->borrow = 0;
            return;
        }
    }
}

/* register `t` as parked on `obj` in scope `s` — callers hold the wait
 * queue's own lock when the enqueue must be atomic with registration.
 * A listed node holds one task ref; whoever unlinks it owns that ref. */
static void park_add(RtTask *t, RtScope *s, void *obj, int kind) {
    if (!t) return;
    if (!s) { t->parked = 1; t->waitobj = obj; t->waitkind = kind; return; }
    task_ref(t);
    oxl_mu_lock(&s->mu);
    t->parked = 1;
    t->park_scope = s;
    t->waitobj = obj;
    t->waitkind = kind;
    t->pnext = s->parked;
    s->parked = t;
    oxl_mu_unlock(&s->mu);
}

/* park registration + cancel check under one s->mu hold — the same
 * pattern sleep_poll uses: a wake walk that ran before the insert left
 * cancel set and no wake behind, so the caller must unwind instead of
 * returning PENDING forever. Returns 1 when the scope was already
 * cancelled (task NOT registered); the caller owns the exit. */
static int park_add_scoped(RtTask *t, void *obj, int kind) {
    RtScope *s = t->scope;
    if (!s) { t->parked = 1; t->waitobj = obj; t->waitkind = kind; return 0; }
    int cancelled = 0;
    oxl_mu_lock(&s->mu);
    if (s->cancel) {
        cancelled = 1;
    } else {
        task_ref(t);
        t->parked = 1;
        t->park_scope = s;
        t->waitobj = obj;
        t->waitkind = kind;
        t->pnext = s->parked;
        s->parked = t;
    }
    oxl_mu_unlock(&s->mu);
    return cancelled;
}

/* drop `t` from its scope's parked list (idempotent hygiene; the claim
 * itself is the CAS on `parked`) */
static void park_del(RtTask *t) {
    RtScope *s = t->park_scope;
    if (!s) return;
    int unlinked = 0;
    oxl_mu_lock(&s->mu);
    if (t->pnext != t) { /* parked-list sentinel: self-link = not listed */
        RtTask **pp = &s->parked;
        while (*pp) {
            if (*pp == t) { *pp = t->pnext; unlinked = 1; break; }
            pp = &(*pp)->pnext;
        }
        t->pnext = t;
    }
    oxl_mu_unlock(&s->mu);
    if (unlinked) task_unref(t); /* the list's ref leaves with the node */
}

/* the wake claim: whoever flips parked 1->0 owns the wake */
static int park_claim(RtTask *t) {
    return __sync_bool_compare_and_swap(&t->parked, 1, 0);
}

#define WS_ONSTACK 0
#define WS_PARKED 1
#define WS_WAKEREQ 2

int64_t rt_select_arm(RtTask *t); /* defined with the channel internals */
static void scope_done(RtScope *s);
static void scope_cancel_wake(RtScope *s);
static void pool_push(RtTask *t);
static void pool_start(void);

static struct {
    oxl_mutex_t mu;
    oxl_cond_t cv;
    RtTask *head, *tail;
    int started;
    int workers; /* live detached workers — spawn_fallback checks this */
} pool = { OXL_MUTEX_INIT, OXL_CV_INIT, 0, 0, 0, 0 };

static void scope_heap_free(RtScope *s);
static void scope_chans_teardown(RtScope *s); /* defined with the chan internals */
static void scope_pending_up(RtScope *s);
static void scope_orphan_check(RtScope *s); /* WI-0057 orphan sweep */
static int join_scope(RtScope *s);
static void strcap_flush(RtScope *s);

/* teardown for a scope no joiner will consume: the arena bump buffer
 * and the scope-tracked heap blocks. Sync objects die too — pending==0
 * means no thread can still be holding or waiting on them. The scope
 * struct itself is frame (or stack) memory — not freed here. */
/* drop s from its parent's descendant list — idempotent. Membership
 * lives under link_mu, never p->mu: p's teardown may already have run
 * (it NULLs our parent link first under the same mutex), so a NULL
 * here means "already detached — the struct is gone, touch nothing". */
static void scope_unlink(RtScope *s) {
    oxl_mu_lock(&link_mu);
    RtScope *p = s->parent;
    if (p) {
        RtScope **pp = &p->children;
        while (*pp) {
            if (*pp == s) { *pp = s->sib; break; }
            pp = &(*pp)->sib;
        }
    }
    s->parent = NULL;
    s->sib = NULL;
    oxl_mu_unlock(&link_mu);
}

/* detach every child of s under link_mu: each survives with parent==NULL
 * so its later teardown/walk can never lock s's about-to-die mutex.
 * Runs before sync destruction in every teardown path. */
static void scope_detach_children(RtScope *s) {
    oxl_mu_lock(&link_mu);
    for (RtScope *c = s->children; c; ) {
        RtScope *n = c->sib;
        c->parent = NULL;
        c->sib = NULL;
        c = n;
    }
    s->children = NULL;
    oxl_mu_unlock(&link_mu);
}

static void scope_teardown(RtScope *s) {
    oxl_mu_lock(&s->mu);
    s->dead = 1; /* teardown commits here: trap walks must skip us */
    oxl_mu_unlock(&s->mu);
    scope_unlink(s);
    scope_detach_children(s);
    scope_chans_teardown(s);
    oxl_mu_destroy(&s->mu);
    oxl_cv_destroy(&s->cv);
    strcap_flush(s); /* capacity entries die before their buffers */
    scope_heap_free(s);
    free(s->arena_buf);
    __atomic_store_n(&s->arena_buf, NULL, __ATOMIC_RELEASE);
    /* the arena-owner hold: dropping it can drain the owner inline —
     * freeing the arena s's struct sits in — so nothing may read s
     * after this. Callers needing s->owner capture it beforehand. */
    RtScope *ao = s->arena_owner;
    s->arena_owner = NULL;
    if (ao) scope_done(ao);
}

/* child-side teardown of an orphaned scope: frees the scope's memory
 * and drops the owner's frame hold — the last dropper frees the frame */
static void scope_orphan_free(RtScope *s) {
    RtTask *o = s->owner; /* pre-capture: teardown's arena-hold drop can
        cascade-free s's struct before we would read owner */
    scope_teardown(s);
    if (o) task_unref(o);
}

static void scope_done(RtScope *s) {
    if (!s) return;
    RtTask *wake = NULL;
    int orphan_drain = 0;
    oxl_mu_lock(&s->mu);
    s->pending--;
    if (s->pending <= 0) {
        if (s->join_task) wake = s->join_task;
        else if (s->orphan) { orphan_drain = 1; s->dead = 1; }
        else oxl_cv_signal(&s->cv);
    }
    oxl_mu_unlock(&s->mu);
    /* WI-0057: a settle that leaves pending>0 may expose the
     * same-scope orphan deadlock — re-evaluate the sweep */
    if (s->pending > 0) scope_orphan_check(s);
    /* outside s->mu: avoids s->mu/pool.mu inversion. The joiner is ours
     * to wake — but its parked ref can be the last one, and park_del
     * would free it under us: pin it across the wake first. */
    if (orphan_drain) scope_orphan_free(s);
    if (wake && park_claim(wake)) {
        task_ref(wake);
        park_del(wake);
        rt_task_wake(wake);
        task_unref(wake);
    }
}

/* SIGPIPE must not kill the process before write() returns EPIPE —
 * servers ignore it. Wrapped in rt.c because a libc `signal` extern
 * conflicts with the real prototype (clang -Wint-conversion). */
void rt_sigpipe_ignore(void) {
#ifndef _WIN32
    signal(SIGPIPE, SIG_IGN);
#endif
}

/* heap-allocated scope for library code that can't name RtScope's
 * size (stdlib http trap containment). Join with rt_scope_join_free —
 * rt_scope_try semantics: the trap code returns instead of
 * propagating to the parent. */

void *rt_scope_new(void) {
    /* rt_alloc into the CURRENT scope, not raw malloc/own: callers wrap
     * the value in borrow checks (rt_borrow_mut) that need a real
     * ObjHdr, and the trailing rt_unborrow lands after join_free — so
     * the struct must outlive its own join. The enclosing scope reaps
     * the dead struct with its arena; rt_scope_try already tears down
     * the internals (arena_buf, sync, heap list) at join. */
    /* the struct lands in the enclosing scope's arena, which that
     * scope frees at ITS teardown — take a pending hold on it so the
     * arena outlives us even when a susp caller dies before join_free
     * (released by every teardown path via arena_owner). */
    RtScope *cur = tls_scope;
    RtScope *asave = tls_alloc_scope;
    /* A scope handle created while a return operand redirects allocation
     * must parent under the surviving owner, like rt_scope_named: the
     * lexical scope's join already ran, so a child linked there either
     * lands in an arena the finish is about to free (dangling handle)
     * or pins a pending count nothing will ever drain (deadlock). */
    RtScope *owner = cur;
    if (asave && asave != cur) owner = asave;
    if (owner) scope_pending_up(owner);
    /* scope objects are runtime internals, not return data: allocate
     * in the surviving owner even while a ret operand redirects user
     * allocations. The pending hold and arena_owner then describe the
     * same memory owner. */
    RtScope *s = alloc_in(owner, (int64_t)sizeof *s, 0);
    if (owner != cur) {
        /* rt_scope_enter derives the parent link from tls_scope. Route
         * creation through the surviving owner; enter leaves tls_scope
         * on the new scope, which is correct — rt_scope_new's scope
         * becomes current either way. */
        tls_scope = owner;
        rt_scope_enter(s);
        /* enter's alloc-cursor glue can promote s when the cursors
         * compare equal under a non-frame redirect; restore the
         * surviving owner so operand allocations still land there. */
        tls_alloc_scope = asave;
    } else {
        rt_scope_enter(s);
    }
    s->arena_owner = owner;
    return s;
}

/* name kept for the extern surface: the "free" is the parent scope
 * reaping the dead struct — the join already did the real teardown */
int64_t rt_scope_join_free(void *sv) {
    return rt_scope_try((RtScope *)sv);
}

/* named child scope handle (`mkscope()`): linked under the CALLER's
 * current scope like rt_scope_enter, but tls_scope is restored so the
 * caller keeps its own scope — the handle exists to be spawned into
 * (rt_task_new_in) and cancelled (rt_scope_cancel), joined last via
 * rt_scope_join_named. The caller's scope takes a pending hold so its
 * own join can never outlive the handle (the hold drops at join_named —
 * a named scope left unjoined hangs the parent's join, loudly). */
void *rt_scope_named(void) {
    RtScope *cur = tls_scope;
    RtScope *asave = tls_alloc_scope;
    /* A mkscope evaluated as part of a return operand is a handoff
     * candidate: binding it under the scope that operand is about to
     * drain makes the drain wait for a handle the caller cannot receive
     * yet. The allocation cursor already names the surviving owner in
     * that case; normal execution keeps the two cursors equal, so this
     * only re-parents scope handles created on a redirected return
     * path. */
    RtScope *owner = cur;
    if (asave && asave != cur) owner = asave;
    RtScope *s = alloc_in(owner, (int64_t)sizeof *s, 0);
    if (owner) scope_pending_up(owner);
    if (owner != cur) {
        /* rt_scope_enter derives the parent link from tls_scope. Route
         * creation through the surviving owner, then restore both cursors
         * without disturbing the return redirect. */
        tls_scope = owner;
        rt_scope_enter(s);
        tls_scope = cur;
        tls_alloc_scope = asave;
    } else {
        rt_scope_enter(s);
        rt_scope_set(cur);
    }
    return s;
}

/* join a named scope — rt_scope_try semantics (returns the trap code,
 * no propagate), then releases the hold mkscope took on the parent.
 * Unlike join_scope this does NOT consume the caller's tls_scope: the
 * named scope isn't the frame the joiner is leaving. */
int64_t rt_scope_join_named(void *sv) {
    RtScope *s = sv;
    if (!s) return 0;
    RtScope *p = s->parent;   /* unlink inside join_scope clears it */
    RtScope *save = tls_scope;
    int64_t e = join_scope(s);
    /* join/finish route tls_scope through the named scope's parent. When a
     * ret redirect is active that can make the lexical and allocation
     * cursors momentarily equal; rt_scope_set(save) would then mistake the
     * restore for ordinary tracking and move allocation back into the
     * scope the return is about to drain. Preserve the post-join allocation
     * cursor independently of the lexical restore. */
    RtScope *asave = tls_alloc_scope;
    rt_scope_set(save);
    tls_alloc_scope = asave;
    if (p) scope_done(p);
    return e;
}

/* named-scope finish: rt_scope_finish minus the wait, minus the
 * tls_scope restore (the joiner isn't leaving its own scope), plus the
 * parent's pending hold drop from mkscope. */
int64_t rt_scope_finish_named(void *sv) {
    RtScope *s = sv;
    if (!s) return 0;
    RtScope *p = s->parent;
    RtScope *save = tls_scope;
    int64_t e = rt_scope_finish(s);
    RtScope *asave = tls_alloc_scope;
    rt_scope_set(save);
    tls_alloc_scope = asave;
    if (p) scope_done(p);
    return e;
}

/* serializes trap-time descendant passes: trappers share the wnext
 * scratch links, so two racing traps must not clobber each other */
static oxl_mutex_t cancel_tree_mu = OXL_MUTEX_INIT;

/* cancel every scope below s and force-wake their parked tasks.
 * The children list lives under link_mu: while it is held no child can
 * detach or be detached, so c->mu is safe to take (link_mu -> c->mu).
 * A child that already committed teardown (dead) is skipped; a live one
 * gets a temp pending hold so its join/drain can't complete between
 * our unlock and the wake — dropped after its subtree is done. */
static void scope_cancel_tree(RtScope *s) {
    RtScope *list = NULL;
    oxl_mu_lock(&link_mu);
    for (RtScope *c = s->children; c; c = c->sib) {
        oxl_mu_lock(&c->mu);
        if (!c->dead) {
            c->cancel = 1;
            c->pending++;
            c->wnext = list;
            list = c;
        }
        oxl_mu_unlock(&c->mu);
    }
    oxl_mu_unlock(&link_mu);
    while (list) {
        RtScope *c = list;
        list = c->wnext;
        c->wnext = NULL;
        scope_cancel_wake(c);
        scope_cancel_tree(c);
        /* release the temp hold through scope_done: descendants can be
         * non-orphan with a parked joiner, and the pending->0 protocol
         * (wake join_task / drain orphan / signal cv) is what releases
         * them — an orphan-only drop would hang the scope's owner. */
        scope_done(c);
    }
}

/* scoped cancel on a named scope (`scancel(sc)`): mark + wake its own
 * parked tasks + cancel the whole descendant subtree — the same three
 * steps rt_trap applies to each ancestor scope. Dead scopes are left
 * alone: their mutex may already be destroyed. */
void rt_scope_cancel(void *sv) {
    RtScope *s = sv;
    if (!s) return;
    oxl_mu_lock(&s->mu);
    if (s->dead) { oxl_mu_unlock(&s->mu); return; }
    s->cancel = 1;
    oxl_mu_unlock(&s->mu);
    scope_cancel_wake(s);
    oxl_mu_lock(&cancel_tree_mu);
    scope_cancel_tree(s);
    oxl_mu_unlock(&cancel_tree_mu);
}

/* defer stack — per task so entries survive suspends (a parked frame
 * must not leak its defers onto the next task sharing this thread);
 * TLS only for foreign threads with no task */
static _Thread_local RtDefer *tls_defers;

static RtDefer **defer_head(void) {
    return tls_task ? &tls_task->defers : &tls_defers;
}

RtDefer *rt_defer_mark(void) { return *defer_head(); }

void rt_defer_push(void (*fp)(void *), void *env) {
    RtDefer *d = xmalloc(sizeof *d);
    d->fp = fp;
    d->env = env;
    RtDefer **hp = defer_head();
    d->next = *hp;
    *hp = d;
}

void rt_defer_drain_to(RtDefer *mark) {
    RtDefer **hp = defer_head();
    while (*hp != mark) {
        RtDefer *d = *hp;
        *hp = d->next;
        d->fp(d->env);
        free(d->env);
        free(d);
    }
}

static void task_defers_drain(RtTask *t) {
    while (t->defers) {
        RtDefer *d = t->defers;
        t->defers = d->next;
        d->fp(d->env);
        free(d->env);
        free(d);
    }
}

/* cancel/unwind for thread tasks: oxl_thread_exit would skip the settle
 * (scope_done + free) AND kill the pool worker — unwind into the
 * task's own setjmp slot instead, exactly like frame traps */
static void task_unwind(void) {
    RtTask *t = tls_task;
    if (!t) oxl_thread_exit(0); /* foreign thread: nothing to settle */
    park_del(t);
    longjmp(tls_jb, 1);
}

/* settle a finished task's frame: inner scopes are fields of the
 * frame, so a task that dies mid-block must not free() while children
 * still point at them. Every exit walks fr->cur_scope (the
 * last-suspend innermost) and marks whatever was abandoned — live
 * scopes keep a frame hold that their last child drops, dead ones are
 * torn down inline. A drain-time defer trap marks only from t->scope
 * upward — the inner chain below stays unmarked, so this walk is what
 * orphans it. A live-stack rt_trap already armed the chain it saw:
 * its mark is contiguous from trap-time tls_scope to t->scope, and
 * only the owning task's walks carry orphan (a foreign trap stops at
 * its own t->scope, which the x!=t->scope guard leaves unmarked) — so
 * dead or already-orphan means everything above is handled, and the
 * walk ends. The self-hold makes the frees last-dropper-wins: whoever
 * drops holds to 0 frees the frame. */
/* walk one frame's abandoned inner-scope chain up to (not incl.)
 * t->scope — called per frame: the task's own fr, then each linked
 * inline child. A child frame's chain tops at the callsite scope, a
 * member of the parent's chain the walk already marked, so the same
 * dead-or-orphan stop ends it with no dedup. */
/* ancestor pins live in walk-private nodes — a scratch link on RtScope
 * itself would race concurrent walks sharing ancestors (sibling tasks
 * settling inside one cancelled spawn scope both pin it): the second
 * walk's link write would truncate the first's list, stranding pins
 * (pending stuck, join hangs) or double-dropping foreign ones
 * (premature pending->0 teardown under a still-walking reader) */
typedef struct WalkHold { RtScope *s; struct WalkHold *next; } WalkHold;

static void release_scope_walk(RtTask *t, RtScope *x, WalkHold **holds) {
    /* ancestors pinned by a temp pending hold until the settle ends:
     * tearing down x can drop x's arena-owner hold (heap scopes) and
     * drain the owner inline — freeing the arena `up`'s struct lives
     * in — so every `up` the walk may still visit keeps a pending ref
     * until the chain is fully walked. Pins accumulate into the
     * caller's list and drop only after EVERY frame's walk — a drop
     * can drain an arena owner inline, and a later child frame's chain
     * tops at a scope whose struct may live in that arena. */
    for (; x && x != t->scope;) {
        /* x->mu may already be destroyed: teardown unlinks under
         * link_mu before oxl_mu_destroy, so under link_mu a still-
         * linked scope's mutex is alive — and a never-linked one's
         * destroy can't pass unlink while we hold it. An unlinked
         * dead scope's drain committed already; touching it is UB. */
        oxl_mu_lock(&link_mu);
        RtScope *up = x->parent;
        /* pin a LIVE parent: a heap-scope x's teardown below drops its
         * arena hold and can drain `up` inline — freeing the arena the
         * next x sits in. The dead check + increment both run under
         * up->mu so the pin can't interleave with scope_done's mutexed
         * decrement (a lost pin wedges pending forever) or land on a
         * scope whose drain already committed (a stale dead read
         * double-drains it at the drop). Its memory stays valid while
         * linked anyway (frame memory, or an arena its own hold still
         * pins); lock order stays link_mu -> scope_mu throughout. */
        if (up) {
            oxl_mu_lock(&up->mu);
            if (!up->dead) {
                up->pending++;
                WalkHold *h = xmalloc(sizeof *h);
                h->s = up;
                h->next = *holds;
                *holds = h;
            }
            oxl_mu_unlock(&up->mu);
        }
        if (!up && x->dead) { oxl_mu_unlock(&link_mu); break; }
        oxl_mu_lock(&x->mu);
        oxl_mu_unlock(&link_mu);
        /* while x->mu is held a teardown can't set dead (its first
         * step locks x->mu), so the recheck is authoritative — and
         * re-marking an orphan rt_trap armed would double the owner
         * hold that scope_orphan_free drops exactly once. */
        if (x->dead || x->orphan) { oxl_mu_unlock(&x->mu); break; }
        /* a join_task naming the settling task is stale — its join was
         * already consumed. Kept, scope_done would pick it over the
         * orphan drain at pending->0: park_claim fails on the
         * released task and the scope, its owner hold, and the frame
         * chain never tear down. A still-parked LIVE joiner keeps its
         * slot — its resumed join_scope runs the teardown instead. */
        if (x->join_task == t) x->join_task = NULL;
        x->orphan = 1;
        x->cancel = 1;
        int live = x->pending > 0;
        /* live orphans take a temp pending ref so x->mu and the
         * parked list stay alive through the wake pass — without it
         * the last child's scope_done can tear x down while
         * scope_cancel_wake still walks it (rt_trap protocol) */
        if (live) { task_ref(t); x->pending++; }
        else x->dead = 1; /* tearing down below — traps must skip */
        oxl_mu_unlock(&x->mu);
        if (!live) { scope_teardown(x); x = up; continue; }
        scope_cancel_wake(x);
        /* scope_done: same pending->0 drain for these orphans */
        scope_done(x);
        x = up;
    }
}

/* orphan-walk every frame's abandoned inner chain — shared by the
 * settle path and rt_trap's frame path. A frame abandoned mid-
 * suspension (cancel-before-poll, trap, or an RT_CANCEL exit that
 * skipped the emitted free) still owns its inline child chain —
 * generated frames link susp-call children on RtFrame.child and NULL
 * the link when they free one themselves. The frames themselves are
 * NOT freed here — a live orphan's scope is an inline field of its
 * child frame, so freeing now would free a live scope under its
 * pending children. The orphan holds (task_ref) keep t — and the
 * spine — allocated until every such scope drains; task_unref frees
 * the chain when the last hold drops. Each walked chain is NULLed so
 * a second pass (rt_trap pre-empts the settle's release) is a no-op —
 * required because a trap's temp-drop pass tears orphans down inline
 * and can free the arena a chain struct lives in. */
static void release_frame_scope_chains(RtTask *t) {
    WalkHold *holds = NULL;
    release_scope_walk(t, t->frame->cur_scope, &holds);
    t->frame->cur_scope = NULL;
    for (RtFrame *c = t->frame->child; c; c = c->child) {
        release_scope_walk(t, c->cur_scope, &holds);
        c->cur_scope = NULL;
    }
    /* drop the ancestor pins now that no frame's chain reads remain —
     * a drop is a normal pending->0 drain, and draining an arena owner
     * here is safe only because every walk is done reading scopes that
     * arena may hold */
    while (holds) {
        WalkHold *h = holds;
        holds = h->next;
        scope_done(h->s);
        free(h);
    }
}

static void task_release_frame(RtTask *t, int trapped) {
    (void)trapped;
    /* the spawn-time run ref keeps the frame allocated through the
     * walk — the final unref is the last drop. */
    if (t->is_frame)
        release_frame_scope_chains(t);
    task_unref(t);
}

/* drive one poll slice with the task's saved allocation cursor. The
 * cursor is task state while the task is parked: worker threads are
 * shared, and a ret-operand redirect must survive the park/resume edge
 * without becoming the frame's cleanup cursor. */
static int frame_poll(RtTask *t, RtFrame *fr) {
    RtScope *outer = tls_alloc_scope;
    tls_alloc_scope = t->alloc_scope;
    int r = t->poll(fr, t);
    t->alloc_scope = tls_alloc_scope;
    tls_alloc_scope = outer;
    return r;
}

static void run_task(RtTask *t) {
    tls_scope = t->scope;
    tls_alloc_scope = t->scope;
    tls_task = t;
    volatile int trapped = 0;
    if (t->is_frame) {
        t->wstate = WS_ONSTACK;
        t->started = 1;
        if (setjmp(tls_jb) == 0) {
            if (frame_poll(t, t->frame) == RT_PENDING) {
                /* leaving the C stack: a waker that already fired
                 * planted WAKE_REQ — self-enqueue instead of parking */
                if (__sync_lock_test_and_set(&t->wstate, WS_PARKED) == WS_WAKEREQ) {
                    tls_task = NULL;
                    pool_push(t);
                } else {
                    tls_task = NULL;
                }
                return;
            }
        } else {
            trapped = 1;
        }
        /* READY / CANCEL / trapped(longjmp) all land here */
    } else {
        t->started = 1;
        if (setjmp(tls_jb) == 0) t->fn(t->arg);
        else trapped = 1;
        /* cancel-unwound (task_unwind) lands here */
    }
    /* defers of unwound fns still run — the task dies either way */
    /* a trap/unwind may have left tls_task NULL and tls_scope on a
     * torn-down inner scope: run defers in the task's spawn scope */
    tls_task = t;
    tls_scope = t->scope;
    tls_alloc_scope = t->scope;
    task_defers_drain(t);
    tls_task = NULL;
    if (t->sel) rt_select_arm(t); /* dropped select wait: reclaim it */
    /* walk before scope_done drops the spawn hold: a pending->0 lets a
     * parked join return READY and rt_scope_finish destroy the scope
     * (finish never rechecks pending) while a walk pin is outstanding —
     * the :802 pin would lock a dead mutex, its drop write freed memory.
     * The hold keeps pending>0 through every chain read; the pass inside
     * task_release_frame then no-ops on the NULLed links. */
    if (t->is_frame) release_frame_scope_chains(t);
    scope_done(t->scope);
    task_release_frame(t, trapped);
}

/* oxl_thread_spawn refused: spawn must never silently drop caller-owned
 * state packed into the arg frame (fds, slots — their cleanup only
 * exists inside the fn). Drive the fn task on the calling thread
 * instead: run_task does the full settle (defers, scope_done, run-ref
 * drop). TLS and the jump buffer are saved first — run_task installs
 * its own setjmp target and leaves tls_* pointing at the dead task. */
static void run_inline(RtTask *t) {
    RtTask *pt = tls_task;
    RtScope *ps = tls_scope;
    RtScope *pa = tls_alloc_scope;
    jmp_buf pj;
    memcpy(pj, tls_jb, sizeof pj);
    run_task(t);
    memcpy(tls_jb, pj, sizeof pj);
    tls_task = pt;
    tls_scope = ps;
    tls_alloc_scope = pa;
}

/* oxl_thread_spawn refused. First fallback: hand the task to the work
 * pool — the async contract holds (a blocking task must NOT run on the
 * caller: an HTTP accept loop would stall for the whole request), and
 * settle still does the full cleanup. Only when the pool has no live
 * worker at all do we drive the task on this thread — dropping
 * caller-owned state is never acceptable, and with zero threads an
 * inline run is the only execution left. */
static void spawn_fallback(RtTask *t) {
    t->external = 0; /* a pooled task wakes via pool_push, not a local wk */
    t->wk = NULL;
    pool_start();
    oxl_mu_lock(&pool.mu);
    int live = pool.workers > 0;
    oxl_mu_unlock(&pool.mu);
    if (live) { pool_push(t); return; }
    if (t->is_frame) {
        RtScope *sc = t->scope; /* run_root drops the run ref — pin sc */
        rt_run_root((RtFrame *)(t + 1));
        scope_done(sc);
    } else {
        run_inline(t);
    }
}

static void *worker(void *_p) {
    (void)_p;
    for (;;) {
        oxl_mu_lock(&pool.mu);
        while (!pool.head) oxl_cv_wait(&pool.cv, &pool.mu);
        RtTask *t = pool.head;
        pool.head = t->next;
        if (!pool.head) pool.tail = NULL;
        oxl_mu_unlock(&pool.mu);
        if (!t->scope || !t->scope->cancel || !t->started) run_task(t);
        else {
            /* cancelled before it ran: earlier poll rounds may still
             * have registered defers — drain them under a live setjmp
             * so a suspending defer unwinds back here (like the trap
             * path) instead of into dead jump state, then settle
             * exactly like run_task */
            setjmp(tls_jb);
            /* restore before every drain pass: a trapping defer
             * longjmps back with tls_task cleared by rt_trap — the
             * same post-trap fixup run_task/task_wrap_frame need */
            tls_task = t;
            tls_scope = t->scope;
            tls_alloc_scope = t->scope;
            task_defers_drain(t);
            tls_task = NULL;
            if (t->sel) rt_select_arm(t);
            /* suspended before cancel: inner scopes may sit open in
             * the frame — orphan them so their children settle and the
             * frame frees at the last drain, same as the trap path.
             * Walk BEFORE scope_done: the spawn hold keeps pending>0 so
             * a join can't finish the scope under an outstanding pin. */
            if (t->is_frame) release_frame_scope_chains(t);
            scope_done(t->scope);
            task_release_frame(t, 0);
        }
    }
    return 0;
}

static void pool_start(void) {
    oxl_mu_lock(&pool.mu);
    /* fill once, retry while the pool is dead: a transient create
     * failure at startup must not pin the pool at zero forever */
    if (!pool.started || pool.workers == 0) {
#ifdef _WIN32
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        long n = (long)si.dwNumberOfProcessors;
#else
        long n = sysconf(_SC_NPROCESSORS_ONLN);
#endif
        if (n < 2) n = 2;
        if (n > 32) n = 32;
        for (long i = pool.workers; i < n; i++) {
            oxl_thread_t t;
            if (oxl_thread_spawn(&t, NULL, worker, NULL) != 0) break;
            oxl_thread_detach(t);
            pool.workers++;
        }
        pool.started = 1;
    }
    oxl_mu_unlock(&pool.mu);
}

static void pool_push(RtTask *t) {
    pool_start();
    t->next = NULL;
    oxl_mu_lock(&pool.mu);
    if (pool.tail) pool.tail->next = t; else pool.head = t;
    pool.tail = t;
    oxl_cv_signal(&pool.cv);
    oxl_mu_unlock(&pool.mu);
}

/* re-enqueue a suspended frame task: external drivers wait on their own
 * cond; pool tasks go back on the shared queue. The swap serializes
 * against the driver's just-leaving-stack window. */
void rt_task_wake(RtTask *t) {
    if (t->external) {
        if (__sync_lock_test_and_set(&t->wstate, WS_WAKEREQ) == WS_PARKED) {
            RtWake *w = t->wk;
            oxl_mu_lock(&w->mu);
            w->ready = 1;
            oxl_cv_signal(&w->cv);
            oxl_mu_unlock(&w->mu);
        }
    } else {
        if (__sync_lock_test_and_set(&t->wstate, WS_WAKEREQ) == WS_PARKED)
            pool_push(t);
    }
}

static void *task_wrap(void *p) {
    RtTask *t = p;
    run_task(t);
    return 0;
}

/* blocking-pool frame task: a dedicated thread drives the state machine
 * to completion (suspend points park this thread on the task's wake cv) */
static void *task_wrap_frame(void *p) {
    RtTask *t = p;
    RtWake wk;
    oxl_mu_init(&wk.mu, NULL);
    oxl_cv_init(&wk.cv, NULL);
    wk.ready = 0;
    t->wk = &wk;
    tls_scope = t->scope;
    tls_alloc_scope = t->scope;
    tls_task = t;
    volatile int trapped = 0;
    if (setjmp(tls_jb) == 0) {
        while (1) {
            /* cancelled after it started: settle like the pool worker.
             * A never-started task still polls once — its body must run
             * far enough to register the defers the unwind drains. */
            if (t->scope && t->scope->cancel && t->started) break;
            t->wstate = WS_ONSTACK;
            t->started = 1;
            if (frame_poll(t, t->frame) != RT_PENDING) break;
            if (__sync_lock_test_and_set(&t->wstate, WS_PARKED) == WS_WAKEREQ)
                continue; /* wake already landed */
            oxl_mu_lock(&wk.mu);
            while (!wk.ready) oxl_cv_wait(&wk.cv, &wk.mu);
            wk.ready = 0;
            oxl_mu_unlock(&wk.mu);
        }
    } else {
        trapped = 1;
    }
    /* same post-trap fixup run_task needs: a longjmp may have left
     * tls_task NULL and tls_scope on a torn-down inner scope — a defer
     * that traps would take the foreign-thread abort path instead of
     * re-landing here */
    tls_task = t;
    tls_scope = t->scope;
    tls_alloc_scope = t->scope;
    task_defers_drain(t);
    tls_task = NULL;
    if (t->sel) rt_select_arm(t);
    /* walk before scope_done drops the spawn hold — same join/finish
     * race as run_task: pending must stay >0 while pins are outstanding */
    if (t->is_frame) release_frame_scope_chains(t);
    scope_done(t->scope);
    t->wk = NULL;
    oxl_mu_destroy(&wk.mu);
    oxl_cv_destroy(&wk.cv);
    task_release_frame(t, trapped);
    return 0;
}

static void scope_pending_up(RtScope *s) {
    if (!s) return;
    oxl_mu_lock(&s->mu);
    s->pending++;
    oxl_mu_unlock(&s->mu);
}

void rt_spawn(void *(*fn)(void *), void *arg) {
    RtScope *s = task_owner_current();
    scope_pending_up(s);
    if (!s) { /* outside scope: dedicated thread, nothing to join */
        RtTask *t = xmalloc(sizeof *t);
        memset(t, 0, sizeof *t);
        task_ref(t); /* run ref — dropped at settle */
        t->fn = fn; t->arg = arg;
        oxl_thread_t th;
        if (oxl_thread_spawn(&th, NULL, task_wrap, t) == 0) oxl_thread_detach(th);
        else spawn_fallback(t); /* never drop the task — pool or inline */
        return;
    }
    RtTask *t = xmalloc(sizeof *t);
    memset(t, 0, sizeof *t);
    task_ref(t); /* run ref — dropped at settle */
    t->fn = fn; t->arg = arg; t->scope = s;
    pool_push(t);
}

/* blocking pool: tasks that may block in FFI run on dedicated threads --
 * a blocked worker can never starve the work pool */
void rt_spawnb(void *(*fn)(void *), void *arg) {
    RtScope *s = task_owner_current();
    scope_pending_up(s);
    RtTask *t = xmalloc(sizeof *t);
    memset(t, 0, sizeof *t);
    task_ref(t); /* run ref — dropped at settle */
    t->fn = fn; t->arg = arg; t->scope = s;
    oxl_thread_t th;
    if (oxl_thread_spawn(&th, NULL, task_wrap, t) == 0) oxl_thread_detach(th);
    else spawn_fallback(t); /* settle does scope_done + the run ref */
}

/* one allocation per task: [RtTask][frame bytes]. Generated code gets
 * the frame pointer and fills param slots before rt_spawn_task /
 * rt_spawnb_task / rt_run_root take the task live. */
RtFrame *rt_task_new(RtPoll poll, int64_t bytes) {
    RtTask *t = xmalloc(sizeof(RtTask) + (size_t)bytes);
    memset(t, 0, sizeof(RtTask) + (size_t)bytes);
    t->poll = poll;
    t->is_frame = 1;
    task_ref(t); /* run ref — dropped at settle */
    RtScope *os = task_owner_current();
    t->scope = os;
    t->alloc_scope = os;
    RtFrame *fr = (RtFrame *)(t + 1);
    fr->cur_scope = os;
    t->frame = fr;
    return fr;
}

/* scope-targeted spawn (`goin(sc, f(args))`): the task binds to the
 * named scope's pending count instead of the caller's innermost one —
 * rt_spawn_task then joins it under `sc`, and rt_scope_cancel reaches
 * it there. */
RtFrame *rt_task_new_in(void *sv, RtPoll poll, int64_t bytes) {
    RtScope *save = tls_scope;
    RtScope *asave = tls_alloc_scope;
    tls_scope = sv;
    tls_alloc_scope = sv;
    RtFrame *fr = rt_task_new(poll, bytes);
    tls_scope = save;
    tls_alloc_scope = asave;
    return fr;
}

static RtTask *task_of(RtFrame *fr) { return ((RtTask *)fr) - 1; }

void rt_spawn_task(RtFrame *fr) {
    RtTask *t = task_of(fr);
    scope_pending_up(t->scope);
    pool_push(t);
}

void rt_spawnb_task(RtFrame *fr) {
    RtTask *t = task_of(fr);
    scope_pending_up(t->scope);
    t->external = 1;
    oxl_thread_t th;
    if (oxl_thread_spawn(&th, NULL, task_wrap_frame, t) == 0) oxl_thread_detach(th);
    else spawn_fallback(t); /* pool keeps the pending slot + frame alive */
}

/* drive one frame task to completion on the calling thread — the root
 * task (oxl_main) and test-harness tasks use this; parked tasks signal
 * wk via rt_task_wake */
int rt_run_root(RtFrame *fr) {
    RtTask *t = task_of(fr);
    RtWake wk;
    oxl_mu_init(&wk.mu, NULL);
    oxl_cv_init(&wk.cv, NULL);
    wk.ready = 0;
    t->external = 1;
    t->wk = &wk;
    RtTask *prev = tls_task;
    /* the root task is the one driven on a thread with no enclosing
     * task — oxl_main's entry and the test-harness task. A nested
     * rt_run_root (spawn_fallback driving a frame task on the SPAWNING
     * thread, possibly a pool worker) leaves the mark off: gui.run's
     * toolkit thread rule must reject that task. */
    t->is_root = prev == NULL;
    RtScope *prev_alloc = tls_alloc_scope;
    RtScope *prev_scope = tls_scope; /* a trapping frame task unwinds past
        every scope_leave — the caller's scope must come back or later
        rt_scope_enter/rt_alloc on this thread walk freed scope memory */
    jmp_buf prev_jb; /* same for the caller's setjmp target: a nested
        driver (spawn-failure fallback) must not leave traps landing
        in this frame's dead stack */
    memcpy(prev_jb, tls_jb, sizeof prev_jb);
    tls_task = t;
    tls_scope = t->scope;
    tls_alloc_scope = t->scope;
    volatile int trapped = 0;
    if (setjmp(tls_jb) == 0) {
        while (1) {
            /* same cancel gate as the pool worker — gated on started so
             * a never-run task still reaches its body (and its defers) */
            if (t->scope && t->scope->cancel && t->started) break;
            t->wstate = WS_ONSTACK;
            t->started = 1;
            if (frame_poll(t, fr) != RT_PENDING) break;
            if (__sync_lock_test_and_set(&t->wstate, WS_PARKED) == WS_WAKEREQ)
                continue;
            oxl_mu_lock(&wk.mu);
            while (!wk.ready) oxl_cv_wait(&wk.cv, &wk.mu);
            wk.ready = 0;
            oxl_mu_unlock(&wk.mu);
        }
    } else {
        trapped = 1;
    }
    /* same post-trap fixup run_task needs: a longjmp may have left
     * tls_task NULL and tls_scope on a torn-down inner scope — defers
     * must run in the task's spawn scope */
    tls_task = t;
    tls_scope = t->scope;
    tls_alloc_scope = t->scope;
    task_defers_drain(t);
    memcpy(tls_jb, prev_jb, sizeof prev_jb);
    tls_task = prev;
    tls_scope = prev_scope;
    tls_alloc_scope = prev_alloc;
    if (t->sel) rt_select_arm(t);
    t->wk = NULL;
    oxl_mu_destroy(&wk.mu);
    oxl_cv_destroy(&wk.cv);
    task_release_frame(t, trapped);
    return trapped;
}

/* cooperative cancel check — a task is doomed when the scope it was
 * SPAWNED INTO (or a bound ancestor — cancels mark the whole subtree)
 * is cancelled. Tasks merely ENTERED into a cancelled `scope {}` are
 * not: their parks register on t->scope so no cancel wake reaches
 * them, and the entered scope can't tear down before the task's own
 * scope{} exit joins and finishes it — a bound chan teardown still
 * claims any parked waiters. This is what lets `gui.run`'s root-task
 * teardown outlive the enclosing scope's cancel: the dispatcher dies
 * bound, the run task unwinds its own scope boundary, joins the
 * dispatcher scope, and returns instead of trapping mid-teardown. */
int rt_cancelled(void) {
    RtTask *t = tls_task;
    return t && t->scope && t->scope->cancel;
}

/* the gui.run gate: set only on the task rt_run_root was ENTERED for
 * with no enclosing task (oxl_main, the test-harness task) — the one
 * permanently pinned to its entry thread. */
int rt_is_root(void) { return tls_task && tls_task->is_root; }

/* the caller's innermost live scope as an opaque handle (`curscope()`) —
 * gui.run captures the enclosing scope this way before opening its own
 * inner scopes, then binds mailboxes/chans to it. */
void *rt_scope_current(void) {
    /* In normal execution the allocation cursor is glued to the lexical
     * cursor. A return redirect is precisely the point where base
     * semantics have already left the draining explicit scope for the
     * purposes of `curscope()`: handles observed or handed off from the
     * operand must name the surviving scope, not a cancellation handle
     * to memory the drain is tearing down. */
    return tls_alloc_scope ? (void *)tls_alloc_scope : (void *)tls_scope;
}
/* internal frame bookkeeping uses the lexical cursor. Unlike
 * rt_scope_current it deliberately ignores return-time allocation
 * redirects: cancellation must walk every still-linked explicit scope
 * before the frame that owns it can be released. */
void *rt_scope_lexical_current(void) { return (void *)tls_scope; }
static int task_alloc_redirected(void) {
    return tls_task && tls_task->is_frame && tls_task->alloc_redirect;
}

void rt_scope_set(void *s) {
    /* context switches move the allocation cursor only in the normal
     * unredirected state. Equality of the two cursors is not enough to
     * prove that state on a frame task: a return redirect whose target is
     * the task owner makes both cursors equal before the lexical scope is
     * restored. The task's explicit redirect bit distinguishes that case
     * and keeps the override alive across park/resume. */
    int redirected = tls_task && tls_task->is_frame && tls_task->alloc_redirect;
    if (!redirected && tls_alloc_scope == tls_scope) tls_alloc_scope = s;
    tls_scope = s;
}
/* compose nested return redirects. A ret in a draining scope proposes the
 * parent of its outermost drained scope. When an outer return already
 * redirected allocation farther up the chain, that existing destination
 * is an ancestor of the proposal and must win; otherwise inner returns
 * would move result backing back into a scope the outer drain frees. */
void rt_scope_alloc_redirect(void *sv) {
    RtScope *proposed = sv;
    RtScope *cur = tls_alloc_scope;
    if (tls_task && tls_task->is_frame && !tls_task->alloc_redirect) {
        /* The emitter redirects before draining every open scope. At this
         * point tls_scope is still inside that chain, so the child whose
         * parent is the proposed survivor is the outermost scope being
         * drained; its finish is the point where normal cursor tracking
         * may resume. */
        tls_task->alloc_redirect = 1;
        tls_task->alloc_redirect_scope = NULL;
        RtScope *rw = tls_scope;
        while (rw) {
            if (rw->parent == proposed) {
                tls_task->alloc_redirect_scope = rw;
                break;
            }
            rw = rw->parent;
        }
    }
    if (!proposed) {
        /* The root task has no surviving parent scope. Keeping the
         * draining scope here would hand back memory its finish is about
         * to free, so root returns fall back to unscoped heap instead.
         * That memory is bounded by the root result's lifetime; scoped
         * tasks always propose their owner/parent rather than NULL. */
        tls_alloc_scope = NULL;
        return;
    }
    if (cur) {
        RtScope *w = proposed;
        while (w) {
            if (w == cur) return;
            w = w->parent;
        }
    }
    tls_alloc_scope = proposed;
}
/* lexical parent link as entered — stable while the scope lives (only
 * teardown rewrites it, and teardown has not run at the ret sites this
 * serves). Emitters redirect ret-operand allocation here so the result
 * backing outlives the scopes the return drains. */
void *rt_scope_parent(void *sv) { RtScope *s = sv; return s ? s->parent : NULL; }
_Static_assert(sizeof(RtScope) <= RT_SCOPE_MAX, "RtScope exceeds emitted frame-scope bound");

int64_t rt_task_data(RtTask *t) { return t->chan_res; }

static void scope_heap_free(RtScope *s) {
    ObjHdr *h = s->heap;
    while (h) {
        ObjHdr *n = h->hnext;
        free(h);
#ifdef OXL_RT_STATS
        __sync_fetch_and_add(&rt_stats_bulk_n, 1);
#endif
        h = n;
    }
    s->heap = NULL;
}

static void scope_redirect_clear(RtScope *s) {
    if (tls_task && tls_task->is_frame && tls_task->alloc_redirect_scope == s) {
        tls_task->alloc_redirect = 0;
        tls_task->alloc_redirect_scope = NULL;
    }
}

static int join_scope(RtScope *s) {
    oxl_mu_lock(&s->mu);
    while (s->pending > 0) {
        oxl_mu_unlock(&s->mu);
        /* WI-0057: orphans parked on this scope's own chans can never
         * drain the join — sweep them before each wait */
        scope_orphan_check(s);
        oxl_mu_lock(&s->mu);
        if (s->pending <= 0) break;
        oxl_cv_wait(&s->cv, &s->mu);
    }
    int err = s->trapped ? (int)s->err : 0;
    s->dead = 1; /* teardown commits here: trap walks must skip us */
    oxl_mu_unlock(&s->mu);
    RtScope *up = s->parent; /* captured pre-detach for tls_scope restore */
    scope_unlink(s);
    scope_detach_children(s);
    scope_chans_teardown(s);
    oxl_mu_destroy(&s->mu);
    oxl_cv_destroy(&s->cv);
    strcap_flush(s); /* capacity entries die before their buffers */
    scope_heap_free(s);
    free(s->arena_buf); /* bulk-free: the arena story */
    __atomic_store_n(&s->arena_buf, NULL, __ATOMIC_RELEASE);
    RtScope *ao = s->arena_owner; /* the join drops the arena hold too —
        the owner's inline drain can free s's struct inside scope_done */
    s->arena_owner = NULL;
    tls_scope = up;
    if (tls_alloc_scope == s) tls_alloc_scope = up;
    scope_redirect_clear(s);
    if (ao) scope_done(ao);
    return err;
}

/* blocking child join without teardown. Return paths use this split:
 * children must finish before enclosing defers run, while the scope's
 * arena stays alive until return operands have been evaluated. */
void rt_scope_join_wait(RtScope *s) {
    if (!s) return;
    oxl_mu_lock(&s->mu);
    while (s->pending > 0) {
        oxl_mu_unlock(&s->mu);
        /* WI-0057: orphans parked on this scope's own chans can never
         * drain the join — sweep them before each wait */
        scope_orphan_check(s);
        oxl_mu_lock(&s->mu);
        if (s->pending <= 0) break;
        oxl_cv_wait(&s->cv, &s->mu);
    }
    oxl_mu_unlock(&s->mu);
}

/* frame-task join: register as the scope's joiner, or READY if drained */
int rt_scope_join_poll(RtScope *s, RtTask *t) {
    if (!s) return RT_READY; /* nothing to join — park_add would deref s */
    park_add(t, t->scope, s, WK_JOIN);
    oxl_mu_lock(&s->mu);
    if (s->pending > 0) {
        s->join_task = t;
        oxl_mu_unlock(&s->mu);
        /* WI-0057: orphans may already be parked on s's own chans —
         * the join can never settle without the sweep */
        scope_orphan_check(s);
        return RT_PENDING;
    }
    oxl_mu_unlock(&s->mu);
    if (park_claim(t)) park_del(t); /* self-unpark on the no-wait path */
    return RT_READY;
}

int rt_scope_finish(RtScope *s) {
    oxl_mu_lock(&s->mu);
    /* every caller pairs finish with a join (join_scope /
     * rt_scope_join_wait / join_poll / finish_named-after-READY) — a
     * nonzero pending here means a child attached between join and
     * finish would be silently orphaned by the teardown below */
    if (s->pending != 0) {
        fprintf(stderr, "oxl: rt_scope_finish with pending=%d\n", (int)s->pending);
        abort();
    }
    int err = s->trapped ? (int)s->err : 0;
    s->dead = 1;
    oxl_mu_unlock(&s->mu);
    RtScope *up = s->parent;
    scope_unlink(s);
    scope_detach_children(s);
    scope_chans_teardown(s);
    oxl_mu_destroy(&s->mu);
    oxl_cv_destroy(&s->cv);
    strcap_flush(s); /* capacity entries die before their buffers */
    scope_heap_free(s);
    free(s->arena_buf);
    __atomic_store_n(&s->arena_buf, NULL, __ATOMIC_RELEASE);
    RtScope *ao = s->arena_owner;
    s->arena_owner = NULL;
    tls_scope = up;
    if (tls_alloc_scope == s) tls_alloc_scope = up;
    scope_redirect_clear(s);
    if (ao) scope_done(ao);
    return err;
}

/* propagate to the PARENT: the scope that just left is already
 * unlinked (its parent field is NULL), so callers pass the scope
 * join_scope/rt_scope_finish restored to tls_scope */
void rt_scope_propagate(RtScope *p, int64_t err) {
    if (p) {
        oxl_mu_lock(&p->mu);
        p->trapped = 1;
        p->err = err; /* keep the code — propagation must not swallow it */
        oxl_mu_unlock(&p->mu);
    } else {
        fprintf(stderr, "trap %lld escaped top scope\n", (long long)err);
        abort();
    }
}

void rt_scope_leave(RtScope *s) {
    int err = join_scope(s);
    if (err) rt_scope_propagate(tls_scope, err);
}

int rt_scope_try(RtScope *s) { return s ? join_scope(s) : 0; }

void rt_trap(int64_t code) {
    /* don't lose buffered prints (test FAILED lines) on trap — but a
     * flush into a closed pipe raises SIGPIPE; swallow it for the
     * flush only so teardown still runs */
#ifdef _WIN32
    fflush(stdout);
#else
    {
        struct sigaction sa, oldsa;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = SIG_IGN;
        sigaction(SIGPIPE, &sa, &oldsa);
        fflush(stdout);
        sigaction(SIGPIPE, &oldsa, NULL);
    }
#endif
    RtScope *s = tls_scope;
    if (!s) { fprintf(stderr, "trap %lld outside scope\n", (long long)code); abort(); }
    RtTask *t = tls_task;
    if (t && t->is_frame) {
        /* the spawn-time run ref already pins the frame: orphan drains
         * can never drop holds to 0 until this task settles, so no
         * separate self-hold is needed here */
        /* mark the whole chain from innermost to the task's spawn scope —
         * inner scopes live inside this task's frame and never join, so
         * orphan each: live ones keep a frame hold their last child
         * drops; already-drained ones tear down now, here on the live
         * stack, since no joiner is coming */
        for (RtScope *x = s; x; x = x->parent) {
            oxl_mu_lock(&x->mu);
            if (!x->trapped) { x->trapped = 1; x->err = code; }
            x->cancel = 1;
            /* a join_task naming the trapping task is stale — it's
             * running, not parked, so the registration can't be a live
             * joiner (same clear release_scope_walk does) */
            if (x->join_task == t) x->join_task = NULL;
            if (x != t->scope) {
                /* orphan + a temp pending ref: the scope's mutex and
                 * parked list must stay alive through the whole wake
                 * pass — teardown waits for the temp drop below. One
                 * frame hold per orphan; whoever drains the scope (the
                 * last child's scope_done, or the temp drop itself)
                 * releases it via scope_orphan_free. */
                x->orphan = 1;
                x->pending++;
                task_ref(t); /* orphan hold — scope_orphan_free drops it */
            }
            oxl_mu_unlock(&x->mu);
            if (x == t->scope) break;
        }
        /* wake parked tasks so they observe cancel at resume instead
         * of parking forever on a chan nobody will serve */
        for (RtScope *x = s; x; x = x->parent) {
            scope_cancel_wake(x);
            if (x == t->scope) break;
        }
        /* descendants of every marked scope: tasks parked inside
         * sibling subtrees aren't on this task's ancestor chain —
         * without cancelling them they park forever and their pending
         * slots keep the join open */
        oxl_mu_lock(&cancel_tree_mu);
        for (RtScope *x = s; x; x = x->parent) {
            scope_cancel_tree(x);
            if (x == t->scope) break;
        }
        oxl_mu_unlock(&cancel_tree_mu);
        /* orphan-walk the frame chains BEFORE the temp drops: each
         * drop can drain a heap scope's arena owner and free the
         * struct memory a later chain read would hit — while temp
         * refs still hold pending>0 every marked scope stays live.
         * Chains come back NULLed so task_release_frame's pass after
         * the longjmp is a no-op. */
        release_frame_scope_chains(t);
        /* drop the temp refs: a drained orphan tears down here (its
         * owner hold drops with it); live ones drain later under their
         * last child's scope_done */
        for (RtScope *x = s; x; ) {
            /* capture pre-drop: scope_done can drain x, and teardown
             * NULLs x->parent — reading it after would end the walk
             * early and leak every ancestor's temp hold */
            RtScope *up = x->parent;
            if (x != t->scope) scope_done(x); /* chain orphan: drains on 0 */
            if (x == t->scope) break;
            x = up;
        }
        tls_task = NULL;
        longjmp(tls_jb, 1); /* run_task settles the pending slot */
    }
    if (!t) {
        /* trap on a non-task thread (main/foreign) — no joiner exists to
         * consume it; defers on the thread stack still unwind, then fail
         * loudly instead of oxl_thread_exit's silent exit-0 */
        while (tls_defers) {
            RtDefer *d = tls_defers;
            tls_defers = d->next;
            d->fp(d->env);
            free(d->env);
            free(d);
        }
        fprintf(stderr, "trap %lld\n", (long long)code);
        fflush(NULL);
        abort();
    }
    /* thread task: same chain walk as the frame path — mark every scope
     * from innermost up to the task's spawn scope so the trap reaches
     * t->scope (its joiner reads `trapped`/`err`) and siblings cancel,
     * then wake each level's parked tasks. Inner scopes live on THIS
     * thread's C stack: drained ones tear down inline while the stack
     * is still valid. A live orphan can't be handed to children — the
     * scope struct unwinds with us — so it fails loudly instead of
     * dangling. The checker bans `scope {}` in non-susp fns, so past
     * t->scope the chain is empty in practice. */
    for (RtScope *x = s; x; x = x->parent) {
        oxl_mu_lock(&x->mu);
        if (!x->trapped) { x->trapped = 1; x->err = code; }
        x->cancel = 1;
        if (x->join_task == t) x->join_task = NULL; /* stale — see frame path */
        if (x != t->scope) { x->orphan = 1; x->pending++; }
        oxl_mu_unlock(&x->mu);
        if (x == t->scope) break;
    }
    for (RtScope *x = s; x; x = x->parent) {
        scope_cancel_wake(x);
        if (x == t->scope) break;
    }
    /* descendant cancel, same as the frame path — nested scopes below
     * the chain belong to other tasks' frames (heap), safe to walk */
    oxl_mu_lock(&cancel_tree_mu);
    for (RtScope *x = s; x; x = x->parent) {
        scope_cancel_tree(x);
        if (x == t->scope) break;
    }
    oxl_mu_unlock(&cancel_tree_mu);
    for (RtScope *x = s; x; ) {
        /* capture pre-drop: teardown NULLs x->parent (see frame path) */
        RtScope *up = x->parent;
        if (x != t->scope) {
            int drain = 0;
            oxl_mu_lock(&x->mu);
            if (--x->pending <= 0) { x->dead = 1; drain = 1; }
            oxl_mu_unlock(&x->mu);
            if (drain) scope_teardown(x); /* stack scope, still live */
            else {
                fprintf(stderr, "trap: thread task abandoned live stack scope\n");
                abort();
            }
        }
        if (x == t->scope) break;
        x = up;
    }
    task_unwind(); /* run_task drains defers + settles pending */
}

/* ---------------- Shared<T>: atomic word cell ---------------- */

RtShared *rt_mkshared(int64_t v) {
    RtShared *s = xmalloc(sizeof *s);
    s->val = v;
    s->writer = 0;
    return s;
}

int64_t rt_sget(RtShared *s) {
    return __sync_fetch_and_add(&s->val, 0); /* atomic read */
}

void rt_sset(RtShared *s, int64_t v) {
    /* seq-cst store: munlock must publish the critical section's writes —
       lock_test_and_set is acquire-only, so on weak targets a trailing
       fence can't stop earlier stores sinking past the unlock */
    __atomic_store_n(&s->val, v, __ATOMIC_SEQ_CST);
}

/* CAS — returns the value the cell held before */
int64_t rt_scas(RtShared *s, int64_t expected, int64_t v) {
    return __sync_val_compare_and_swap(&s->val, expected, v);
}

/* atomic add — returns the value before the add */
int64_t rt_sadd(RtShared *s, int64_t delta) {
    return __sync_fetch_and_add(&s->val, delta);
}

/* ---------------- Conn/Listener latch cells ----------------
 * One RtShared per socket would xmalloc a cell per connection with no
 * free path — a long-running server leaks a cell per accept/dial.
 * Closed latches return to a bounded free list for reuse. The cell
 * value doubles as a generation word — even while open, odd once
 * closed — and the owning handle CASes its own generation on close, so
 * a stale copy holding an older generation can never consume a
 * recycled latch. Pooled cells are kept, never freed: a stale copy may
 * CAS the cell at any time, so a real free() would UAF; peak live
 * usage bounds the pool.
 */
#define LATCH_POOL_CAP 4096
static RtShared *latch_pool[LATCH_POOL_CAP];
static int latch_pool_n;
static oxl_mutex_t latch_pool_mu = OXL_MUTEX_INIT;

RtShared *rt_latch_alloc(void) {
    oxl_mu_lock(&latch_pool_mu);
    if (latch_pool_n > 0) {
        RtShared *s = latch_pool[--latch_pool_n];
        oxl_mu_unlock(&latch_pool_mu);
        return s;
    }
    oxl_mu_unlock(&latch_pool_mu);
    return rt_mkshared(0);
}

/* the winning close calls this with the cell already flipped to
   `gen|1`; pushing bumps it to the next even generation so every
   outstanding copy's CAS fails from here on */
void rt_latch_free(RtShared *s) {
    oxl_mu_lock(&latch_pool_mu);
    /* atomic: a stale copy's CAS doesn't take this mutex — a plain
       store would race it; val goes g|1 → g+2, next even generation */
    rt_sadd(s, 1);
    if (latch_pool_n < LATCH_POOL_CAP) {
        latch_pool[latch_pool_n++] = s;
    }
    /* overflow: keep the cell out of the pool rather than free() —
       stale copies may still CAS it; the leak stays bounded by the
       burst above the cap */
    oxl_mu_unlock(&latch_pool_mu);
}

/* ---------------- time ---------------- */
int64_t rt_now(void) { return (int64_t)time(NULL); }
int64_t rt_now_ms(void) {
#ifdef _WIN32
    /* FILETIME: 100ns ticks since 1601; PreciseAsFileTime tracks the
     * system clock at sub-ms resolution (plain AsFileTime quantizes) */
    FILETIME ft;
    GetSystemTimePreciseAsFileTime(&ft);
    uint64_t t = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    return (int64_t)((t - UINT64_C(116444736000000000)) / 10000);
#else
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
#endif
}
/* usleep(3) is obsolescent (gone in POSIX.1-2008) and fails EINVAL past
 * 1e6us — silent no-sleep; useconds_t truncation corrupts longer waits. */
static void sleep_us(int64_t us) {
    if (us <= 0)
        return;
#ifdef _WIN32
    /* Sleep's DWORD arg truncates a 64-bit delay (0xFFFFFFFF reads as
     * INFINITE) — long sleeps go out in bounded chunks */
    int64_t ms = (us + 999) / 1000;
    while (ms > 0) {
        DWORD chunk = ms > 0x7FFFFFFF ? 0x7FFFFFFF : (DWORD)ms;
        Sleep(chunk);
        ms -= chunk;
    }
#else
    struct timespec ts = {us / 1000000, (us % 1000000) * 1000};
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
#endif
}
void rt_usleep(int64_t usecs) { sleep_us(usecs); }

/* ---------------- channels (unbuffered, word payload) ----------------
 * One chan, two surfaces: thread tasks block on cond vars, frame tasks
 * park on wait queues and get re-enqueued by rt_task_wake. Rendezvous
 * rule is unchanged: a send completes only once a receiver takes it. */

typedef struct SendReq {
    RtTask *t;
    int64_t v;
    struct SendReq *next;
} SendReq;

/* select waiters: one node per arm chan, all owned by the RtSel */
typedef struct SelW {
    struct RtSel *sel;
    RtChan *ch;            /* back-link for later unlink */
    struct SelW *next;     /* same-chan selq link */
    int slot;
} SelW;

struct RtSel {
    volatile int winner;   /* slot index once claimed; -1 while parked */
    volatile int refs;     /* task + (optional) timer + drain refs */
    int n;
    int64_t tmo;           /* ms; timer armed when >= 0 */
    RtTask *t;
    SelW w[];
};

/* the RtSel pins its task: while any RtSel ref is held (task, timer,
 * or a drain that detached SelW nodes) s->t cannot be freed — the ref
 * taken at arm time is released only when the RtSel itself dies */
static void sel_unref(struct RtSel *s) {
    if (__sync_sub_and_fetch(&s->refs, 1) == 0) {
        RtTask *ot = s->t;
        free(s);
        task_unref(ot);
    }
}

struct RtChan {
    oxl_mutex_t mu;
    oxl_cond_t cv_send, cv_recv;
    int64_t *buf;       /* ring storage — NULL when cap==0 */
    int64_t cap;        /* buffered capacity (mkchan(n)) */
    int64_t head;       /* ring pop index; tail = (head+count)%cap */
    int64_t count;      /* ring entries */
    int64_t val;
    int has, closed;
    RtTask *slot_owner; /* thread sender that deposited `val` */
    int trecv;          /* thread receivers inside cv_recv wait */
    RtTask *recvq;      /* parked frame receivers (task->next chain) */
    SendReq *sendq;     /* parked frame sends */
    SelW *selq;         /* parked select waiters */
    /* `chan own T`: codegen's per-element drop thunk (reclaims one
     * buffered payload exactly once) and the owning scope whose
     * teardown drains + closes the chan — NULL for bare `mkchan` */
    void (*drop_elem)(int64_t);
    RtScope *owner;
    /* WI-0057 orphan sweep: set when the owning scope's join detects
     * every pending holder parked on its own chans. Own-scope ops
     * (t->scope == owner) observe closed-chan behavior; foreign ops
     * ignore the flag — the chan still closes normally at teardown */
    volatile int orphan_close;
    struct RtChan *snext; /* owning scope's chan-list link */
};

/* WI-0057: an op on a chan whose owning scope ran the orphan sweep
 * observes closed-chan behavior ONLY for tasks belonging to that
 * scope — foreign tasks on an escaped chan ref are unaffected. The
 * flag stays set until normal teardown; idempotent by design. */
static int chan_orphan_hit(RtChan *ch, RtTask *t) {
    return ch->orphan_close && t && t->scope == ch->owner;
}

static SendReq *chan_pop_send(RtChan *ch); /* defined below */

/* under ch->mu, count>0: pop the ring head, refill the slot from a
 * parked frame sender (FIFO + the sender's wake), deliver v. */
static int64_t chan_ring_pop(RtChan *ch, RtTask **wake) {
    int64_t v = ch->buf[ch->head];
    ch->head = (ch->head + 1) % ch->cap;
    ch->count--;
    SendReq *s = chan_pop_send(ch);
    if (s) {
        ch->buf[(ch->head + ch->count) % ch->cap] = s->v;
        ch->count++;
        *wake = s->t;
        free(s);
    }
    return v;
}

/* under ch->mu: hand `v` to the first live select waiter. returns 1 when
 * a waiter claimed the fire (ch->mu released + task woken). */
static int sel_fire(RtChan *ch, int64_t v) {
    while (ch->selq) {
        SelW *w = ch->selq;
        ch->selq = w->next;
        struct RtSel *s = w->sel;
        /* the popped node's task ref is ours now: s->t stays valid
         * memory win or lose, then the ref leaves with the node */
        if (!park_claim(s->t)) { task_unref(s->t); continue; }
        s->winner = w->slot;
        s->t->chan_res = v;
        s->t->sel_arm = w->slot;
        RtTask *t = s->t;
        oxl_mu_unlock(&ch->mu);
        rt_task_wake(t);
        task_unref(t);
        return 1;
    }
    return 0;
}

/* park a frame receiver: node = the task itself on recvq */
static int chan_park_recv(RtChan *ch, RtTask *t) {
    if (park_add_scoped(t, ch, WK_RECV)) return 1;
    task_ref(t); /* the recvq node's ref — leaves with the node */
    t->next = ch->recvq;
    ch->recvq = t;
    return 0;
}

/* pop the first claimable parked receiver. ch->mu held; on success the
 * claim is ours (ch->mu still held — caller fills + unlocks + wakes). */
static RtTask *chan_pop_recv(RtChan *ch) {
    while (ch->recvq) {
        RtTask *r = ch->recvq;
        ch->recvq = r->next;
        if (!park_claim(r)) { task_unref(r); continue; } /* dead node */
        park_del(r);
        return r; /* node ref rides out — caller drops it after the wake */
    }
    return NULL;
}

/* pop the first claimable parked sender. Same contract: caller takes the
 * value and wakes the task after unlock. */
static SendReq *chan_pop_send(RtChan *ch) {
    while (ch->sendq) {
        SendReq *r = ch->sendq;
        ch->sendq = r->next;
        /* claim lost: the cancel pass owns the wake, but we already
         * unlinked the node — its walk can't find it, so the payload
         * is ours to drop */
        if (!park_claim(r->t)) {
            if (ch->drop_elem) ch->drop_elem(r->v);
            task_unref(r->t); free(r); continue;
        }
        park_del(r->t);
        return r; /* r->t's node ref rides out — caller drops post-wake */
    }
    return NULL;
}

RtChan *rt_mkchan(int64_t cap) {
    RtChan *c = xcalloc(1, sizeof *c);
    oxl_mu_init(&c->mu, NULL);
    oxl_cv_init(&c->cv_send, NULL);
    oxl_cv_init(&c->cv_recv, NULL);
    c->cap = cap < 0 ? 0 : cap;
    if (c->cap > 0) c->buf = xcalloc((size_t)c->cap, sizeof(int64_t));
    return c;
}

/* `chan own T` / scope-targeted mkchan: registers the chan on the
 * owning scope's `chans` list so scope teardown closes it and reclaims
 * every still-queued payload via drop_elem. A scope that already
 * committed teardown can't accept a new member — the chan is born
 * closed (posts/sends complete silently, recv yields the zero word). */
RtChan *rt_mkchan_scoped(void *sv, int64_t cap, void (*drop)(int64_t)) {
    RtChan *c = rt_mkchan(cap);
    c->drop_elem = drop;
    RtScope *s = sv;
    if (!s) return c;
    c->owner = s;
    oxl_mu_lock(&s->mu);
    if (s->dead) {
        oxl_mu_unlock(&s->mu);
        c->owner = NULL;
        c->closed = 1;
        return c;
    }
    c->snext = s->chans;
    s->chans = c;
    oxl_mu_unlock(&s->mu);
    return c;
}

/* nonblocking send: 1 = the value moved in, 0 = full or closed.
 * Mirrors rt_send's delivery order minus every wait — recv waiter,
 * select waiter, then ring space; nothing is ever deposited or parked. */
int rt_try_send(RtChan *ch, int64_t v) {
    oxl_mu_lock(&ch->mu);
    if (ch->closed) { oxl_mu_unlock(&ch->mu); goto fail; }
    RtTask *r = chan_pop_recv(ch);
    if (r) {
        r->chan_res = v;
        oxl_mu_unlock(&ch->mu);
        rt_task_wake(r);
        task_unref(r);
        return 1;
    }
    if (sel_fire(ch, v)) return 1; /* sel_fire releases ch->mu */
    if (ch->count < ch->cap) {
        ch->buf[(ch->head + ch->count) % ch->cap] = v;
        ch->count++;
        oxl_cv_broadcast(&ch->cv_recv);
        oxl_mu_unlock(&ch->mu);
        return 1;
    }
    /* a parked thread receiver consumes `has` inside cv_wait — same
     * last-resort deposit rt_send makes before it would park */
    if (ch->trecv > 0 && !ch->has) {
        ch->val = v;
        ch->has = 1;
        ch->slot_owner = NULL;
        oxl_cv_broadcast(&ch->cv_recv);
        oxl_mu_unlock(&ch->mu);
        return 1;
    }
    oxl_mu_unlock(&ch->mu);
fail:
    /* statically a move either way: an undelivered own payload is
     * dropped by the chan's thunk, not left to leak */
    if (ch->drop_elem) ch->drop_elem(v);
    return 0;
}

void rt_send(RtChan *ch, int64_t v) {
    if (rt_cancelled()) task_unwind();
    RtTask *me = tls_task;
    oxl_mu_lock(&ch->mu);
    park_add(me, me ? me->scope : NULL, ch, WK_TSEND);
    for (;;) {
        /* cancelled() checked under ch->mu: the cancel pass sets the flag
         * before claiming the park entry and broadcasting, so a wake that
         * landed before we locked still shows the flag here — without the
         * under-lock test that cancel is lost and we cond_wait forever */
        while (ch->has && !ch->closed && !chan_orphan_hit(ch, me) && !rt_cancelled())
            oxl_cv_wait(&ch->cv_send, &ch->mu);
        if (ch->closed || chan_orphan_hit(ch, me)) {
            /* send on closed completes silently — but an own payload
             * was never deposited; the chan thunk reclaims it */
            if (ch->drop_elem) ch->drop_elem(v);
            break;
        }
        if (rt_cancelled()) goto cancelled; /* cancel-wake must not re-wait */
        RtTask *r = chan_pop_recv(ch);
        if (r) { /* hand directly to a parked frame receiver */
            r->chan_res = v;
            oxl_mu_unlock(&ch->mu);
            rt_task_wake(r);
            task_unref(r); /* the recvq node ref we inherited */
            goto done;
        }
        if (sel_fire(ch, v)) goto done; /* sel_fire releases ch->mu */
        if (ch->count < ch->cap) { /* buffered: drop in the ring */
            ch->buf[(ch->head + ch->count) % ch->cap] = v;
            ch->count++;
            oxl_cv_broadcast(&ch->cv_recv);
            oxl_mu_unlock(&ch->mu);
            goto done;
        }
        ch->val = v;
        ch->has = 1;
        ch->slot_owner = me;
        oxl_cv_broadcast(&ch->cv_recv);
        while (ch->has && !ch->closed && !chan_orphan_hit(ch, me) && !rt_cancelled())
            oxl_cv_wait(&ch->cv_send, &ch->mu);
        if (rt_cancelled()) {
            /* retract our own unclaimed slot only — a 1 here could be
             * another thread sender's fresh deposit */
            if (ch->has && ch->slot_owner == me) {
                int64_t rv = ch->val;
                ch->has = 0; ch->val = 0; ch->slot_owner = NULL;
                if (ch->drop_elem) ch->drop_elem(rv); /* retracted, never delivered */
            }
            goto cancelled;
        }
        /* consumed or closed mid-wait: the send is complete either way
         * under the v0 send-on-closed rule */
        break;
    }
    oxl_mu_unlock(&ch->mu);
done:
    if (me && park_claim(me)) park_del(me);
    return;
cancelled:
    oxl_mu_unlock(&ch->mu);
    if (me && park_claim(me)) park_del(me);
    task_unwind();
}

int64_t rt_recv(RtChan *ch) {
    if (rt_cancelled()) task_unwind();
    RtTask *me = tls_task;
    int64_t v = 0;
    park_add(me, me ? me->scope : NULL, ch, WK_TRECV);
    for (;;) {
        oxl_mu_lock(&ch->mu);
        if (ch->count > 0) { /* buffered: drain oldest, refill from sendq */
            RtTask *w = NULL;
            v = chan_ring_pop(ch, &w);
            oxl_mu_unlock(&ch->mu);
            if (w) { rt_task_wake(w); task_unref(w); }
            goto done;
        }
        SendReq *r = chan_pop_send(ch); /* parked frame sender delivers */
        if (r) {
            v = r->v;
            RtTask *st = r->t;
            free(r);
            oxl_mu_unlock(&ch->mu);
            rt_task_wake(st);
            task_unref(st); /* the sendq node ref we inherited */
            goto done;
        }
        if (ch->has || ch->closed || chan_orphan_hit(ch, me)) break;
        /* same under-lock cancel test as rt_send — a claim+broadcast
         * that landed before the lock left the flag set, not a wake */
        if (rt_cancelled()) {
            oxl_mu_unlock(&ch->mu);
            if (me && park_claim(me)) park_del(me);
            task_unwind();
        }
        ch->trecv++;
        oxl_cv_wait(&ch->cv_recv, &ch->mu);
        ch->trecv--;
        oxl_mu_unlock(&ch->mu);
        if (rt_cancelled()) {
            if (me && park_claim(me)) park_del(me);
            task_unwind();
        }
    }
    v = ch->has ? ch->val : 0; /* closed+empty delivers 0, not a stale slot */
    ch->has = 0;
    ch->val = 0;
    /* broadcast, not signal: with racing senders a lone wakeup can land
     * on the *completing* send instead of the queued one and strand it */
    oxl_cv_broadcast(&ch->cv_send);
    oxl_mu_unlock(&ch->mu);
done:
    if (me && park_claim(me)) park_del(me);
    return v;
}

/* frame-task recv: READY delivers via task->chan_res (uniform for the
 * immediate and the woken paths); PENDING parks on recvq */
int rt_recv_poll(RtChan *ch, RtTask *t) {
    oxl_mu_lock(&ch->mu);
    if (ch->count > 0) { /* buffered: drain oldest, refill from sendq */
        RtTask *w = NULL;
        t->chan_res = chan_ring_pop(ch, &w);
        oxl_mu_unlock(&ch->mu);
        if (w) { rt_task_wake(w); task_unref(w); }
        return RT_READY;
    }
    SendReq *r = chan_pop_send(ch);
    if (r) {
        t->chan_res = r->v;
        RtTask *st = r->t;
        free(r);
        oxl_mu_unlock(&ch->mu);
        rt_task_wake(st);
        task_unref(st);
        return RT_READY;
    }
    if (ch->has || ch->closed) {
        t->chan_res = ch->has ? ch->val : 0;
        ch->has = 0;
        ch->val = 0;
        oxl_cv_broadcast(&ch->cv_send);
        oxl_mu_unlock(&ch->mu);
        return RT_READY;
    }
    if (chan_orphan_hit(ch, t)) {
        /* orphan sweep: own-scope recv completes empty without
         * consuming ch->has — deposited values stay for foreign
         * receivers until normal teardown */
        t->chan_res = 0;
        oxl_mu_unlock(&ch->mu);
        return RT_READY;
    }
    if (chan_park_recv(ch, t)) {
        /* cancelled before registration: no wake walk will ever find
         * us — unwind now instead of parking forever */
        oxl_mu_unlock(&ch->mu);
        task_unwind();
    }
    oxl_mu_unlock(&ch->mu);
    /* own-chan park: this task may be the last pending holder —
     * re-evaluate the orphan predicate now that it's registered */
    if (ch->owner == t->scope) scope_orphan_check(t->scope);
    return RT_PENDING;
}

int rt_send_poll(RtChan *ch, int64_t v, RtTask *t) {
    oxl_mu_lock(&ch->mu);
    RtTask *r = chan_pop_recv(ch);
    if (r) {
        r->chan_res = v;
        oxl_mu_unlock(&ch->mu);
        rt_task_wake(r);
        task_unref(r);
        return RT_READY;
    }
    if (sel_fire(ch, v)) return RT_READY; /* sel_fire releases ch->mu */
    if (ch->count < ch->cap) { /* buffered: drop in the ring */
        ch->buf[(ch->head + ch->count) % ch->cap] = v;
        ch->count++;
        oxl_cv_broadcast(&ch->cv_recv);
        oxl_mu_unlock(&ch->mu);
        return RT_READY;
    }
    if (ch->closed || chan_orphan_hit(ch, t)) {
        oxl_mu_unlock(&ch->mu);
        /* silent completion still consumed the send — reclaim an
         * undelivered own payload through the chan thunk */
        if (ch->drop_elem) ch->drop_elem(v);
        return RT_READY; /* send on closed completes silently (v0 rule) */
    }
    /* a thread receiver is committed inside cv_wait — but only plant
     * the slot when it's empty: a `has` already set is another thread
     * sender's deposit that receiver hasn't consumed yet; overwriting
     * it would lose that value while both senders report success */
    if (ch->trecv > 0 && !ch->has) {
        ch->val = v;
        ch->has = 1;
        ch->slot_owner = NULL; /* frame deposit: no thread owner */
        oxl_cv_broadcast(&ch->cv_recv);
        oxl_mu_unlock(&ch->mu);
        return RT_READY;
    }
    if (park_add_scoped(t, ch, WK_SEND)) {
        /* cancelled before registration: the payload never delivered —
         * reclaim it through the chan thunk like a cancel-wake does */
        oxl_mu_unlock(&ch->mu);
        if (ch->drop_elem) ch->drop_elem(v);
        task_unwind();
    }
    SendReq *sr = xmalloc(sizeof *sr);
    sr->t = t;
    sr->v = v;
    sr->next = ch->sendq;
    ch->sendq = sr;
    task_ref(t); /* the sendq node's ref — leaves with the node */
    oxl_mu_unlock(&ch->mu);
    /* own-chan park: this task may be the last pending holder —
     * re-evaluate the orphan predicate now that it's registered */
    if (ch->owner == t->scope) scope_orphan_check(t->scope);
    return RT_PENDING;
}

void rt_close(RtChan *ch) {
    oxl_mu_lock(&ch->mu);
    ch->closed = 1;
    oxl_cv_broadcast(&ch->cv_send);
    oxl_cv_broadcast(&ch->cv_recv);
    /* drain parked frame tasks: receivers complete with the slot value
     * (matching the thread path); senders complete silently. Each wake
     * still races the parked claim — dead nodes are skipped. */
    RtTask *r = ch->recvq;
    ch->recvq = NULL;
    SendReq *sq = ch->sendq;
    ch->sendq = NULL;
    SelW *sw = ch->selq;
    ch->selq = NULL;
    /* pin each RtSel before unlocking: the woken task's rt_select_arm
     * can unref+free it while we still walk detached nodes */
    for (SelW *w = sw; w; w = w->next)
        __sync_add_and_fetch(&w->sel->refs, 1);
    int64_t val = ch->has ? ch->val : 0;
    int had = ch->has, delivered = 0;
    ch->has = 0;
    ch->val = 0;
    oxl_mu_unlock(&ch->mu);
    while (r) {
        RtTask *n = r->next;
        if (park_claim(r)) {
            park_del(r);
            /* the deposited slot satisfies exactly one waiter — handing
             * it to every parked receiver would double-own the value */
            r->chan_res = delivered ? 0 : val;
            delivered = 1;
            rt_task_wake(r);
        }
        task_unref(r); /* recvq node ref */
        r = n;
    }
    while (sq) {
        SendReq *n = sq->next;
        if (park_claim(sq->t)) {
            park_del(sq->t);
            rt_task_wake(sq->t);
        }
        /* the payload was never delivered on either claim path — a
         * lost claim means cancel owns the wake but the detached node
         * is still ours */
        if (ch->drop_elem) ch->drop_elem(sq->v);
        task_unref(sq->t); /* sendq node ref */
        free(sq);
        sq = n;
    }
    while (sw) {
        SelW *n = sw->next;
        struct RtSel *s = sw->sel;
        /* detached node refs are ours: s->t stays valid across the
         * claim; the RtSel ref (taken under ch->mu) keeps s itself */
        if (park_claim(s->t)) {
            s->winner = sw->slot;
            s->t->chan_res = delivered ? 0 : val;
            delivered = 1;
            s->t->sel_arm = sw->slot;
            rt_task_wake(s->t);
        }
        task_unref(s->t);
        sel_unref(s);
        sw = n;
    }
    if (had && !delivered && ch->drop_elem) ch->drop_elem(val);
}

/* scope-teardown chan close: everything rt_close does for waiters, plus
 * drop_elem on every still-queued payload — ring entries, a deposited
 * slot value, and parked senders' never-consumed values (their tasks
 * are already dead, so the send-revert contract has nobody to revert
 * to). The struct, ring, and sync objects stay allocated: a foreign
 * task can still call into the chan and must find memory intact —
 * today's never-freed model keeps that safe. */
void rt_chan_teardown(RtChan *ch) {
    RtTask *r;
    SendReq *sq;
    SelW *sw;
    oxl_mu_lock(&ch->mu);
    ch->closed = 1;
    if (ch->drop_elem) {
        while (ch->count > 0) {
            ch->drop_elem(ch->buf[ch->head]);
            ch->head = (ch->head + 1) % ch->cap;
            ch->count--;
        }
        if (ch->has) ch->drop_elem(ch->val);
        for (SendReq *q = ch->sendq; q; q = q->next) ch->drop_elem(q->v);
    }
    oxl_cv_broadcast(&ch->cv_send);
    oxl_cv_broadcast(&ch->cv_recv);
    r = ch->recvq;  ch->recvq = NULL;
    sq = ch->sendq; ch->sendq = NULL;
    sw = ch->selq;  ch->selq = NULL;
    for (SelW *w = sw; w; w = w->next)
        __sync_add_and_fetch(&w->sel->refs, 1);
    ch->has = 0;
    ch->val = 0;
    oxl_mu_unlock(&ch->mu);
    while (r) {
        RtTask *n = r->next;
        if (park_claim(r)) {
            park_del(r);
            r->chan_res = 0;
            rt_task_wake(r);
        }
        task_unref(r);
        r = n;
    }
    while (sq) {
        SendReq *n = sq->next;
        if (park_claim(sq->t)) {
            park_del(sq->t);
            rt_task_wake(sq->t);
        }
        task_unref(sq->t);
        free(sq);
        sq = n;
    }
    while (sw) {
        SelW *n = sw->next;
        struct RtSel *s = sw->sel;
        if (park_claim(s->t)) {
            s->winner = sw->slot;
            s->t->chan_res = 0;
            s->t->sel_arm = sw->slot;
            rt_task_wake(s->t);
        }
        task_unref(s->t);
        sel_unref(s);
        sw = n;
    }
}

/* teardown hook on RtScope.chans — membership is stable once `dead`
 * commits (rt_mkchan_scoped refuses dead scopes), so the list can be
 * walked without s->mu. */
static void scope_chans_teardown(RtScope *s) {
    oxl_mu_lock(&s->mu);
    RtChan *l = s->chans;
    s->chans = NULL;
    oxl_mu_unlock(&s->mu);
    while (l) {
        RtChan *n = l->snext;
        l->snext = NULL;
        rt_chan_teardown(l);
        l = n;
    }
}

/* WI-0057 (#414): surgical orphan sweep for ONE scope-owned chan.
 * Sets orphan_close (own-scope ops then observe closed-chan results
 * via chan_orphan_hit) and wakes ONLY waiters parked inside s —
 * foreign waiters stay linked on the still-open chan. Queue surgery
 * mirrors rt_chan_teardown/rt_close per waitkind; wake lists ride the
 * nodes' own links and are consumed after ch->mu drops. Caller holds
 * NO locks (ch->mu -> s->mu order forbids calling under s->mu). */
static void scope_chan_orphan_sweep(RtChan *ch, RtScope *s) {
    RtTask *rw = NULL, **rwt = &rw;   /* detached own recvq nodes */
    SendReq *sq = NULL, **sqt = &sq;  /* detached own sendq nodes */
    SelW *sw = NULL, **swt = &sw;     /* detached own selq nodes */
    oxl_mu_lock(&ch->mu);
    ch->orphan_close = 1;
    /* thread-per-task waiters sleep on the cvs, not the queues —
     * broadcast so own-thread ops re-check chan_orphan_hit */
    oxl_cv_broadcast(&ch->cv_send);
    oxl_cv_broadcast(&ch->cv_recv);
    RtTask **pp = &ch->recvq;
    while (*pp) {
        RtTask *t = *pp;
        if (t->park_scope == s) {
            *pp = t->next;
            t->next = NULL;
            *rwt = t; rwt = &t->next;
        } else pp = &t->next;
    }
    SendReq **sp = &ch->sendq;
    while (*sp) {
        SendReq *r = *sp;
        if (r->t->park_scope == s) {
            *sp = r->next;
            r->next = NULL;
            *sqt = r; sqt = &r->next;
        } else sp = &r->next;
    }
    SelW **wp = &ch->selq;
    while (*wp) {
        SelW *w = *wp;
        struct RtSel *sel = w->sel;
        int allown = sel->t && sel->t->park_scope == s;
        for (int i = 0; allown && i < sel->n; i++)
            if (sel->w[i].ch->owner != s) allown = 0;
        if (allown) {
            *wp = w->next;
            w->next = NULL;
            __sync_add_and_fetch(&sel->refs, 1); /* pin across unlock */
            *swt = w; swt = &w->next;
        } else wp = &w->next;
    }
    oxl_mu_unlock(&ch->mu);
    while (rw) {
        RtTask *n = rw->next;
        rw->next = NULL;
        if (park_claim(rw)) {
            park_del(rw);
            rw->chan_res = 0;
            rt_task_wake(rw);
        }
        task_unref(rw); /* recvq node ref */
        rw = n;
    }
    while (sq) {
        SendReq *n = sq->next;
        sq->next = NULL;
        if (park_claim(sq->t)) {
            park_del(sq->t);
            rt_task_wake(sq->t);
        }
        /* undelivered payload reclaimed like a closed-chan send —
         * mirrors rt_chan_teardown's sendq handling */
        if (ch->drop_elem) ch->drop_elem(sq->v);
        task_unref(sq->t);
        free(sq);
        sq = n;
    }
    while (sw) {
        SelW *n = sw->next;
        sw->next = NULL;
        struct RtSel *sel = sw->sel;
        if (park_claim(sel->t)) {
            sel->winner = sw->slot;
            sel->t->chan_res = 0;
            sel->t->sel_arm = sw->slot;
            rt_task_wake(sel->t);
        }
        task_unref(sel->t);
        sel_unref(sel);
        sw = n;
    }
}

/* WI-0057 (#414): join-side orphan detection. When every pending
 * holder of s is a task parked on a chan s owns, the join can never
 * settle — no running own-task can send, and chan teardown runs only
 * after join. Equality ownchan_waiters == pending is the sound
 * decomposition of the bare pending count: every s->parked entry
 * holds exactly one run-hold pending, while running tasks,
 * child-scope holds, temp/orphan holds, sleepers, and foreign-chan
 * waiters all keep the count below pending.
 *
 * Mixed own/foreign-arm selects are NOT counted (their task stays a
 * pending holder that may still progress) — that shape keeps
 * deadlocking, a documented limitation. Thread-per-task orphans are
 * counted (WK_TRECV/WK_TSEND waitobj is the chan) and released via
 * the cv broadcasts in scope_chan_orphan_sweep.
 *
 * Caller must hold NO locks: predicate runs under s->mu, chan surgery
 * takes ch->mu, and ch->mu -> s->mu order forbids holding s->mu. */
static void scope_orphan_check(RtScope *s) {
    if (!s || s->pending <= 0) return;
    int waiters = 0;
    oxl_mu_lock(&s->mu);
    if (s->pending <= 0 || !s->parked) {
        oxl_mu_unlock(&s->mu);
        return;
    }
    for (RtTask *t = s->parked; t; t = t->pnext) {
        void *obj = t->waitobj;
        switch (t->waitkind) {
        case WK_RECV: case WK_SEND:
        case WK_TRECV: case WK_TSEND:
            if (obj && ((RtChan *)obj)->owner == s) waiters++;
            break;
        case WK_SEL: {
            struct RtSel *sel = obj;
            int allown = sel && sel->t == t;
            for (int i = 0; allown && i < sel->n; i++)
                if (sel->w[i].ch->owner != s) allown = 0;
            if (allown) waiters++;
            break;
        }
        default: break;
        }
    }
    int fire = waiters > 0 && waiters == s->pending;
    RtChan *chans = fire ? s->chans : NULL;
    oxl_mu_unlock(&s->mu);
    /* s->chans membership is stable while pending > 0 (new scope-owned
     * chans need a running own-task, which the predicate excludes),
     * so the snapshot stays valid through the sweep */
    while (chans) {
        RtChan *n = chans->snext;
        scope_chan_orphan_sweep(chans, s);
        chans = n;
    }
}

/* return-drain resource half: close the scope's channels without
 * touching its arena. Return paths split join from finish so operand
 * memory stays live, but an inner scope's chan must still close before
 * the parent scope joins — otherwise a parent-owned worker parked on
 * that chan keeps the parent pending forever. The final rt_scope_finish
 * calls scope_chans_teardown again, which is a no-op after the list was
 * detached here.
 *
 * Ordering note: the close runs AFTER the scope's own join, never
 * before it. Close-before-join would cut off children still
 * communicating legitimately through the scope's chans — the join is
 * the structured-concurrency contract. The symmetric orphan shape (a
 * worker owned by the SAME scope parked on that scope's own chan with
 * no sender left) deadlocks here exactly as it does on a normal
 * join_scope exit: a child that can never finish is a program bug in
 * the join model, consistent across exit paths. */
void rt_scope_close_chans(RtScope *s) {
    if (!s) return;
    scope_chans_teardown(s);
}

/* frame-task sleep: the delay lives on a detached timer thread so it
 * never occupies a work-pool worker. The sleeper parks on its scope's
 * parked list as WK_SLEEP so scope_cancel_wake can claim+wake it — a
 * sibling trap no longer waits out the timer (the sleep_ms contract).
 * The timer holds its own task ref and races the cancel claim like a
 * losing select arm: a failed park_claim means the winner already
 * dequeued/woke the task, so the timer just drops its ref and exits —
 * it can never touch freed task memory. */
typedef struct RtSleep {
    RtTask *t;     /* sleeper — the timer holds one ref */
    int64_t delay; /* timer units: seconds or microseconds (usec flag) */
    int usec;
} RtSleep;

static void *sleep_tick(void *p) {
    RtSleep *tm = p;
    if (tm->usec) { if (tm->delay > 0) sleep_us(tm->delay); }
    else if (tm->delay > 0) sleep_us(tm->delay * 1000000);
    RtTask *w = tm->t;
    free(tm);
    if (park_claim(w)) {
        park_del(w);
        rt_task_wake(w);
    }
    task_unref(w); /* the timer's own ref — w was live through the CAS */
    return 0;
}

static int sleep_poll(int64_t delay, int usec, RtTask *t) {
    /* cancel check + registration under one s->mu hold: a wake pass
     * that runs before park_add leaves no wake behind, and the timer
     * becomes the only waker — scope completion would wait out the
     * whole delay for a sibling trap that should exit fast */
    RtScope *s = t->scope;
    if (s) {
        oxl_mu_lock(&s->mu);
        if (s->cancel) {
            oxl_mu_unlock(&s->mu);
            return RT_READY; /* the post-poll rt_cancelled check dies */
        }
        task_ref(t);
        t->parked = 1;
        t->park_scope = s;
        t->waitobj = NULL;
        t->waitkind = WK_SLEEP;
        t->pnext = s->parked;
        s->parked = t;
        oxl_mu_unlock(&s->mu);
    } else {
        park_add(t, NULL, NULL, WK_SLEEP);
    }
    RtSleep *tm = xmalloc(sizeof *tm);
    tm->t = t;
    tm->delay = delay;
    tm->usec = usec;
    task_ref(t); /* the timer's ref — outlives an early settle */
    /* register BEFORE creating the thread: a timer that fires
     * instantly must find parked==1 to claim; waitobj stays NULL —
     * nothing to unlink, the timer self-cleans on a lost claim */
    oxl_thread_t th;
    if (oxl_thread_spawn(&th, NULL, sleep_tick, tm) != 0) {
        /* no thread: retract the registration and run inline */
        if (park_claim(t)) park_del(t);
        task_unref(t);
        free(tm);
        return RT_READY;
    }
    oxl_thread_detach(th);
    return RT_PENDING;
}

int rt_sleep_poll(int64_t secs, RtTask *t) {
    return sleep_poll(secs, 0, t);
}

int rt_msleep_poll(int64_t ms, RtTask *t) {
    return sleep_poll(ms * 1000, 1, t);
}

/* ---------------- select ----------------
 * A parked select owns one SelW node per recv arm, linked on each chan's
 * selq. The first fire claims the task's parked flag (park_claim) so a
 * loser arm's node can never double-wake: nodes that lose the CAS are
 * dead and get skipped by later senders. The woken task unlinks whatever
 * is still linked in rt_select_arm. */

/* under ch->mu (all arm chans locked): can this chan deliver now? */
static int sel_ready(RtChan *ch, int64_t *v, RtTask **wake_me) {
    if (ch->count > 0) { /* buffered: drain oldest, refill from sendq */
        *v = chan_ring_pop(ch, wake_me);
        return 1;
    }
    if (ch->sendq) {
        SendReq *r = ch->sendq;
        ch->sendq = r->next;
        *v = r->v;
        if (park_claim(r->t)) {
            park_del(r->t);
            *wake_me = r->t; /* caller wakes + drops the node ref */
        } else {
            task_unref(r->t); /* dead node — its ref dies here */
        }
        free(r);
        return 1;
    }
    if (ch->has || ch->closed) {
        *v = ch->has ? ch->val : 0;
        ch->has = 0;
        ch->val = 0;
        oxl_cv_broadcast(&ch->cv_send);
        return 1;
    }
    return 0;
}

static void *sel_timer(void *p) {
    struct RtSel *s = p;
    sleep_us(s->tmo * 1000);
    if (__sync_bool_compare_and_swap(&s->winner, -1, RT_SEL_TMO)
        && park_claim(s->t)) {
        s->t->sel_arm = RT_SEL_TMO;
        rt_task_wake(s->t);
    }
    sel_unref(s);
    return 0;
}

static int addr_cmp(const void *a, const void *b) {
    RtChan *x = *(RtChan *const *)a, *y = *(RtChan *const *)b;
    return (x > y) - (x < y);
}

int rt_select_poll(RtChan **chs, int n, int64_t tmo_ms, int has_else, RtTask *t) {
    /* fast path: peek the ready set under per-chan locks, pick
     * uniformly from it, then consume just that arm. A random-start
     * first-ready sweep is NOT uniform — an arm right after the start
     * point wins over equally-ready others (positional starvation the
     * spec forbids). Peek vs consume can disagree under contention, so
     * retries are bounded and the locked slow path settles the rest. */
    for (int attempt = 0; attempt < 4; attempt++) {
        int nready = 0;
        for (int i = 0; i < n; i++) {
            oxl_mu_lock(&chs[i]->mu);
            if (chs[i]->count > 0 || chs[i]->sendq || chs[i]->has || chs[i]->closed)
                nready++;
            oxl_mu_unlock(&chs[i]->mu);
        }
        if (nready == 0)
            break;
        int target = nready > 1 ? (int)(rand() % (unsigned)nready) : 0;
        int seen = 0;
        for (int i = 0; i < n; i++) {
            oxl_mu_lock(&chs[i]->mu);
            int rd = chs[i]->count > 0 || chs[i]->sendq || chs[i]->has || chs[i]->closed;
            if (!rd || seen++ != target) {
                oxl_mu_unlock(&chs[i]->mu);
                continue;
            }
            int64_t v = 0;
            RtTask *wm = NULL;
            int fired = sel_ready(chs[i], &v, &wm);
            oxl_mu_unlock(&chs[i]->mu);
            if (fired) {
                if (wm) { rt_task_wake(wm); task_unref(wm); }
                t->chan_res = v;
                t->sel_arm = i;
                return RT_READY;
            }
            break; /* peek lied between passes — recount and repick */
        }
    }
    if (has_else) {
        /* else must never park — after the bounded retries take any
         * arm that still fires, and else only when none does */
        for (int i = 0; i < n; i++) {
            oxl_mu_lock(&chs[i]->mu);
            int64_t v = 0;
            RtTask *wm = NULL;
            if (sel_ready(chs[i], &v, &wm)) {
                oxl_mu_unlock(&chs[i]->mu);
                if (wm) { rt_task_wake(wm); task_unref(wm); }
                t->chan_res = v;
                t->sel_arm = i;
                return RT_READY;
            }
            oxl_mu_unlock(&chs[i]->mu);
        }
        t->sel_arm = RT_SEL_ELSE;
        return RT_READY;
    }

    /* slow path: lock every arm chan in address order, re-check under
     * all locks, then push a waiter node on each still-unready chan */
    RtChan **sorted = xmalloc(sizeof *sorted * (size_t)n);
    memcpy(sorted, chs, sizeof *sorted * (size_t)n);
    qsort(sorted, (size_t)n, sizeof *sorted, addr_cmp);
    /* two arms may name the same chan — it sorts adjacent, so lock
     * each distinct address once or the re-lock self-deadlocks */
    for (int i = 0; i < n; i++)
        if (i == 0 || sorted[i] != sorted[i - 1])
            oxl_mu_lock(&sorted[i]->mu);

    /* re-check: a send may have landed between the sweep and the lock.
     * Peek the ready set — sel_ready consumes (pops ring/sendq, claims
     * senders), so a destructive scan would drop payloads and orphan
     * every claimed sender but the last. Peeked state can't change
     * while every arm lock is held, so the picked chan still fires. */
    int nready = 0;
    for (int i = 0; i < n; i++)
        if (chs[i]->count > 0 || chs[i]->sendq || chs[i]->has || chs[i]->closed)
            nready++;
    if (nready) {
        int pick = nready > 1 ? (int)(rand() % (unsigned)nready) : 0;
        int64_t v = 0;
        RtTask *wm = NULL;
        int arm = -1, seen = 0;
        for (int i = 0; i < n; i++) {
            if (chs[i]->count > 0 || chs[i]->sendq || chs[i]->has || chs[i]->closed) {
                if (seen++ == pick) { sel_ready(chs[i], &v, &wm); arm = i; break; }
            }
        }
        for (int i = 0; i < n; i++)
            if (i == 0 || sorted[i] != sorted[i - 1])
                oxl_mu_unlock(&sorted[i]->mu);
        free(sorted);
        if (wm) { rt_task_wake(wm); task_unref(wm); }
        t->chan_res = v;
        t->sel_arm = arm;
        return RT_READY;
    }

    /* park: claim a pending flag first, then hang a node on every arm */
    struct RtSel *s = xmalloc(sizeof *s + sizeof(SelW) * (size_t)n);
    s->winner = -1;
    s->refs = 1 + (tmo_ms >= 0 ? 1 : 0);
    s->n = n;
    s->tmo = tmo_ms;
    s->t = t;
    task_ref(t); /* the RtSel's ref — released when s is freed */
    t->sel = s;
    if (park_add_scoped(t, s, WK_SEL)) {
        /* cancelled before registration: nothing armed yet — unlock,
         * drop the RtSel ref, and unwind rather than park forever */
        for (int i = 0; i < n; i++)
            if (i == 0 || sorted[i] != sorted[i - 1])
                oxl_mu_unlock(&sorted[i]->mu);
        free(sorted);
        t->sel = NULL;
        task_unref(t);
        free(s);
        task_unwind();
    }
    for (int i = 0; i < n; i++) {
        s->w[i].sel = s;
        s->w[i].slot = i;
        RtChan *ch = chs[i];
        s->w[i].ch = ch;
        s->w[i].next = ch->selq;
        ch->selq = &s->w[i];
        task_ref(t); /* one ref per selq node — leaves with the node */
    }
    for (int i = 0; i < n; i++)
        if (i == 0 || sorted[i] != sorted[i - 1])
            oxl_mu_unlock(&sorted[i]->mu);
    free(sorted);
    /* WI-0057: an all-own-arm select parked inside a dying scope is
     * the same orphan shape — re-evaluate once, all locks dropped */
    for (int i = 0; i < n; i++)
        if (chs[i]->owner == t->scope) {
            scope_orphan_check(t->scope);
            break;
        }
    if (tmo_ms >= 0) {
        oxl_thread_t th;
        if (oxl_thread_spawn(&th, NULL, sel_timer, s) == 0) {
            oxl_thread_detach(th);
        } else {
            /* no timer thread: fire the timeout arm ourselves so the
             * task isn't parked forever; drop the ref we pre-armed */
            if (__sync_bool_compare_and_swap(&s->winner, -1, RT_SEL_TMO)
                && park_claim(t)) {
                t->sel_arm = RT_SEL_TMO;
                rt_task_wake(t);
            }
            sel_unref(s); /* drop the pre-armed timer ref */
            return RT_PENDING;
        }
    }
    return RT_PENDING;
}

/* resume path: unlink the parked waiters, free the RtSel (ref-shared
 * with an armed timer), and report which arm fired. */
int64_t rt_select_arm(RtTask *t) {
    int64_t arm = t->sel_arm;
    struct RtSel *s = t->sel;
    t->sel = NULL;
    if (!s) return arm;
    /* every WK_SEL waker claims the parked flag but never unlinks —
     * without this the freed task stays on scope->parked (UAF) */
    park_del(t);
    for (int i = 0; i < s->n; i++) {
        RtChan *ch = s->w[i].ch;
        int unlinked = 0;
        oxl_mu_lock(&ch->mu);
        SelW **pp = &ch->selq;
        while (*pp) {
            if (*pp == &s->w[i]) { *pp = s->w[i].next; unlinked = 1; break; }
            pp = &(*pp)->next;
        }
        oxl_mu_unlock(&ch->mu);
        /* a node already popped (waker/close-drain) carries its ref
         * to whoever removed it — only ours to drop when we unlink */
        if (unlinked) task_unref(t);
    }
    sel_unref(s);
    return arm;
}

/* scope cancel: force-wake every task parked inside `s` so suspended
 * tasks observe cancel at their resume point instead of hanging the
 * join. Claims the parked flag first — whoever won the CAS owns the
 * wake; queue unlink is hygiene. Thread waits get a cv broadcast and
 * unwind on their own cancel check. */
static void scope_cancel_wake(RtScope *s) {
    for (;;) {
        oxl_mu_lock(&s->mu);
        RtTask *t = s->parked;
        if (t) s->parked = t->pnext;
        oxl_mu_unlock(&s->mu);
        if (!t) return;
        /* the pop hands us the node's parked-list ref: t stays valid
         * through our claim+wake and the ref drops at loop bottom */
        /* joiners stay parked: they wake via scope_done when pending
         * drains — a premature finish would consume a live scope */
        if (t->waitkind == WK_JOIN) { task_unref(t); continue; }
        if (!park_claim(t)) { task_unref(t); continue; }
        switch (t->waitkind) {
            case WK_RECV: {
                RtChan *ch = t->waitobj;
                int unlinked = 0;
                oxl_mu_lock(&ch->mu);
                RtTask **pp = &ch->recvq;
                while (*pp) {
                    if (*pp == t) { *pp = t->next; unlinked = 1; break; }
                    pp = &(*pp)->next;
                }
                oxl_mu_unlock(&ch->mu);
                if (unlinked) task_unref(t); /* recvq node ref */
                break;
            }
            case WK_SEND: {
                RtChan *ch = t->waitobj;
                int unlinked = 0;
                oxl_mu_lock(&ch->mu);
                SendReq **pp = &ch->sendq;
                while (*pp) {
                    if ((*pp)->t == t) {
                        SendReq *d = *pp;
                        *pp = d->next;
                        /* send is statically a move: the parked payload was
                         * never delivered, so the chan thunk reclaims it */
                        if (ch->drop_elem) ch->drop_elem(d->v);
                        free(d);
                        unlinked = 1;
                        break;
                    }
                    pp = &(*pp)->next;
                }
                oxl_mu_unlock(&ch->mu);
                if (unlinked) task_unref(t); /* sendq node ref */
                break;
            }
            case WK_SEL: {
                struct RtSel *sel = t->waitobj;
                /* fence off a live timer: with winner still -1 its CAS
                 * would claim a task we've already woken (→ freed) */
                __sync_bool_compare_and_swap(&sel->winner, -1, RT_SEL_ELSE);
                for (int i = 0; i < sel->n; i++) {
                    RtChan *ch = sel->w[i].ch;
                    int unlinked = 0;
                    oxl_mu_lock(&ch->mu);
                    SelW **pp = &ch->selq;
                    while (*pp) {
                        if (*pp == &sel->w[i]) { *pp = sel->w[i].next; unlinked = 1; break; }
                        pp = &(*pp)->next;
                    }
                    oxl_mu_unlock(&ch->mu);
                    if (unlinked) task_unref(t); /* selq node ref */
                }
                break;
            }
            case WK_JOIN: {
                RtScope *js = t->waitobj;
                oxl_mu_lock(&js->mu);
                if (js->join_task == t) js->join_task = NULL;
                oxl_mu_unlock(&js->mu);
                break;
            }
            case WK_SLEEP:
                /* nothing to unlink: the timer thread races this same
                 * claim and self-cleans on the loss */
                break;
            case WK_TRECV: case WK_TSEND: {
                RtChan *ch = t->waitobj;
                oxl_mu_lock(&ch->mu);
                oxl_cv_broadcast(&ch->cv_recv);
                oxl_cv_broadcast(&ch->cv_send);
                oxl_mu_unlock(&ch->mu);
                task_unref(t);
                continue; /* thread wakes on its cv, exits on cancel check */
            }
        }
        rt_task_wake(t);
        task_unref(t);
    }
}

/* copy s's backing into own-heap storage — a closure env holds the
 * header past the creating scope's arena teardown, so the bytes must
 * live in the same escaping storage the env does */
OxlStr rt_str_own(OxlStr s) {
    char *p = rt_alloc_own(s.n + 1);
    memcpy(p, s.p, (size_t)s.n);
    p[s.n] = 0;
    return (OxlStr){ p, s.n };
}

OxlStr rt_str(const char *s) { return (OxlStr){ s, (int64_t)strlen(s) }; }

/* release the backing of an rt_str_own copy — the interned-by-mailbox
 * strings in extra/gui use this at session teardown, and the gui read
 * path frees each reply copy after scope-copying it for the caller */
void rt_str_free(OxlStr s) { if (s.p) rt_free((void *)s.p); }

/* copy s's backing into scope-lived storage — the gui read path hands
 * replies to callers as plain str, so the bytes get the caller's
 * normal str lifetime (freed with the caller's scope) instead of
 * own-heap storage nothing would release */
OxlStr rt_str_scope(OxlStr s) {
    char *p = rt_alloc(s.n + 1);
    memcpy(p, s.p, (size_t)s.n);
    p[s.n] = 0;
    return (OxlStr){ p, s.n };
}

/* state probe for the gui reply-chan lifecycle — pool admission and
 * post-close short-circuits read this under their own locking */
int64_t rt_chan_is_closed(RtChan *ch) {
    oxl_mu_lock(&ch->mu);
    int c = ch->closed;
    oxl_mu_unlock(&ch->mu);
    return c;
}
OxlStr rt_str_lit(const char *s) { return rt_str(s); }

/* ---- strcat amortization (ADR-0037) ----
 * ptr → spare-capacity registry. Entries live in the SAME scope as the
 * buffer they describe (registered at the allocating strcat, when
 * tls_scope == the buffer's scope) and are threaded on scope->caps so
 * teardown unlinks them before the arena/heap blocks die — a stale
 * entry can therefore never alias recycled memory. Fail-closed: no
 * owning scope (tls_scope NULL) skips both the in-place path and
 * registration. Aliasing is structurally safe: an alias holds
 * {ptr, old_len} and only ever sees the old prefix — in-place appends
 * write only past the buffer's committed len, and only when the
 * caller's a.n matches it, so a stale-n alias can never clobber the
 * longer string's tail. */
typedef struct RtCapEntry {
    const char *ptr;          /* buffer start (an OxlStr.p) */
    int64_t cap;              /* usable bytes at ptr */
    int64_t len;              /* committed length — an append is only
                               * in-place when a.n == len: a stale-n
                               * alias of the same ptr must NOT write
                               * at a.p+a.n (it would clobber the
                               * longer string's tail) */
    RtScope *scope;           /* owning scope — mid-scope heap frees
                               * unlink through it (rt_cap_drop) */
    struct RtCapEntry *snext; /* next on owning scope->caps */
    struct RtCapEntry *hnext; /* next on the hash bucket */
} RtCapEntry;

#define RT_CAP_BUCKETS 1024
static RtCapEntry *rt_cap_tab[RT_CAP_BUCKETS];
static oxl_mutex_t rt_cap_mu = OXL_MUTEX_INIT;

static int rt_cap_bucket(const char *p) {
    return (int)((((uintptr_t)p) >> 4) % RT_CAP_BUCKETS);
}

/* drop every entry scope s registered — runs inside scope_teardown
 * before the scope's heap blocks + arena die */
static void strcap_flush(RtScope *s) {
    /* the caps check runs under the table lock: a racing rt_strcat
     * push links under the same mutex — an unlocked early-out could
     * miss an in-flight link and orphan the entry on a dead scope */
    oxl_mu_lock(&rt_cap_mu);
    if (!s->caps) { oxl_mu_unlock(&rt_cap_mu); return; }
    RtCapEntry *e = s->caps;
    while (e) {
        RtCapEntry *n = e->snext;
        int b = rt_cap_bucket(e->ptr);
        RtCapEntry **pp = &rt_cap_tab[b];
        while (*pp) {
            if (*pp == e) { *pp = e->hnext; break; }
            pp = &(*pp)->hnext;
        }
        e = n;
    }
    s->caps = NULL;
    oxl_mu_unlock(&rt_cap_mu);
}

/* unlink the entry describing buffer `ptr`, if any — scope teardown
 * is not the only way a registered buffer dies: a scope-tracked heap
 * block is individually freeable mid-scope (rt_free, rt_str_free,
 * chan drop_elem). Without this the table keeps a {ptr→cap} grant on
 * dead memory, and an unrelated allocation landing on the same address
 * gets in-place writes past its real capacity. */
static void rt_cap_drop(const char *ptr) {
    oxl_mu_lock(&rt_cap_mu);
    int b = rt_cap_bucket(ptr);
    RtCapEntry **pp = &rt_cap_tab[b];
    while (*pp) {
        RtCapEntry *e = *pp;
        if (e->ptr == ptr) {
            *pp = e->hnext;
            RtScope *s = e->scope;
            if (s) {
                RtCapEntry **sp = &s->caps;
                while (*sp) {
                    if (*sp == e) { *sp = e->snext; break; }
                    sp = &(*sp)->snext;
                }
            }
            break;
        }
        pp = &(*pp)->hnext;
    }
    oxl_mu_unlock(&rt_cap_mu);
}

OxlStr rt_strcat(OxlStr a, OxlStr b) {
    if (b.n == 0) return a;   /* appending nothing must not allocate */
    RtScope *s = tls_alloc_scope;
    if (s) {
        /* in-place fast path: hit + room → append inside a's headroom.
         * The memcpy stays inside rt_cap_mu on purpose: the same
         * critical section is what makes flush-vs-write airtight —
         * teardown unlinks entries before the buffers die, and a live
         * write always completes before its entry can be dropped. */
        oxl_mu_lock(&rt_cap_mu);
        char *ap = (char *)a.p;
        RtCapEntry *e = rt_cap_tab[rt_cap_bucket(ap)];
        for (; e; e = e->hnext) {
            if (e->ptr == ap) {
                if (a.n == e->len && a.n + b.n + 1 <= e->cap) {
                    memcpy(ap + a.n, b.p, b.n);
                    e->len = a.n + b.n;
                    ap[a.n + b.n] = 0;
                    oxl_mu_unlock(&rt_cap_mu);
                    return (OxlStr){ a.p, a.n + b.n };
                }
                break;
            }
        }
        oxl_mu_unlock(&rt_cap_mu);
    }
    /* slow path registers the result with headroom so the NEXT append
     * amortizes — doubling growth keeps total copies O(final size).
     * Buffer and entry allocate in `s` directly (not whatever scope
     * tls_scope happens to name mid-call) so the
     * entry-scope == buffer-scope invariant is structural. */
    int64_t need = a.n + b.n + 1;
    int64_t cap = need < 64 ? 64 : (need > INT64_MAX / 2 ? need : need * 2);
    char *p = alloc_in(s, cap, 0);
    memcpy(p, a.p, a.n);
    memcpy(p + a.n, b.p, b.n);
    p[a.n + b.n] = 0;
    /* dead scopes refuse entries — the dead-check and the push must be
     * atomic against strcap_flush draining this scope on another thread
     * (foreign rt_scope_set bind without task-pending coverage). Both
     * run under rt_cap_mu: teardown writes dead before its flush takes
     * the lock, so a post-flush push reads dead==1 and refuses, while a
     * pre-flush push links normally for the flush to unlink (#405) */
    if (s) {
        RtCapEntry *e = alloc_in(s, (int64_t)sizeof(RtCapEntry), 0);
        e->ptr = p;
        e->cap = cap;
        e->len = a.n + b.n;
        e->scope = s;
        oxl_mu_lock(&rt_cap_mu);
        if (!s->dead) {
            int bk = rt_cap_bucket(p);
            e->hnext = rt_cap_tab[bk];
            rt_cap_tab[bk] = e;
            e->snext = s->caps;
            s->caps = e;
        }
        oxl_mu_unlock(&rt_cap_mu);
    }
    return (OxlStr){ p, a.n + b.n };
}

int rt_streq(OxlStr a, OxlStr b) {
    return a.n == b.n && memcmp(a.p, b.p, (size_t)a.n) == 0;
}

OxlStr rt_itoa(int64_t v) {
    char *p = rt_alloc(24);
    snprintf(p, 24, "%lld", (long long)v);
    return rt_str(p);
}

/* ---------------- slices ({ptr,len,cap,heap,base} headers, B3) ----------------
 * Borrow slices use the scope arena (bulk-freed at scope end); `own`
 * slices get a heap backing via rt_slice_own so the header can escape
 * its scope without dangling. The `heap` flag travels the header so
 * views and growth preserve the backing's domain. */

RtSlice rt_mkslice(int64_t n, int64_t esz) {
    RtSlice s;
    s.len = n;
    s.cap = n;
    s.heap = 0;
    s.ptr = n > 0 ? rt_alloc(n * esz) : 0;
    /* arena backing: base stays NULL — the field is strictly the
     * rt_alloc_own block a free path may release */
    s.base = 0;
    if (s.ptr) memset(s.ptr, 0, (size_t)(n * esz));
    return s;
}

RtSlice rt_slice_push(RtSlice s, int64_t esz, void *v) {
    if (s.len >= s.cap) {
        int64_t ncap = s.cap > 0 ? s.cap * 2 : 4;
        /* growth keeps the backing's domain: arena stays scope-lived,
         * heap stays escape-safe. The old block is abandoned, not
         * freed: sibling views may still alias it, and own blocks are
         * untracked — the release point is rt_slice_free/drop on the
         * owning header (which reads `base`, not the resliced ptr) */
        void *nb = s.heap ? rt_alloc_own(ncap * esz) : rt_alloc(ncap * esz);
        if (s.ptr) memcpy(nb, s.ptr, (size_t)(s.len * esz));
        s.ptr = nb;
        s.base = s.heap ? nb : 0;
        s.cap = ncap;
    }
    memcpy((char *)s.ptr + s.len * esz, v, (size_t)esz);
    s.len++;
    return s;
}

/* own []T: boxed header + private heap copy of the backing — escaping
 * the scope can't leave the elements pointing into a freed arena */
RtSlice *rt_slice_own(RtSlice s, int64_t esz) {
    RtSlice *b = rt_alloc_own(sizeof *b);
    *b = s;
    b->base = 0;
    if (s.ptr && s.cap > 0) {
        void *nb = rt_alloc_own(s.cap * esz);
        memcpy(nb, s.ptr, (size_t)(s.len * esz));
        b->ptr = nb;
        b->base = nb;
    }
    b->heap = 1;
    return b;
}

/* native-lane spelling: aggregates pass by pointer there — forward to
 * the by-value form so both lanes share the one implementation. */
RtSlice *rt_slice_ownp(RtSlice *s, int64_t esz) {
    return rt_slice_own(*s, esz);
}
RtSlice rt_slice_pushp(RtSlice *s, int64_t esz, void *v) { return rt_slice_push(*s, esz, v); }

/* release an own slice: the backing block (via base — a resliced
 * slice's ptr is interior and can't reach the header) then the box.
 * base==NULL means the backing isn't an rt_own block — nothing to do
 * there; the box itself is always rt_alloc_own'd. */
void rt_slice_free(RtSlice *s) {
    if (!s) return;
    if (s->base) rt_free(s->base);
    rt_free(s);
}

const char *rt_cstr(OxlStr s) {
    char *p = rt_alloc(s.n + 1);
    memcpy(p, s.p, s.n);
    p[s.n] = 0;
    return p;
}

static void wr(OxlStr s) { fwrite(s.p, 1, (size_t)s.n, stdout); }
void rt_print_str(OxlStr s) { wr(s); }
void rt_println_str(OxlStr s) { wr(s); wr(rt_str("\n")); fflush(stdout); }
void rt_print_i64(int64_t v) { printf("%lld", (long long)v); }
void rt_println_i64(int64_t v) { printf("%lld\n", (long long)v); fflush(stdout); }
void rt_print_f64(double v) { printf("%.15g", v); }
void rt_println_f64(double v) { printf("%.15g\n", v); fflush(stdout); }

void rt_sleep(int64_t secs) {
    if (rt_cancelled()) task_unwind();
    sleep_us(secs * 1000000);
}

/* ms-granularity variant — same suspend contract as rt_sleep */
void rt_msleep(int64_t ms) {
    if (rt_cancelled()) task_unwind();
    if (ms > 0) sleep_us(ms * 1000);
}

/* ---------------- args, strings, buffers ---------------- */

static int g_argc;
static char **g_argv;
void rt_set_args(int argc, char **argv) { g_argc = argc; g_argv = argv; }
int64_t rt_argc(void) { return g_argc; }
OxlStr rt_argv(int64_t i) {
    if (i < 0 || i >= g_argc) return rt_str("");
    return rt_str(g_argv[i]);
}

int64_t rt_len(OxlStr s) { return s.n; }
int64_t rt_byteat(OxlStr s, int64_t i) {
    if (i < 0 || i >= s.n) return -1;
    return (uint8_t)s.p[i];
}
OxlStr rt_substr(OxlStr s, int64_t a, int64_t b) {
    if (a < 0) a = 0;
    if (b > s.n) b = s.n;
    if (a >= b) return rt_str("");
    char *p = rt_alloc(b - a + 1);
    memcpy(p, s.p + a, b - a);
    p[b - a] = 0;
    return (OxlStr){ p, b - a };
}
int64_t rt_find(OxlStr s, OxlStr sub) {
    for (int64_t i = 0; i + sub.n <= s.n; i++)
        if (memcmp(s.p + i, sub.p, (size_t)sub.n) == 0) return i;
    return -1;
}
int64_t rt_atoi(OxlStr s) { return strtoll(rt_cstr(s), NULL, 10); }

double rt_atof(OxlStr s) { return strtod(rt_cstr(s), NULL); }

OxlStr rt_ftoa(double v) {
    char *p = rt_alloc(40);
    snprintf(p, 40, "%.15g", v);
    return rt_str(p);
}
/* %.*g at a caller-chosen precision — fmt's float printer walks
   precisions to find the shortest repr that round-trips (Rust
   Display semantics), which the fixed %.15g of rt_ftoa can't reach */
OxlStr rt_ftoa_p(double v, int64_t prec) {
    int n = snprintf(NULL, 0, "%.*g", (int)prec, v);
    if (n < 0) return rt_str("");          /* snprintf size failure (huge prec / alloc) */
    char *p = rt_alloc(n + 1);
    int w = snprintf(p, n + 1, "%.*g", (int)prec, v);
    if (w < 0) { p[0] = 0; return rt_str(""); }
    return rt_str(p);
}

void *rt_mkbuf(int64_t size) { return rt_alloc_own(size); }
OxlStr rt_bufstr(void *buf, int64_t n) {
    char *p = rt_alloc(n + 1);
    memcpy(p, buf, (size_t)n);
    p[n] = 0;
    return (OxlStr){ p, n };
}
void rt_poke8(void *buf, int64_t off, int64_t v) { ((uint8_t *)buf)[off] = (uint8_t)v; }
void rt_poke16(void *buf, int64_t off, int64_t v) {
    uint8_t *p = (uint8_t *)buf + off;
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}
void rt_poke32(void *buf, int64_t off, int64_t v) {
    uint8_t *p = (uint8_t *)buf + off;
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}
#ifdef OXL_NET
int64_t rt_htons(int64_t v) { return htons((uint16_t)v); }
int64_t rt_htonl(int64_t v) { return htonl((uint32_t)v); }
#endif /* OXL_NET */

/* ---------------- file io + process ---------------- */

/* env probe for the module system — "" when unset (matches the seed's
 * Option env semantics at the call sites that use it) */
OxlStr rt_getenv(OxlStr name) {
    char *cp = rt_alloc(name.n + 1);
    memcpy(cp, name.p, (size_t)name.n);
    cp[name.n] = 0;
    const char *v = getenv(cp);
    return v ? rt_str(v) : rt_str("");
}

/* file-exists probe — stat, not fopen: dirs, unreadable entries and
 * permission-denied paths still exist, and callers (remove_all, module
 * resolve) make deletion decisions on this answer */
int64_t rt_fexists(OxlStr path) {
    char *cp = rt_alloc(path.n + 1);
    memcpy(cp, path.p, (size_t)path.n);
    cp[path.n] = 0;
#ifdef _WIN32
    return GetFileAttributesA(cp) != INVALID_FILE_ATTRIBUTES ? 1 : 0;
#else
    struct stat st;
    return stat(cp, &st) == 0 ? 1 : 0;
#endif
}

OxlStr rt_fullpath(OxlStr path) {
    char *cp = rt_alloc(path.n + 1);
    memcpy(cp, path.p, (size_t)path.n);
    cp[path.n] = 0;
#ifdef _WIN32
    char *r = _fullpath(NULL, cp, 0);
    /* _fullpath is lexical only — it never checks existence, while
     * realpath(3) fails on a missing target. Honor the shared
     * existence contract by probing the resolved path. */
    if (r && GetFileAttributesA(r) == INVALID_FILE_ATTRIBUTES) {
        free(r);
        r = NULL;
    }
#else
    char *r = realpath(cp, NULL);
#endif
    if (!r) return rt_str("");
    size_t n = strlen(r);
    char *out = rt_alloc((int64_t)n + 1);
#ifdef _WIN32
    /* canonical paths compare by prefix — emit the oxl separator */
    for (size_t i = 0; i < n; i++) out[i] = r[i] == '\\' ? '/' : r[i];
#else
    memcpy(out, r, n);
#endif
    out[n] = 0;
    free(r);
    /* realpath(3) and Rust canonicalize never emit a trailing
     * separator, but Windows _fullpath keeps one on "dir/."-style
     * input — strip it unless the result is a root ("/", "X:/") so
     * canonical-path comparisons hold across platforms */
    if (n > 1 && out[n - 1] == '/' && !(n == 3 && out[1] == ':'))
        out[--n] = 0;
    return (OxlStr){ out, (int64_t)n };
}

/* exepath: the running binary's canonical path — argv(0) is a bare
 * name under PATH lookup, so exe-anchored walks (driver's runtime/
 * probe, checker's std/ probe) resolve here first, mirroring the
 * seed's std::env::current_exe */
OxlStr rt_exepath(void) {
#if defined(_WIN32)
    DWORD cap = 512;
    char *buf = rt_alloc(cap);
    DWORD n;
    for (;;) {
        n = GetModuleFileNameA(NULL, buf, cap);
        if (n == 0) return rt_str("");
        if (n < cap - 1) break;
        cap *= 2;
        buf = rt_alloc(cap);
    }
    for (DWORD i = 0; i < n; i++) buf[i] = buf[i] == '\\' ? '/' : buf[i];
    return (OxlStr){ buf, (int64_t)n };
#elif defined(__APPLE__)
    uint32_t cap = 4096;
    char *buf = rt_alloc(cap);
    if (_NSGetExecutablePath(buf, &cap) != 0) {
        buf = rt_alloc(cap);
        if (_NSGetExecutablePath(buf, &cap) != 0) return rt_str("");
    }
    /* the returned path may carry symlinks — realpath it so the
     * exe-walk anchors at the true install dir */
    char *r = realpath(buf, NULL);
    if (!r) return (OxlStr){ buf, (int64_t)strlen(buf) };
    size_t n = strlen(r);
    char *out = rt_alloc((int64_t)n + 1);
    memcpy(out, r, n);
    out[n] = 0;
    free(r);
    return (OxlStr){ out, (int64_t)n };
#else
    ssize_t cap = 4096;
    char *buf = rt_alloc(cap);
    ssize_t n = readlink("/proc/self/exe", buf, (size_t)cap - 1);
    if (n <= 0) return rt_str("");
    if (n >= cap - 1) {
        cap = (ssize_t)n + 1;
        buf = rt_alloc(cap);
        n = readlink("/proc/self/exe", buf, (size_t)cap - 1);
        if (n <= 0) return rt_str("");
    }
    buf[n] = 0;
    return (OxlStr){ buf, (int64_t)n };
#endif
}

OxlStr rt_readfile(OxlStr path) {
    char *cp = rt_alloc(path.n + 1);
    memcpy(cp, path.p, (size_t)path.n);
    cp[path.n] = 0;
    FILE *f = fopen(cp, "rb");
    if (!f) return rt_str("");
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    if (n < 0) { fclose(f); return rt_str(""); }
    fseek(f, 0, SEEK_SET);
    char *buf = rt_alloc(n + 1);
    n = (long)fread(buf, 1, (size_t)n, f);
    fclose(f);
    buf[n] = 0;
    return (OxlStr){ buf, n };
}

int64_t rt_writefile(OxlStr path, OxlStr data) {
    char *cp = rt_alloc(path.n + 1);
    memcpy(cp, path.p, (size_t)path.n);
    cp[path.n] = 0;
    FILE *f = fopen(cp, "wb");
    if (!f) return -1;
    size_t w = fwrite(data.p, 1, (size_t)data.n, f);
    int cerr = fclose(f);
    return (w == (size_t)data.n && cerr == 0) ? 0 : -1;
}

void rt_exit(int64_t code) { exit((int)code); }

/* directory probe — fopen("dir") succeeds on POSIX so readability
 * can't stand in for it; resolve must know dir-vs-file-vs-missing */
int64_t rt_isdir(OxlStr path) {
    char *cp = rt_alloc(path.n + 1);
    memcpy(cp, path.p, (size_t)path.n);
    cp[path.n] = 0;
#ifdef _WIN32
    DWORD a = GetFileAttributesA(cp);
    return (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) ? 1 : 0;
#else
    struct stat st;
    return (stat(cp, &st) == 0 && S_ISDIR(st.st_mode)) ? 1 : 0;
#endif
}

/* regular-file probe — lstat-style: a symlink is NOT a regular file,
 * so module-cache hashing skips links exactly like the seed's
 * DirEntry::file_type().is_file() */
int64_t rt_isfile(OxlStr path) {
    char *cp = rt_alloc(path.n + 1);
    memcpy(cp, path.p, (size_t)path.n);
    cp[path.n] = 0;
#ifdef _WIN32
    DWORD a = GetFileAttributesA(cp);
    return (a != INVALID_FILE_ATTRIBUTES
            && !(a & FILE_ATTRIBUTE_DIRECTORY)
            && !(a & FILE_ATTRIBUTE_REPARSE_POINT)) ? 1 : 0;
#else
    struct stat st;
    return (lstat(cp, &st) == 0 && S_ISREG(st.st_mode)) ? 1 : 0;
#endif
}

/* regular-file probe — stat-style: follows symlinks, matching the
 * seed's Path::is_file() (fs::metadata). Manifest and workspace
 * discovery use this; the hashing walk keeps rt_isfile's lstat
 * semantics so links are skipped like DirEntry::file_type() */
int64_t rt_isfilex(OxlStr path) {
    char *cp = rt_alloc(path.n + 1);
    memcpy(cp, path.p, (size_t)path.n);
    cp[path.n] = 0;
#ifdef _WIN32
    DWORD a = GetFileAttributesA(cp);
    /* a link's directory bit mirrors its target type on Windows, so
     * dropping the reparse-point exclusion follows like stat() does */
    if (a == INVALID_FILE_ATTRIBUTES || (a & FILE_ATTRIBUTE_DIRECTORY))
        return 0;
    if (a & FILE_ATTRIBUTE_REPARSE_POINT) {
        /* GetFileAttributesA reports the link itself even when its
         * target dangles — stat() would fail ENOENT — so probe the
         * resolved target (access 0 = metadata query, no open mode) */
        HANDLE h = CreateFileA(cp, 0,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
        if (h == INVALID_HANDLE_VALUE) return 0;
        CloseHandle(h);
    }
    return 1;
#else
    struct stat st;
    return (stat(cp, &st) == 0 && S_ISREG(st.st_mode)) ? 1 : 0;
#endif
}

/* symlink probe — lstat-style: module-cache hashing must skip links
 * wholesale, matching DirEntry::file_type() which reports the link
 * itself as neither dir nor file */
int64_t rt_islnk(OxlStr path) {
    char *cp = rt_alloc(path.n + 1);
    memcpy(cp, path.p, (size_t)path.n);
    cp[path.n] = 0;
#ifdef _WIN32
    DWORD a = GetFileAttributesA(cp);
    return (a != INVALID_FILE_ATTRIBUTES
            && (a & FILE_ATTRIBUTE_REPARSE_POINT)) ? 1 : 0;
#else
    struct stat st;
    return (lstat(cp, &st) == 0 && S_ISLNK(st.st_mode)) ? 1 : 0;
#endif
}

/* stat: one metadata read for the os.Stat surface — out[0..3] carry
 * {size, mtime_ns, mode, is_dir} through the extern's `mut []int`.
 * stat(2) follows symlinks like Go's os.Stat; mtime is nanoseconds
 * since the unix epoch — FILETIME's 100ns ticks lose two digits under
 * the 1601->1970 epoch shift. Windows mode is synthesized (no DACL
 * mapping): type bits + a read-only-derived 0444 vs 0666. */
int64_t rt_stat(OxlStr path, RtSlice *out) {
    if (path.n > 0 && memchr(path.p, 0, (size_t)path.n)) return -EINVAL;
    if (!out || out->len < 4) return -EINVAL;
    const char *cp = rt_cstr(path);
    int64_t *o = (int64_t *)out->ptr;
#ifdef _WIN32
    /* stat(2) follows links, so a metadata read does too: open the
     * target with access-0 (metadata only — BACKUP_SEMANTICS admits
     * directories, rt_isfilex's pattern) and read its info. */
    HANDLE h = CreateFileA(cp, 0,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) return RT_GLE();
    BY_HANDLE_FILE_INFORMATION i;
    if (!GetFileInformationByHandle(h, &i)) {
        DWORD e = GetLastError();
        CloseHandle(h);
        return -((int64_t)e | RT_GLE_TAG);
    }
    CloseHandle(h);
    int64_t dir = (i.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    ULARGE_INTEGER ft;
    ft.LowPart = i.ftLastWriteTime.dwLowDateTime;
    ft.HighPart = i.ftLastWriteTime.dwHighDateTime;
    o[0] = ((int64_t)i.nFileSizeHigh << 32) | i.nFileSizeLow;
    /* FILETIME 0 (filesystems that don't track timestamps) and values
     * outside ~1678-2262 overflow the epoch shift — report 0 rather
     * than wrap to a nonsense ns count */
    if (ft.QuadPart == 0) {
        o[1] = 0;
    } else {
        int64_t ns = ((int64_t)ft.QuadPart - 116444736000000000LL) * 100;
        o[1] = ns < 0 ? 0 : ns;
    }
    o[2] = (dir ? 0040000 : 0100000)
         | ((i.dwFileAttributes & FILE_ATTRIBUTE_READONLY) ? 0444 : 0666);
    o[3] = dir;
#else
    struct stat st;
    if (stat(cp, &st) != 0) return -(int64_t)errno;
    o[0] = (int64_t)st.st_size;
#if defined(__APPLE__)
    o[1] = (int64_t)st.st_mtimespec.tv_sec * 1000000000
         + (int64_t)st.st_mtimespec.tv_nsec;
#else
    o[1] = (int64_t)st.st_mtim.tv_sec * 1000000000
         + (int64_t)st.st_mtim.tv_nsec;
#endif
    o[2] = (int64_t)st.st_mode;
    o[3] = S_ISDIR(st.st_mode) ? 1 : 0;
#endif
    return 0;
}

/* --- fd-level I/O: the io.Reader/Writer substrate ---
 * Thin veneers over OS fds; oxl sees int handles. -1 on open failure,
 * read/write return byte counts or -1. RtSlice is the natural buffer —
 * `b: []byte` extern args arrive as the {ptr,len,cap,heap,base} header */
/* path externs reject embedded NUL — an OxlStr can carry one, and a
 * silent C-string truncation would open/remove the wrong file */
int64_t rt_open_read(OxlStr path) {
    if (path.n > 0 && memchr(path.p, 0, (size_t)path.n)) return -EINVAL;
    const char *cp = rt_cstr(path);
#ifdef _WIN32
    int fd = _open(cp, _O_RDONLY | _O_BINARY);
#else
    int fd = open(cp, O_RDONLY);
#endif
    return fd < 0 ? -(int64_t)errno : fd;
}

int64_t rt_open_write(OxlStr path) {
    if (path.n > 0 && memchr(path.p, 0, (size_t)path.n)) return -EINVAL;
    const char *cp = rt_cstr(path);
#ifdef _WIN32
    int fd = _open(cp, _O_WRONLY | _O_CREAT | _O_TRUNC | _O_BINARY, 0666);
#else
    int fd = open(cp, O_WRONLY | O_CREAT | O_TRUNC, 0666);
#endif
    return fd < 0 ? -(int64_t)errno : fd;
}

/* open_write_mode: exclusive create under a caller-chosen access
 * mode — POSIX creates with (mode|0200)&0777, umask-masked by
 * open(2) per the usual create contract. Owner-write is forced on
 * so a read-only source's stage still accepts its staged content;
 * the caller lands the real mode after the write completes.
 * Windows has no DACL translation for a POSIX mode, so the stage is
 * always born under an owner-only DACL regardless of mode — the
 * read-only attribute rides in via rt_clone_attrs. `src` names the
 * file being replaced: on Windows an EFS-encrypted
 * source puts FILE_ATTRIBUTE_ENCRYPTED on the create so the stage
 * is born encrypted — a default create would leave content written
 * plaintext, and the rename would carry the loss onto the source.
 * EFS needs NTFS, so an encrypted source implies the same-volume
 * stage can take the attribute; an attribute read failure fails the
 * open rather than silently creating the stage unencrypted.
 * O_EXCL/_O_EXCL make the create atomic: an occupied pathname fails
 * -EEXIST instead of truncating through a symlink planted between a
 * caller's existence check and the open. */
int64_t rt_open_write_mode(OxlStr path, int64_t mode, OxlStr src) {
    if (path.n > 0 && memchr(path.p, 0, (size_t)path.n)) return -EINVAL;
    if (src.n > 0 && memchr(src.p, 0, (size_t)src.n)) return -EINVAL;
    const char *cp = rt_cstr(path);
#ifdef _WIN32
    (void)mode;
    const char *csp = rt_cstr(src);
    DWORD sattr = GetFileAttributesA(csp);
    if (sattr == INVALID_FILE_ATTRIBUTES) {
        DWORD se = GetLastError();
        return -((int64_t)se | RT_GLE_TAG);
    }
    DWORD cflags = FILE_ATTRIBUTE_NORMAL;
    if (sattr & FILE_ATTRIBUTE_ENCRYPTED) cflags = FILE_ATTRIBUTE_ENCRYPTED;
    /* Born restrictive: an owner-only DACL on the staging file
     * closes the window where inherited parent ACEs could expose
     * staged contents before the caller's rt_clone_attrs carries the
     * source DACL across. CREATE_NEW keeps the exclusive-create
     * contract; share mode 0 holds the stage closed to other opens
     * for the write's duration. "OW" is the owner-rights SID — the
     * creating account keeps full access on every setup. */
    SECURITY_ATTRIBUTES sa;
    PSECURITY_DESCRIPTOR rsd = NULL;
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = FALSE;
    sa.lpSecurityDescriptor = NULL;
    /* Fail closed: a stage created under default security would
     * reopen the inherited-ACE window this create exists to close. */
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorA(
            "D:P(A;;GA;;;OW)", SDDL_REVISION_1, &rsd, NULL)) {
        DWORD ce = GetLastError();
        return ce ? -((int64_t)ce | RT_GLE_TAG) : -(int64_t)EACCES;
    }
    sa.lpSecurityDescriptor = rsd;
    /* GENERIC_WRITE alone denies SetSecurityInfo — the stage's
     * handle must also carry WRITE_DAC|WRITE_OWNER so the caller's
     * rt_clone_attrs can land the source DACL/owner. The stage is
     * created by us, so the rights are granted. */
    HANDLE h = CreateFileA(cp, GENERIC_WRITE | WRITE_DAC | WRITE_OWNER,
                           0, &sa, CREATE_NEW, cflags, NULL);
    if (rsd) LocalFree((HLOCAL)rsd);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        return e == ERROR_FILE_EXISTS
                   ? -(int64_t)EEXIST
                   : -((int64_t)e | RT_GLE_TAG);
    }
    int fd = _open_osfhandle((intptr_t)h, _O_WRONLY | _O_BINARY);
    if (fd < 0) { CloseHandle(h); return -(int64_t)EIO; }
    return fd;
#else
    /* Caller-chosen create mode, umask-masked by open(2) itself.
     * fmt -w passes 0600: the stage carries the creator's owner and
     * group until rt_clone_attrs applies the source's, and 0600
     * keeps staged contents private for that window regardless of
     * how permissive the source's mode is. Owner-write is forced
     * so a read-only source's stage still accepts its content. */
    (void)src;
    int fd = open(cp, O_WRONLY | O_CREAT | O_EXCL | O_TRUNC,
                  (int)(mode | 0200) & 0777);
    return fd < 0 ? -(int64_t)errno : fd;
#endif
}

/* clone_attrs: carry the *open* source's security onto the *open*
 * stage — a staged replace (fmt -w) must clone attrs from the same
 * file it read, not whatever the source path resolves to later:
 * fstat/fchown/fchmod close the check-to-use race where a swapped
 * source in a shared directory would lend the stage a
 * replacement's owner/group. POSIX fchown lands owner+group first,
 * then fchmod the source mode — the window between them grants
 * nothing beyond the source owner's access, and a caller without
 * privilege to restore a foreign owner/group fails here rather
 * than silently re-owning the file. Windows works the descriptors'
 * handles: GetSecurityInfo/SetSecurityInfo carry owner and DACL in
 * one call — a NULL source DACL (world access) is propagated as a
 * NULL DACL, and SE_DACL_PROTECTED travels with it so dst doesn't
 * keep inheriting parent ACEs — and the read-only attribute rides
 * over via FILE_BASIC_INFO with times pinned to -1 (unchanged). */
int64_t rt_clone_attrs(int64_t sfd, int64_t dfd) {
#ifdef _WIN32
    HANDLE sh = (HANDLE)_get_osfhandle((int)sfd);
    HANDLE dh = (HANDLE)_get_osfhandle((int)dfd);
    if (sh == INVALID_HANDLE_VALUE || dh == INVALID_HANDLE_VALUE)
        return -(int64_t)EBADF;
    PSID owner = NULL;
    PACL dacl = NULL;
    PSECURITY_DESCRIPTOR sd = NULL;
    DWORD r = GetSecurityInfo(sh, SE_FILE_OBJECT,
                              OWNER_SECURITY_INFORMATION |
                              DACL_SECURITY_INFORMATION,
                              &owner, NULL, &dacl, NULL, &sd);
    if (r != ERROR_SUCCESS) return -((int64_t)r | RT_GLE_TAG);
    int64_t rc = 0;
    SECURITY_DESCRIPTOR_CONTROL ctl = 0;
    DWORD rev = 0;
    if (!GetSecurityDescriptorControl(sd, &ctl, &rev)) {
        rc = RT_GLE();
    } else {
        DWORD prot = (ctl & SE_DACL_PROTECTED)
                         ? PROTECTED_DACL_SECURITY_INFORMATION
                         : UNPROTECTED_DACL_SECURITY_INFORMATION;
        r = SetSecurityInfo(dh, SE_FILE_OBJECT,
                            OWNER_SECURITY_INFORMATION |
                            DACL_SECURITY_INFORMATION | prot,
                            owner, NULL, dacl, NULL);
        if (r != ERROR_SUCCESS) rc = -((int64_t)r | RT_GLE_TAG);
    }
    if (sd) LocalFree((HLOCAL)sd);
    if (rc != 0) return rc;
    FILE_BASIC_INFO sbi;
    if (!GetFileInformationByHandleEx(sh, FileBasicInfo, &sbi,
                                      sizeof(sbi)))
        return RT_GLE();
    FILE_BASIC_INFO dbi;
    /* -1 in a FILE_BASIC_INFO time member leaves the value
     * unchanged — only FileAttributes is carried */
    dbi.CreationTime.QuadPart = dbi.LastAccessTime.QuadPart =
        dbi.LastWriteTime.QuadPart = dbi.ChangeTime.QuadPart = -1;
    dbi.FileAttributes = sbi.FileAttributes;
    if (!SetFileInformationByHandle(dh, FileBasicInfo, &dbi,
                                    sizeof(dbi)))
        return RT_GLE();
    return 0;
#else
    (void)sfd;
    (void)dfd;
    struct stat ss;
    if (fstat((int)sfd, &ss) != 0) return -(int64_t)errno;
    if (fchown((int)dfd, ss.st_uid, ss.st_gid) != 0)
        return -(int64_t)errno;
    if (fchmod((int)dfd, ss.st_mode & 0777) != 0)
        return -(int64_t)errno;
    return 0;
#endif
}

/* the read window is the slice's LEN — `b[:n]` sub-slices keep the
 * parent's cap, and the Read contract is len(p) bytes max */
int64_t rt_fd_read(int64_t fd, RtSlice b) {
#ifdef _WIN32
    int n = _read((int)fd, b.ptr, (unsigned)b.len);
#else
    ssize_t n = read((int)fd, b.ptr, (size_t)b.len);
#endif
    return n < 0 ? -(int64_t)errno : (int64_t)n;
}

int64_t rt_fd_write(int64_t fd, RtSlice b) {
#ifdef _WIN32
    int n = _write((int)fd, b.ptr, (unsigned)b.len);
#else
    ssize_t n = write((int)fd, b.ptr, (size_t)b.len);
#endif
    return n < 0 ? -(int64_t)errno : (int64_t)n;
}

OxlStr rt_errstr(int64_t code) {
#ifdef _WIN32
    /* two error domains share this channel: errno (strerror) and
     * Win32 GetLastError. The primitives tag Win32 codes with
     * RT_GLE_TAG so they can't be misreported as errno text */
    if (code & RT_GLE_TAG) {
        char *buf = rt_alloc(256);
        DWORD n = FormatMessageA(
            FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
            NULL, (DWORD)(code & ~RT_GLE_TAG),
            MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), buf, 255, NULL);
        while (n > 0 && (buf[n - 1] == '\r' || buf[n - 1] == '\n' ||
               buf[n - 1] == '.' || buf[n - 1] == ' '))
            buf[--n] = 0;
        if (n == 0) return rt_str("win32 error");
        return (OxlStr){ buf, (int64_t)n };
    }
#endif
    const char *m = strerror((int)code);
    return m ? rt_str(m) : rt_str("unknown error");
}

int64_t rt_fd_close(int64_t fd) {
    /* close can fail — deferred write errors (NFS, full fs) surface
     * here; callers need the errno, not a void */
#ifdef _WIN32
    int r = _close((int)fd);
#else
    int r = close((int)fd);
#endif
    return r < 0 ? -(int64_t)errno : 0;
}

/* --- terminal probes + raw mode ---
 * isatty/size/raw are the TUI substrate: character-at-a-time stdin
 * without echo, window dimensions, and a restore handle so a crash
 * path can still hand the terminal back. rt_term_raw returns an
 * opaque heap handle the caller MUST pass back to rt_term_restore —
 * the saved attributes can't live in a static because nested or
 * multi-fd raw sessions would clobber each other. */
int64_t rt_isatty(int64_t fd) {
#ifdef _WIN32
    return _isatty((int)fd) ? 1 : 0;
#else
    return isatty((int)fd) ? 1 : 0;
#endif
}

/* packed (w << 32) | h — a tty is at most a few hundred cells on an
 * axis, and a single int return keeps the extern signature flat.
 * -errno on failure (ENOTTY when fd isn't a terminal). */
int64_t rt_term_size(int64_t fd) {
#ifdef _WIN32
    HANDLE h = (HANDLE)_get_osfhandle((int)fd);
    CONSOLE_SCREEN_BUFFER_INFO ci;
    if (h == INVALID_HANDLE_VALUE || !GetConsoleScreenBufferInfo(h, &ci))
        return -(int64_t)ENOTTY;
    int64_t w = ci.srWindow.Right - ci.srWindow.Left + 1;
    int64_t hh = ci.srWindow.Bottom - ci.srWindow.Top + 1;
    return (w << 32) | (uint32_t)hh;
#else
    struct winsize ws;
    if (ioctl((int)fd, TIOCGWINSZ, &ws) != 0) return -(int64_t)errno;
    return ((int64_t)ws.ws_col << 32) | (uint32_t)ws.ws_row;
#endif
}

int64_t rt_term_raw(int64_t fd) {
#ifdef _WIN32
    /* console "raw" = no line buffering, no echo; processed output
     * stays so ANSI still renders. The saved mode rides in the same
     * heap slot shape as the POSIX termios pointer. */
    HANDLE h = (HANDLE)_get_osfhandle((int)fd);
    DWORD *old = (DWORD *)malloc(sizeof(DWORD));
    if (!old) return -(int64_t)ENOMEM;
    DWORD mode;
    if (h == INVALID_HANDLE_VALUE || !GetConsoleMode(h, &mode)) {
        free(old);
        return -(int64_t)ENOTTY;
    }
    *old = mode;
    DWORD raw = mode & ~(ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT);
    if (!SetConsoleMode(h, raw)) {
        free(old);
        return -(int64_t)ENOTTY;
    }
    return (int64_t)(intptr_t)old;
#else
    struct termios *ts = (struct termios *)malloc(sizeof(struct termios));
    if (!ts) return -(int64_t)ENOMEM;
    if (tcgetattr((int)fd, ts) != 0) {
        int e = errno;
        free(ts);
        return -(int64_t)e;
    }
    struct termios raw = *ts;
    cfmakeraw(&raw);
    if (tcsetattr((int)fd, TCSANOW, &raw) != 0) {
        int e = errno;
        free(ts);
        return -(int64_t)e;
    }
    return (int64_t)(intptr_t)ts;
#endif
}

int64_t rt_term_restore(int64_t fd, int64_t handle) {
    if (handle == 0) return -(int64_t)EINVAL;
#ifdef _WIN32
    HANDLE h = (HANDLE)_get_osfhandle((int)fd);
    DWORD *old = (DWORD *)(intptr_t)handle;
    int r = 0;
    if (h == INVALID_HANDLE_VALUE || !SetConsoleMode(h, *old))
        r = ENOTTY;
    free(old);
    return r ? -(int64_t)r : 0;
#else
    struct termios *ts = (struct termios *)(intptr_t)handle;
    int r = tcsetattr((int)fd, TCSANOW, ts);
    int e = errno;
    free(ts);
    return r != 0 ? -(int64_t)e : 0;
#endif
}

/* --- process signal observation ---
 * Minimal poll model: arm(name) installs a flag-setting handler,
 * take(name) reads-and-clears. The handler only writes a
 * sig_atomic_t — POSIX-async-signal-safe by construction. Names
 * resolve through the platform's own SIG* constants so Linux/macOS
 * numbering differences never reach .oxl code. SIGKILL/SIGSTOP can't
 * be caught — sigaction fails EINVAL and the error propagates. */
#if defined(_NSIG)
#define OXL_NSIG _NSIG
#elif defined(NSIG)
#define OXL_NSIG NSIG
#else
#define OXL_NSIG 65
#endif

static volatile sig_atomic_t oxl_sig_flags[OXL_NSIG];

#ifdef _WIN32
/* per-signo armed mask — one shared console handler covers every
 * armable name, so the handler must decline events whose signal isn't
 * armed (return FALSE -> the OS default disposition still applies).
 * Without the mask, arming SIGTERM would leave Ctrl+C permanently
 * swallowed and disarm could never restore default behavior. */
static volatile sig_atomic_t oxl_sig_armed[OXL_NSIG];
#endif

static void oxl_sig_flag_handler(int signo) {
    if (signo > 0 && signo < OXL_NSIG) oxl_sig_flags[signo] = 1;
}

#ifdef _WIN32
/* console control events are the only signal-like input Windows
 * offers: CTRL_C -> SIGINT, CTRL_BREAK -> SIGBREAK, close/logoff/
 * shutdown -> SIGTERM so a TUI can still restore the terminal. The
 * handler runs on a new thread under the CRT — flag writes stay
 * atomic. */
static BOOL WINAPI oxl_win_ctrl_handler(DWORD ev) {
    int signo = 0;
    switch (ev) {
    case CTRL_C_EVENT: signo = 2; break;
    case CTRL_BREAK_EVENT: signo = 21; break;
    case CTRL_CLOSE_EVENT:
    case CTRL_LOGOFF_EVENT:
    case CTRL_SHUTDOWN_EVENT: signo = 15; break;
    default: return FALSE;
    }
    if (signo <= 0 || signo >= OXL_NSIG || !oxl_sig_armed[signo])
        return FALSE;
    oxl_sig_flags[signo] = 1;
    return TRUE;
}
#endif

static int64_t oxl_sig_lookup(OxlStr name, int *signo) {
    static const struct { const char *name; int signo; } tab[] = {
#ifdef _WIN32
        { "SIGINT", 2 }, { "SIGTERM", 15 }, { "SIGBREAK", 21 },
#else
        { "SIGHUP", SIGHUP }, { "SIGINT", SIGINT },
        { "SIGQUIT", SIGQUIT }, { "SIGILL", SIGILL },
        { "SIGTRAP", SIGTRAP }, { "SIGABRT", SIGABRT },
        { "SIGBUS", SIGBUS }, { "SIGFPE", SIGFPE },
        { "SIGKILL", SIGKILL }, { "SIGUSR1", SIGUSR1 },
        { "SIGSEGV", SIGSEGV }, { "SIGUSR2", SIGUSR2 },
        { "SIGPIPE", SIGPIPE }, { "SIGALRM", SIGALRM },
        { "SIGTERM", SIGTERM }, { "SIGCHLD", SIGCHLD },
        { "SIGCONT", SIGCONT }, { "SIGSTOP", SIGSTOP },
        { "SIGTSTP", SIGTSTP }, { "SIGTTIN", SIGTTIN },
        { "SIGTTOU", SIGTTOU }, { "SIGURG", SIGURG },
        { "SIGXCPU", SIGXCPU }, { "SIGXFSZ", SIGXFSZ },
        { "SIGVTALRM", SIGVTALRM }, { "SIGPROF", SIGPROF },
        { "SIGWINCH", SIGWINCH }, { "SIGIO", SIGIO },
        { "SIGSYS", SIGSYS },
#endif
        { NULL, 0 }
    };
    if (name.n > 0 && memchr(name.p, 0, (size_t)name.n)) return -EINVAL;
    char buf[16];
    if (name.n <= 0 || name.n >= (int64_t)sizeof(buf)) return -EINVAL;
    memcpy(buf, name.p, (size_t)name.n);
    buf[name.n] = 0;
    for (int i = 0; tab[i].name; i++) {
        if (strcmp(buf, tab[i].name) == 0) {
            *signo = tab[i].signo;
            return 0;
        }
    }
    return -EINVAL;
}

int64_t rt_signal_arm(OxlStr name) {
    int signo;
    int64_t r = oxl_sig_lookup(name, &signo);
    if (r != 0) return r;
#ifdef _WIN32
    /* one process-wide handler covers every armable name — the armed
     * mask is what disambiguates. Mark armed before installing so a
     * delivery racing the install can't be declined. Re-arming is
     * idempotent. */
    oxl_sig_armed[signo] = 1;
    if (!SetConsoleCtrlHandler(oxl_win_ctrl_handler, TRUE)) {
        oxl_sig_armed[signo] = 0;
        return -(int64_t)ENOTSUP;
    }
    return 0;
#else
    if (signo <= 0 || signo >= OXL_NSIG) return -(int64_t)EINVAL;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = oxl_sig_flag_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    if (sigaction(signo, &sa, NULL) != 0) return -(int64_t)errno;
    return 0;
#endif
}

int64_t rt_signal_disarm(OxlStr name) {
    int signo;
    int64_t r = oxl_sig_lookup(name, &signo);
    if (r != 0) return r;
#ifdef _WIN32
    /* the shared handler can't be unregistered per-name — clearing
     * the armed mask makes it decline this event again, which
     * restores the OS default disposition (terminate on Ctrl+C etc.) */
    if (signo > 0 && signo < OXL_NSIG) {
        oxl_sig_armed[signo] = 0;
        oxl_sig_flags[signo] = 0;
    }
    return 0;
#else
    if (signo <= 0 || signo >= OXL_NSIG) return -(int64_t)EINVAL;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = SIG_DFL;
    sigemptyset(&sa.sa_mask);
    if (sigaction(signo, &sa, NULL) != 0) return -(int64_t)errno;
    oxl_sig_flags[signo] = 0;
    return 0;
#endif
}

/* read-and-clear: 1 when the signal arrived since the last take,
 * 0 otherwise, -errno on a bad name. take() doubles as the poll —
 * an app looping on it sees each delivery exactly once. */
int64_t rt_signal_take(OxlStr name) {
    int signo;
    int64_t r = oxl_sig_lookup(name, &signo);
    if (r != 0) return r;
    if (signo <= 0 || signo >= OXL_NSIG) return -(int64_t)EINVAL;
#ifdef __GNUC__
    /* atomic test-and-clear — a delivery landing between a plain
     * test and store would be cleared without ever being reported */
    if (__sync_lock_test_and_set(&oxl_sig_flags[signo], 0)) return 1;
    return 0;
#else
    if (oxl_sig_flags[signo]) {
        oxl_sig_flags[signo] = 0;
        return 1;
    }
    return 0;
#endif
}

/* raise: deliver `name` to this process — armed signals land as a
 * flag take() observes, so a TUI can self-deliver (drive a SIGTSTP
 * suspend cycle) and tests can prove delivery without the process
 * actually stopping; unarmed signals take their default disposition.
 * Windows has no self-delivery path into the console-ctrl handler —
 * a CRT raise() would not reach it, so the whole verb is ENOTSUP. */
int64_t rt_signal_raise(OxlStr name) {
    int signo;
    int64_t r = oxl_sig_lookup(name, &signo);
    if (r != 0) return r;
#ifdef _WIN32
    (void)signo;
    return -(int64_t)ENOTSUP;
#else
    return raise(signo) != 0 ? -(int64_t)errno : 0;
#endif
}

/* --- job-control suspend/resume ---
 * The ctrl+z cycle for a fullscreen TUI: suspend hands the tty back
 * to the launching shell's process group and stops this process with
 * SIGTSTP (the shell reports the job stopped; `fg` re-foregrounds our
 * group and delivers SIGCONT). resume re-claims the tty for our own
 * group — a job-control shell did it in `fg` already; a bare
 * kill -CONT continuation (no shell assist) needs the assert. Neither
 * concept exists on Windows: -ENOTSUP there. fd needn't be a tty —
 * a pipe-fed process can still stop and continue. */
#ifndef _WIN32
static int64_t tcsetpgrp_guarded(int fd, pid_t pg) {
    /* SIGTTOU's default stops a background caller mid-swap — block it
     * for the call or resume() under kill -CONT (no `fg`) can never
     * land its tcsetpgrp */
    sigset_t mask, prev;
    sigemptyset(&mask);
    sigaddset(&mask, SIGTTOU);
    sigprocmask(SIG_BLOCK, &mask, &prev);
    int r = tcsetpgrp(fd, pg);
    int e = errno;
    sigprocmask(SIG_SETMASK, &prev, NULL);
    return r != 0 ? -(int64_t)e : 0;
}
#endif

int64_t rt_term_suspend(int64_t fd) {
#ifdef _WIN32
    (void)fd;
    return -(int64_t)ENOTSUP;
#else
    if (isatty((int)fd)) {
        /* the hand-back target is the launching shell's group — the
         * parent's group covers `sh -c` wrappers; a same-group parent
         * (non-job-control launch) skips the hand-off entirely */
        pid_t shell = getpgid(getppid());
        if (shell > 0 && shell != getpgrp()) {
            int64_t r = tcsetpgrp_guarded((int)fd, shell);
            if (r != 0) return r;
        }
    }
    /* SIG_DFL so the stop actually lands even when the caller armed
     * SIGTSTP for observation — the flag handler would swallow the
     * raise. A caller that armed must re-arm after resume. */
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = SIG_DFL;
    sigemptyset(&sa.sa_mask);
    /* unchecked, a failed sigaction leaves an armed flag handler that
     * swallows the raise — suspend() would return success with the
     * tty handed off and the process still running */
    if (sigaction(SIGTSTP, &sa, NULL) != 0) return -(int64_t)errno;
    oxl_sig_flags[SIGTSTP] = 0;
    /* a masked SIGTSTP turns the raise into a pending signal — the
     * process keeps running (tty already handed off) and stops later
     * in a confusing state. Unblock so the stop lands now. */
    sigset_t un;
    sigemptyset(&un);
    sigaddset(&un, SIGTSTP);
    if (sigprocmask(SIG_UNBLOCK, &un, NULL) != 0) return -(int64_t)errno;
    kill(getpid(), SIGTSTP);
    return 0;
#endif
}

int64_t rt_term_resume(int64_t fd) {
#ifdef _WIN32
    (void)fd;
    return -(int64_t)ENOTSUP;
#else
    if (!isatty((int)fd)) return 0;
    return tcsetpgrp_guarded((int)fd, getpgrp());
#endif
}

int64_t rt_remove(OxlStr path) {
    if (path.n > 0 && memchr(path.p, 0, (size_t)path.n)) return -EINVAL;
    const char *cp = rt_cstr(path);
#ifdef _WIN32
    int r = _unlink(cp);
#else
    int r = unlink(cp);
#endif
    return r < 0 ? -(int64_t)errno : 0;
}


/* --- []byte <-> str conversions (`as` casts) ---
 * rt_bytes_str copies into the scope arena — a []byte must never
 * alias string data (strings are immutable views). rt_str_bytes is the
 * zero-copy view in the other direction; the str dies with the slice's
 * backing, same lifetime rule as every borrowed view. */
RtSlice rt_bytes_str(OxlStr s) {
    RtSlice b;
    b.ptr = rt_alloc(s.n > 0 ? s.n : 1);
    memcpy(b.ptr, s.p, (size_t)s.n);
    b.len = s.n;
    b.cap = s.n;
    b.heap = 0;
    b.base = 0;
    return b;
}

OxlStr rt_str_bytes(RtSlice b) {
    return (OxlStr){ (char *)b.ptr, b.len };
}

/* --- message-carrying err: interned code -> message registry ---
 * err stays int64 (no ABI retarget — o_ret/scope fields unchanged);
 * the payload lives out-of-band. rt_err_new interns BY MESSAGE so a
 * sentinel is stable across calls: errors.new("EOF") issued anywhere
 * returns the same code, and `e == io.eof()` is a plain int compare.
 * Codes start high enough to never alias runtime trap codes.
 *
 * Lookup: interning walks an FNV-1a bucket chain (tab entries carry
 * their bucket link), and msg() indexes the table directly since a
 * code IS the insertion index — O(1) both directions, so io.eof() in
 * a copy loop stays cheap even with many distinct messages. Entries
 * are append-only by design: codes must stay stable and messages
 * immortal for sentinels, so there's nothing safe to reclaim.
 * Growth is still bounded: the registry holds at most RT_ERR_MAX-1
 * distinct messages plus one reserved sentinel slot. A program that
 * interns a unique message per operation (say, a path per request)
 * would otherwise leak a slot per failure forever — past the cap the
 * sentinel "error registry full" answers every new message, keeping
 * memory and the post-cap fast path O(1). */
#define RT_ERR_BASE (1 << 20)
#define RT_ERR_BUCKETS 512
#define RT_ERR_MAX 65536

typedef struct {
    int64_t next;
    int64_t mlen;
    int64_t cause;
    char *msg;
    int64_t td;    /* descriptor index of the boxed payload, -1 elsewhere */
    int64_t pdata; /* box payload — always a pointer; 0 for non-boxes
                    * and after rt_err_as consumes it */
} RtErrEnt;
static RtErrEnt *rt_err_tab;
static int64_t rt_err_n, rt_err_cap;
static int64_t rt_err_ovf = -1;
static int64_t rt_err_bkt[RT_ERR_BUCKETS]; /* index+1 into tab, 0 = empty */
static oxl_mutex_t rt_err_mu = OXL_MUTEX_INIT;

static uint64_t rt_err_hash(OxlStr s) {
    uint64_t h = 1469598103934665603ULL;
    for (int64_t i = 0; i < s.n; i++) {
        h ^= (unsigned char)s.p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

/* append without dedupe — mutex held, never hits the cap path */
static int64_t err_put_locked(OxlStr msg) {
    if (rt_err_n == rt_err_cap) {
        rt_err_cap = rt_err_cap ? rt_err_cap * 2 : 64;
        if (rt_err_cap > RT_ERR_MAX) rt_err_cap = RT_ERR_MAX;
        rt_err_tab = realloc(rt_err_tab,
                             (size_t)rt_err_cap * sizeof(RtErrEnt));
        if (!rt_err_tab) { oxl_mu_unlock(&rt_err_mu); abort(); }
    }
    char *m = malloc((size_t)msg.n + 1);
    if (!m) { oxl_mu_unlock(&rt_err_mu); abort(); }
    memcpy(m, msg.p, (size_t)msg.n);
    m[msg.n] = 0;
    int64_t b = (int64_t)(rt_err_hash(msg) % RT_ERR_BUCKETS);
    rt_err_tab[rt_err_n].next = rt_err_bkt[b];
    rt_err_tab[rt_err_n].mlen = msg.n;
    rt_err_tab[rt_err_n].cause = 0;
    rt_err_tab[rt_err_n].msg = m;
    rt_err_tab[rt_err_n].td = -1;
    rt_err_tab[rt_err_n].pdata = 0;
    rt_err_bkt[b] = rt_err_n + 1;
    return RT_ERR_BASE + rt_err_n++;
}

/* control-flow sentinels must intern before any user message: if the
 * registry filled first, errors.new("EOF") would collapse to the
 * overflow code and every later unique error would compare equal to
 * io.eof() — io.copy would then report truncated data as success.
 * Seeded once on the first call, so their codes are guaranteed
 * distinct regardless of registry pressure. The texts are std/io's
 * stable API strings. */
static const char *rt_err_seeds[] = {
    "EOF", "io: no progress", "io: short write"
};

int64_t rt_err_new(OxlStr msg) {
    uint64_t h = rt_err_hash(msg);
    int64_t b = (int64_t)(h % RT_ERR_BUCKETS);
    oxl_mu_lock(&rt_err_mu);
    if (!rt_err_tab) {
        for (size_t i = 0; i < sizeof(rt_err_seeds) / sizeof(*rt_err_seeds); i++)
            err_put_locked((OxlStr){ (char *)rt_err_seeds[i],
                                     (int64_t)strlen(rt_err_seeds[i]) });
    }
    for (int64_t i = rt_err_bkt[b]; i; i = rt_err_tab[i - 1].next) {
        RtErrEnt *e = &rt_err_tab[i - 1];
        if (e->mlen == msg.n && memcmp(e->msg, msg.p, (size_t)msg.n) == 0) {
            int64_t c = RT_ERR_BASE + (i - 1);
            oxl_mu_unlock(&rt_err_mu);
            return c;
        }
    }
    if (rt_err_ovf >= 0) {
        int64_t c = rt_err_ovf;
        oxl_mu_unlock(&rt_err_mu);
        return c;
    }
    if (rt_err_n == RT_ERR_MAX - 1) {
        /* cap reached — the final slot becomes the shared sentinel */
        static const char om[] = "error registry full";
        rt_err_ovf = err_put_locked((OxlStr){ (char *)om, sizeof(om) - 1 });
        oxl_mu_unlock(&rt_err_mu);
        return rt_err_ovf;
    }
    int64_t code = err_put_locked(msg);
    oxl_mu_unlock(&rt_err_mu);
    return code;
}

/* rt_err_wrap appends WITHOUT dedupe: a wrapped error is a distinct
 * value even when its text repeats, so the cause slot survives —
 * interning by message would collapse two wraps around different
 * causes into one code and silently drop the later chain. Cap
 * behaviour matches rt_err_new: past it, the shared sentinel answers. */
int64_t rt_err_wrap(OxlStr msg, int64_t cause) {
    oxl_mu_lock(&rt_err_mu);
    if (!rt_err_tab) {
        for (size_t i = 0; i < sizeof(rt_err_seeds) / sizeof(*rt_err_seeds); i++)
            err_put_locked((OxlStr){ (char *)rt_err_seeds[i],
                                     (int64_t)strlen(rt_err_seeds[i]) });
    }
    if (rt_err_ovf >= 0) { oxl_mu_unlock(&rt_err_mu); return rt_err_ovf; }
    if (rt_err_n == RT_ERR_MAX - 1) {
        static const char om[] = "error registry full";
        rt_err_ovf = err_put_locked((OxlStr){ (char *)om, sizeof(om) - 1 });
        oxl_mu_unlock(&rt_err_mu);
        return rt_err_ovf;
    }
    if (rt_err_n == rt_err_cap) {
        rt_err_cap = rt_err_cap ? rt_err_cap * 2 : 64;
        if (rt_err_cap > RT_ERR_MAX) rt_err_cap = RT_ERR_MAX;
        rt_err_tab = realloc(rt_err_tab,
                             (size_t)rt_err_cap * sizeof(RtErrEnt));
        if (!rt_err_tab) { oxl_mu_unlock(&rt_err_mu); abort(); }
    }
    char *m = malloc((size_t)msg.n + 1);
    if (!m) { oxl_mu_unlock(&rt_err_mu); abort(); }
    memcpy(m, msg.p, (size_t)msg.n);
    m[msg.n] = 0;
    rt_err_tab[rt_err_n].next = 0; /* not hashed — never deduped */
    rt_err_tab[rt_err_n].mlen = msg.n;
    rt_err_tab[rt_err_n].cause = cause;
    rt_err_tab[rt_err_n].msg = m;
    rt_err_tab[rt_err_n].td = -1;
    rt_err_tab[rt_err_n].pdata = 0;
    int64_t code = RT_ERR_BASE + rt_err_n++;
    oxl_mu_unlock(&rt_err_mu);
    return code;
}

static const RtTypeDesc *desc_at(int64_t td); /* defined with the desc lane below */

/* rt_err_box mints a typed-payload err — like rt_err_wrap it appends
 * WITHOUT dedupe: each box is a distinct value even when the payload
 * repeats. td is the payload type's descriptor index (folded by
 * codegen at the box site); msg carries its name so errors.msg and
 * the unwrap chain stay readable; next/cause stay sentinel-pinned.
 * pdata is always a pointer the registry adopts: codegen heap-copies
 * by-value payloads into an own-lane sizeof(T) block before the call
 * and moves `own T` handles in raw — nothing here is freed, and
 * rt_err_as clears the slots it consumes. A str payload's copied
 * OxlStr header still names the boxer's scope-arena backing, which
 * dies with that scope — upgrade it to an own copy now or the box
 * dangles. */
int64_t rt_err_box(int64_t td, int64_t pdata) {
    const RtTypeDesc *d = desc_at(td);
    OxlStr nm = { (char *)"", 0 };
    if (d && d->name) {
        nm = (OxlStr){ (char *)d->name, (int64_t)strlen(d->name) };
    }
    if (d && d->kind == 3 /* STR */ && pdata) {
        OxlStr *s = (OxlStr *)(uintptr_t)pdata;
        *s = rt_str_own(*s);
    }
    oxl_mu_lock(&rt_err_mu);
    if (!rt_err_tab) {
        for (size_t i = 0; i < sizeof(rt_err_seeds) / sizeof(*rt_err_seeds); i++)
            err_put_locked((OxlStr){ (char *)rt_err_seeds[i],
                                     (int64_t)strlen(rt_err_seeds[i]) });
    }
    if (rt_err_ovf >= 0) { oxl_mu_unlock(&rt_err_mu); return rt_err_ovf; }
    if (rt_err_n == RT_ERR_MAX - 1) {
        static const char om[] = "error registry full";
        rt_err_ovf = err_put_locked((OxlStr){ (char *)om, sizeof(om) - 1 });
        oxl_mu_unlock(&rt_err_mu);
        return rt_err_ovf;
    }
    if (rt_err_n == rt_err_cap) {
        rt_err_cap = rt_err_cap ? rt_err_cap * 2 : 64;
        if (rt_err_cap > RT_ERR_MAX) rt_err_cap = RT_ERR_MAX;
        rt_err_tab = realloc(rt_err_tab,
                             (size_t)rt_err_cap * sizeof(RtErrEnt));
        if (!rt_err_tab) { oxl_mu_unlock(&rt_err_mu); abort(); }
    }
    char *m = malloc((size_t)nm.n + 1);
    if (!m) { oxl_mu_unlock(&rt_err_mu); abort(); }
    memcpy(m, nm.p, (size_t)nm.n);
    m[nm.n] = 0;
    rt_err_tab[rt_err_n].next = 0; /* not hashed — never deduped */
    rt_err_tab[rt_err_n].mlen = nm.n;
    rt_err_tab[rt_err_n].cause = 0;
    rt_err_tab[rt_err_n].msg = m;
    rt_err_tab[rt_err_n].td = td;
    rt_err_tab[rt_err_n].pdata = pdata;
    int64_t code = RT_ERR_BASE + rt_err_n++;
    oxl_mu_unlock(&rt_err_mu);
    return code;
}

/* rt_err_as walks the cause chain like Go's errors.As: the first box
 * whose stored td matches EXACTLY wins (no implementability walk —
 * an iface-typed target matches only a box storing that same iface
 * descriptor). On a match the payload copies out of pdata into the
 * caller's writable slot — mv=1 writes the handle itself for
 * `own`-bound outs — and the slot clears, so a given box answers
 * exactly once; a consumed box contributes no match and the walk
 * continues past it. Non-box entries (pdata == 0) are skipped; codes
 * below RT_ERR_BASE and nil end the walk. */
int64_t rt_err_as(int64_t code, int64_t td, int64_t addr, int64_t mv) {
    for (;;) {
        if (code == 0) return 0;
        int64_t i = code - RT_ERR_BASE;
        if (i < 0) return 0;
        oxl_mu_lock(&rt_err_mu);
        if (i >= rt_err_n) { oxl_mu_unlock(&rt_err_mu); return 0; }
        RtErrEnt *e = &rt_err_tab[i];
        int64_t cause = e->cause;
        if (e->pdata && e->td == td) {
            const RtTypeDesc *d = desc_at(td);
            if (mv) {
                *(void **)(uintptr_t)addr = (void *)(uintptr_t)e->pdata;
            } else if (d && d->size > 0) {
                memcpy((void *)(uintptr_t)addr, (void *)(uintptr_t)e->pdata,
                       (size_t)d->size);
            }
            e->pdata = 0;
            e->td = -1;
            oxl_mu_unlock(&rt_err_mu);
            return 1;
        }
        oxl_mu_unlock(&rt_err_mu);
        code = cause;
    }
}

int64_t rt_err_cause(int64_t code) {
    int64_t i = code - RT_ERR_BASE;
    if (i < 0) return 0;
    oxl_mu_lock(&rt_err_mu);
    int64_t r = i < rt_err_n ? rt_err_tab[i].cause : 0;
    oxl_mu_unlock(&rt_err_mu);
    return r;
}

OxlStr rt_err_msg(int64_t code) {
    int64_t i = code - RT_ERR_BASE;
    if (i < 0) return rt_str("");
    oxl_mu_lock(&rt_err_mu);
    OxlStr r = i < rt_err_n
        ? (OxlStr){ rt_err_tab[i].msg, rt_err_tab[i].mlen }
        : rt_str("");
    oxl_mu_unlock(&rt_err_mu);
    return r;
}

static int name_cmp(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

/* sorted dir entries as a []str — element boundaries are the API, so
 * names can't smuggle separators (a POSIX name may legally contain
 * '\n'); callers never re-split. Empty slice on any failure, matching
 * the old "" contract. Entries are process-lifetime. */
RtSlice rt_lsdir(OxlStr path) {
    char *cp = rt_alloc(path.n + 1);
    memcpy(cp, path.p, (size_t)path.n);
    cp[path.n] = 0;
    size_t cap = 16, n = 0;
    char **names = xmalloc(cap * sizeof *names);
#ifdef _WIN32
    char *pat = xmalloc((size_t)path.n + 3);
    memcpy(pat, cp, (size_t)path.n);
    pat[path.n] = '\\';
    pat[path.n + 1] = '*';
    pat[path.n + 2] = 0;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    free(pat);
    if (h == INVALID_HANDLE_VALUE) {
        free(names);
        return (RtSlice){ NULL, 0, 0, 1, NULL };
    }
    do {
        const char *nm = fd.cFileName;
        if (!strcmp(nm, ".") || !strcmp(nm, "..")) continue;
        if (n == cap) { cap *= 2; names = realloc(names, cap * sizeof *names); }
        size_t m = strlen(nm);
        names[n] = xmalloc(m + 1);
        memcpy(names[n], nm, m + 1);
        n++;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(cp);
    if (!d) {
        free(names);
        return (RtSlice){ NULL, 0, 0, 1, NULL };
    }
    struct dirent *e;
    while ((e = readdir(d))) {
        const char *nm = e->d_name;
        if (!strcmp(nm, ".") || !strcmp(nm, "..")) continue;
        if (n == cap) { cap *= 2; names = realloc(names, cap * sizeof *names); }
        size_t m = strlen(nm);
        names[n] = xmalloc(m + 1);
        memcpy(names[n], nm, m + 1);
        n++;
    }
    closedir(d);
#endif
    qsort(names, n, sizeof *names, name_cmp);
    if (n == 0) {
        free(names);
        return (RtSlice){ NULL, 0, 0, 1, NULL };
    }
    OxlStr *elems = rt_alloc_own(n * sizeof *elems);
    for (size_t i = 0; i < n; i++) {
        elems[i].p = names[i];
        elems[i].n = (int64_t)strlen(names[i]);
    }
    free(names);
    return (RtSlice){ elems, (int64_t)n, (int64_t)n, 1, elems };
}

#ifdef OXL_NET
/* portable socket setup — SOL_SOCKET/SO_REUSEADDR constants and the
 * sockaddr_in layout differ across Linux/macOS/BSD (sin_len exists only
 * on BSD-derived systems), so they can't be spelled in oxl source */
int64_t rt_set_reuseaddr(int64_t fd) {
    int one = 1;
#ifdef _WIN32
    /* SO_REUSEADDR means something different — and dangerous — on
     * Windows: another process may bind the same port and steal the
     * traffic. The exclusive flag is the safe spelling there. */
    return setsockopt((oxl_sock_t)fd, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char *)&one, sizeof one);
#else
    return setsockopt((oxl_sock_t)fd, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof one);
#endif
}

int64_t rt_bind_any(int64_t fd, int64_t port) {
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    return bind((oxl_sock_t)fd, (struct sockaddr *)&a, sizeof a);
}

/* connect to a dotted-quad IPv4 (host-order u32) with a millisecond
 * timeout — nonblocking + poll-for-writable, because a raw blocking
 * connect has no timeout knob and a silently dropped SYN would hang
 * the caller forever. Blocking mode is restored before returning;
 * -errno convention, ETIMEDOUT when the deadline wins. */
int64_t rt_sock_connect_ipv4(int64_t fd, int64_t ip_h32, int64_t port, int64_t tmo_ms) {
    struct sockaddr_in a;
    int rc, err = 0;
    socklen_t el = sizeof err;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl((uint32_t)ip_h32);
#ifdef _WIN32
    {
        u_long nb = 1;
        WSAPOLLFD pfd;
        ioctlsocket((oxl_sock_t)fd, FIONBIO, &nb);
        rc = connect((oxl_sock_t)fd, (struct sockaddr *)&a, sizeof a);
        if (rc == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK) {
            pfd.fd = (SOCKET)fd;
            pfd.events = POLLOUT;
            pfd.revents = 0;
            rc = WSAPoll(&pfd, 1, (INT)tmo_ms);
            if (rc == 1) {
                getsockopt((SOCKET)fd, SOL_SOCKET, SO_ERROR, (char *)&err, &el);
                rc = err == 0 ? 0 : SOCKET_ERROR;
            } else if (rc == 0) {
                err = WSAETIMEDOUT;
                rc = SOCKET_ERROR;
            } else {
                err = WSAGetLastError();
                rc = SOCKET_ERROR;
            }
        } else if (rc == SOCKET_ERROR) {
            err = WSAGetLastError();
        }
        nb = 0;
        ioctlsocket((oxl_sock_t)fd, FIONBIO, &nb);
        return rc == 0 ? 0 : -(int64_t)(err ? err : WSAGetLastError());
    }
#else
    {
        int fl = fcntl((int)fd, F_GETFL, 0);
        struct pollfd pfd;
        fcntl((int)fd, F_SETFL, fl | O_NONBLOCK);
        rc = connect((int)fd, (struct sockaddr *)&a, sizeof a);
        if (rc < 0 && errno == EINPROGRESS) {
            pfd.fd = (int)fd;
            pfd.events = POLLOUT;
            pfd.revents = 0;
            rc = poll(&pfd, 1, (int)tmo_ms);
            if (rc == 1) {
                err = 0;
                getsockopt((int)fd, SOL_SOCKET, SO_ERROR, &err, &el);
                rc = err == 0 ? 0 : -1;
            } else if (rc == 0) {
                err = ETIMEDOUT;
                rc = -1;
            } else {
                err = errno;
                rc = -1;
            }
        } else if (rc < 0) {
            err = errno;
        }
        fcntl((int)fd, F_SETFL, fl);
        return rc == 0 ? 0 : -(int64_t)(err ? err : errno);
    }
#endif
}

/* getaddrinfo(AF_INET) -> packed h32 in the same order net.oxl's
 * parse_ipv4 produces (a<<24|b<<16|c<<8|d, then ntohl'd for the wire).
 * Blocking by contract: callers run this on a dedicated thread —
 * never inline on a scheduler worker, where a slow resolver would pin
 * the queue. Negative return is a platform error code for rt_errstr. */
static int64_t lookup_ipv4_raw(const char *h) {
#ifdef _WIN32
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    int rc = getaddrinfo(h, NULL, &hints, &res);
    if (rc != 0 || !res) {
        if (res) freeaddrinfo(res);
        int64_t e = rc != 0 ? rc : WSAHOST_NOT_FOUND;
        return -((int64_t)e | RT_GLE_TAG);
    }
    struct sockaddr_in *a = (struct sockaddr_in *)res->ai_addr;
    int64_t ip = ntohl(a->sin_addr.s_addr);
    freeaddrinfo(res);
    return ip;
#else
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    int rc = getaddrinfo(h, NULL, &hints, &res);
    if (rc != 0 || !res) {
        if (res) freeaddrinfo(res);
        /* getaddrinfo codes (EAI_*) are not errno — map the common
         * ones onto EINVAL/ENOENT-shaped returns the caller formats,
         * so a bad name reads "lookup failed" not a bogus errno text */
        return -(int64_t)ENOENT;
    }
    struct sockaddr_in *a = (struct sockaddr_in *)res->ai_addr;
    int64_t ip = (int64_t)ntohl(a->sin_addr.s_addr);
    freeaddrinfo(res);
    return ip;
#endif
}

int64_t rt_lookup_ipv4(OxlStr host) {
    char *h = malloc((size_t)host.n + 1);
    if (!h) abort();
    memcpy(h, host.p, (size_t)host.n);
    h[host.n] = 0;
    int64_t v = lookup_ipv4_raw(h);
    free(h);
    return v;
}

/* async resolver handle: getaddrinfo on a raw detached helper thread —
 * deliberately NOT an RtTask. A scope-tracked blocking task would hold
 * the caller's scope join open past the caller's deadline when the
 * resolver hangs; this helper answers to no scope, and the RtLookup is
 * refcounted across caller+helper so a timed-out caller can release
 * immediately while a late result still lands in valid memory. The
 * caller reads `cell` with sget: RT_LKP_PENDING means in flight. */
#define RT_LKP_PENDING ((int64_t)1 << 32)
typedef struct RtLookup {
    RtShared cell;      /* val: RT_LKP_PENDING -> ip (>=0) or -errno */
    volatile int refs;  /* caller + helper */
    char *host;
} RtLookup;

static void *lookup_helper(void *p) {
    RtLookup *l = p;
    int64_t v = lookup_ipv4_raw(l->host);
    rt_sset(&l->cell, v);
    if (__sync_sub_and_fetch(&l->refs, 1) == 0) {
        free(l->host);
        free(l);
    }
    return 0;
}

RtShared *rt_lookup_start(OxlStr host) {
    RtLookup *l = xcalloc(1, sizeof *l);
    l->cell.val = RT_LKP_PENDING;
    l->refs = 2;
    l->host = xmalloc((size_t)host.n + 1);
    memcpy(l->host, host.p, (size_t)host.n);
    l->host[host.n] = 0;
    oxl_thread_t th;
    if (oxl_thread_spawn(&th, NULL, lookup_helper, l) == 0) {
        oxl_thread_detach(th);
    } else {
        /* no thread left: fail fast — an inline getaddrinfo would pin
         * a scheduler worker past the caller's deadline. -EAGAIN is a
         * retryable error in the errno domain rt_errstr decodes. */
        l->cell.val = -(int64_t)EAGAIN;
        l->refs = 1;
    }
    return &l->cell;
}

void rt_lookup_release(RtShared *s) {
    RtLookup *l = (RtLookup *)s;
    if (__sync_sub_and_fetch(&l->refs, 1) == 0) {
        free(l->host);
        free(l);
    }
}

/* portable receive timeout — SO_RCVTIMEO's constant differs by OS */
int64_t rt_set_rcvtimo(int64_t fd, int64_t secs) {
#ifdef _WIN32
    DWORD tv = (DWORD)(secs * 1000); /* ms granularity on WinSock */
    return setsockopt((oxl_sock_t)fd, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv, sizeof tv);
#else
    struct timeval tv;
    tv.tv_sec = (time_t)secs;
    tv.tv_usec = 0;
    return setsockopt((int)fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
#endif
}

/* ms-granularity receive timeout — the seconds form can't express
 * the subsecond budget a deadline-driven caller needs */
int64_t rt_set_rcvtimo_ms(int64_t fd, int64_t ms) {
#ifdef _WIN32
    DWORD tv = (DWORD)ms;
    return setsockopt((oxl_sock_t)fd, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv, sizeof tv);
#else
    struct timeval tv;
    tv.tv_sec = (time_t)(ms / 1000);
    tv.tv_usec = (suseconds_t)(ms % 1000) * 1000;
    return setsockopt((int)fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
#endif
}

/* portable send timeout — pairs with rcvtimo: a client that stops
 * reading must not pin a connection slot inside write() */
int64_t rt_set_sndtimo(int64_t fd, int64_t secs) {
#ifdef _WIN32
    DWORD tv = (DWORD)(secs * 1000);
    return setsockopt((oxl_sock_t)fd, SOL_SOCKET, SO_SNDTIMEO, (const char *)&tv, sizeof tv);
#else
    struct timeval tv;
    tv.tv_sec = (time_t)secs;
    tv.tv_usec = 0;
    return setsockopt((int)fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
#endif
}
#endif /* OXL_NET */

/* file readability probe — readfile()'s "" result can't tell an
 * empty file from an unreadable one; callers that care probe first.
 * fopen("rb") is the portable open(O_RDONLY) — no read needed */
int64_t rt_file_readable(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fclose(f);
    return 1;
}

/* strlen via the runtime — a raw `extern fn strlen` prototype collides
 * with <string.h> whenever a platform header pulls it into scope
 * (WinSock does on Windows): the .oxl decl says int64_t, the real one
 * says size_t, and C allows no disagreement */
int64_t rt_strlen(const char *s) { return (int64_t)strlen(s); }

#ifdef OXL_NET
/* socket setup + fd I/O — socket/listen/accept can't be extern'd
 * directly: on Win32 they're real ws2_32 decls whose signatures clash
 * with the .oxl-emitted prototypes, and on POSIX they're only safe
 * while <sys/socket.h> stays out of scope. The runtime owns every
 * socket-name binding (same reason rt_sigpipe_ignore exists). */
/* macOS/BSD lack MSG_NOSIGNAL — SO_NOSIGPIPE on the socket is the
 * per-peer equivalent; a no-op where the option doesn't exist */
static void rt_nosigpipe(int64_t fd) {
#ifdef SO_NOSIGPIPE
    int one = 1;
    setsockopt((oxl_sock_t)fd, SOL_SOCKET, SO_NOSIGPIPE, (const char *)&one, sizeof one);
#else
    (void)fd;
#endif
}

int64_t rt_sock_open(int64_t domain, int64_t ty, int64_t proto) {
    int64_t fd = (int64_t)socket((int)domain, (int)ty, (int)proto);
    if (fd >= 0) rt_nosigpipe(fd);
    return fd;
}

int64_t rt_sock_listen(int64_t fd, int64_t backlog) {
    return listen((oxl_sock_t)fd, (int)backlog);
}

/* NULL addr/len: the caller never reads the peer address */
int64_t rt_sock_accept(int64_t fd) {
    int64_t c = (int64_t)accept((oxl_sock_t)fd, NULL, NULL);
    if (c >= 0) rt_nosigpipe(c);
    return c;
}

/* POSIX read/write/close have no socket counterpart on Win32
 * (recv/send/closesocket live in ws2_32), so .oxl code names these
 * instead of libc directly. RtSlice + -errno: the S2 fd contract. */
int64_t rt_sock_read(int64_t fd, RtSlice b) {
#ifdef _WIN32
    int n = recv((SOCKET)fd, (char *)b.ptr, (int)b.len, 0);
    return n < 0 ? -(int64_t)WSAGetLastError() : (int64_t)n;
#else
    ssize_t n = read((int)fd, b.ptr, (size_t)b.len);
    return n < 0 ? -(int64_t)errno : (int64_t)n;
#endif
}

int64_t rt_sock_write(int64_t fd, RtSlice b) {
#ifdef _WIN32
    int n = send((SOCKET)fd, (const char *)b.ptr, (int)b.len, 0);
    return n < 0 ? -(int64_t)WSAGetLastError() : (int64_t)n;
#else
    /* send() not write(): MSG_NOSIGNAL suppresses SIGPIPE on a reset
     * peer so the caller gets -EPIPE instead of a killed process;
     * SO_NOSIGPIPE (rt_nosigpipe) covers platforms without the flag */
#ifdef MSG_NOSIGNAL
    ssize_t n = send((int)fd, b.ptr, (size_t)b.len, MSG_NOSIGNAL);
#else
    ssize_t n = send((int)fd, b.ptr, (size_t)b.len, 0);
#endif
    return n < 0 ? -(int64_t)errno : (int64_t)n;
#endif
}

/* bound port back out of a socket — ephemeral binds (port 0) need
 * getsockname to learn what the kernel picked */
int64_t rt_sock_port(int64_t fd) {
    struct sockaddr_in a;
    socklen_t al = sizeof a;
    if (getsockname((oxl_sock_t)fd, (struct sockaddr *)&a, &al) != 0) return -1;
    return (int64_t)ntohs(a.sin_port);
}

int64_t rt_sock_close(int64_t fd) {
#ifdef _WIN32
    return closesocket((SOCKET)fd);
#else
    return close((int)fd);
#endif
}

/* ---- unix-domain stream sockets (#236) ----
 * sockaddr_un must live behind the runtime veneer: generated code sees
 * no socket headers, and on Windows the type only exists via the
 * afunix.h dance above. sun_path length is platform-variable (108
 * Linux/Win, 104 BSD/mac) — sizeof the field keeps the bound right
 * everywhere; ENAMETOOLONG when it doesn't fit. */
static int64_t rt_unix_addr(struct sockaddr_un *a, OxlStr path) {
    memset(a, 0, sizeof *a);
    a->sun_family = AF_UNIX;
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || \
    defined(__NetBSD__) || defined(__DragonFly__)
    /* BSD sockaddr_un carries sun_len and the kernel derives the
     * usable path bound from it — leave it 0 and bind/connect
     * misbehave on macOS (the CI leg that exercises this) */
    a->sun_len = (unsigned char)sizeof *a;
#endif
    /* NUL bytes would silently truncate the path (or mint an
     * abstract-socket address on Linux) — reject like rt_remove */
    if (path.n <= 0) return -(int64_t)EINVAL;
    if (memchr(path.p, 0, (size_t)path.n)) return -(int64_t)EINVAL;
    if ((size_t)path.n >= sizeof a->sun_path) return -(int64_t)ENAMETOOLONG;
    memcpy(a->sun_path, path.p, (size_t)path.n);
    return 0;
}

int64_t rt_sock_unix_connect(int64_t fd, OxlStr path, int64_t tmo_ms);

static int64_t rt_unix_try_bind(int64_t fd, struct sockaddr_un *a) {
    if (bind((oxl_sock_t)fd, (struct sockaddr *)a, sizeof *a) != 0) {
#ifdef _WIN32
        return -(int64_t)WSAGetLastError();
#else
        return -(int64_t)errno;
#endif
    }
    return 0;
}

/* is the node at path a socket (not a regular file)? POSIX lstats for
 * S_ISSOCK; Windows AF_UNIX nodes are reparse points. */
static int rt_unix_node_is_socket(OxlStr path) {
    char *p = xmalloc((size_t)path.n + 1);
    memcpy(p, path.p, (size_t)path.n);
    p[path.n] = 0;
#ifdef _WIN32
    DWORD attr = GetFileAttributesA(p);
    int r = attr != INVALID_FILE_ATTRIBUTES
         && (attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
    struct stat st;
    int r = lstat(p, &st) == 0 && S_ISSOCK(st.st_mode);
#endif
    free(p);
    return r;
}

/* bind, recovering a STALE socket node only: EADDRINUSE means either
 * a live listener (refuse — never steal its name) or a crash-leftover
 * socket file (probe: a connect that is refused means nobody listens).
 * A regular file at the path is never deleted. */
int64_t rt_sock_unix_bind(int64_t fd, OxlStr path) {
    struct sockaddr_un a;
    int64_t rc = rt_unix_addr(&a, path);
    if (rc != 0) return rc;
    rc = rt_unix_try_bind(fd, &a);
    if (rc == 0) return 0;
#ifdef _WIN32
    if (rc != -(int64_t)WSAEADDRINUSE) return rc;
#else
    if (rc != -(int64_t)EADDRINUSE) return rc;
#endif
    if (!rt_unix_node_is_socket(path)) return rc;
    /* probe: connect to the node — a live listener accepts (or at
     * least completes the handshake). Only a repeated ECONNREFUSED
     * marks the node stale: ETIMEDOUT/EAGAIN (wedged peer, saturated
     * probe window) must not cost a live listener its name. Residual
     * race — a listener with a full backlog can also refuse — is
     * documented on listen_unix. */
    {
        int refused = 1;
        for (int i = 0; i < 2; i++) {
            int pfd = socket(AF_UNIX, SOCK_STREAM, 0);
            if (pfd < 0) { refused = 0; break; }
            int64_t prc = rt_sock_unix_connect(pfd, path, 250);
            rt_sock_close(pfd);
#ifdef _WIN32
            if (prc == 0) return rc;
            if (prc != -(int64_t)WSAECONNREFUSED) { refused = 0; break; }
#else
            if (prc == 0) return rc;
            if (prc != -(int64_t)ECONNREFUSED) { refused = 0; break; }
#endif
            if (i == 0) {
#ifdef _WIN32
                Sleep(100);
#else
                struct timespec ts = {0, 100000000};
                nanosleep(&ts, NULL);
#endif
            }
        }
        if (!refused) return rc;
    }
    /* stale socket node — safe to unlink and retry once */
    {
        char *p = xmalloc((size_t)path.n + 1);
        memcpy(p, path.p, (size_t)path.n);
        p[path.n] = 0;
#ifdef _WIN32
        DeleteFileA(p);
#else
        unlink(p);
#endif
        free(p);
    }
    return rt_unix_try_bind(fd, &a);
}

/* close-time node removal — deletes the path ONLY when it is a
 * socket. UnixListener.path is a public field; without the check a
 * mutated path could turn close() into arbitrary file deletion. */
int64_t rt_sock_unix_unlink(OxlStr path) {
    if (path.n <= 0 || (size_t)path.n >= 4096) return -(int64_t)EINVAL;
    if (memchr(path.p, 0, (size_t)path.n)) return -(int64_t)EINVAL;
    char *p = xmalloc((size_t)path.n + 1);
    memcpy(p, path.p, (size_t)path.n);
    p[path.n] = 0;
    if (!rt_unix_node_is_socket(path)) {
        free(p);
        return 0;
    }
#ifdef _WIN32
    int r = DeleteFileA(p) ? 0 : -(int64_t)GetLastError();
#else
    int r = unlink(p) == 0 ? 0 : -(int64_t)errno;
#endif
    free(p);
    return r;
}

/* connect to a unix socket path with a millisecond deadline — the
 * nonblock+poll-for-writable dance rt_sock_connect_ipv4 already pays
 * for: a unix peer whose listen queue is wedged would otherwise hang a
 * blocking connect forever. Blocking mode is restored before return;
 * -errno convention, ETIMEDOUT when the deadline wins. */
int64_t rt_sock_unix_connect(int64_t fd, OxlStr path, int64_t tmo_ms) {
    struct sockaddr_un a;
    int rc, err = 0;
    socklen_t el = sizeof err;
    int64_t ua = rt_unix_addr(&a, path);
    if (ua != 0) return ua;
#ifdef _WIN32
    {
        u_long nb = 1;
        WSAPOLLFD pfd;
        ioctlsocket((oxl_sock_t)fd, FIONBIO, &nb);
        rc = connect((oxl_sock_t)fd, (struct sockaddr *)&a, sizeof a);
        if (rc == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK) {
            pfd.fd = (SOCKET)fd;
            pfd.events = POLLOUT;
            pfd.revents = 0;
            rc = WSAPoll(&pfd, 1, (INT)tmo_ms);
            if (rc == 1) {
                getsockopt((SOCKET)fd, SOL_SOCKET, SO_ERROR, (char *)&err, &el);
                rc = err == 0 ? 0 : SOCKET_ERROR;
            } else if (rc == 0) {
                err = WSAETIMEDOUT;
                rc = SOCKET_ERROR;
            } else {
                err = WSAGetLastError();
                rc = SOCKET_ERROR;
            }
        } else if (rc == SOCKET_ERROR) {
            err = WSAGetLastError();
        }
        nb = 0;
        ioctlsocket((oxl_sock_t)fd, FIONBIO, &nb);
        return rc == 0 ? 0 : -(int64_t)(err ? err : WSAGetLastError());
    }
#else
    {
        int fl = fcntl((int)fd, F_GETFL, 0);
        struct pollfd pfd;
        fcntl((int)fd, F_SETFL, fl | O_NONBLOCK);
        rc = connect((int)fd, (struct sockaddr *)&a, sizeof a);
        /* EAGAIN is unix-speak for EINPROGRESS on some kernels (a full
         * listen backlog) — poll it the same way */
        if (rc < 0 && (errno == EINPROGRESS || errno == EAGAIN)) {
            pfd.fd = (int)fd;
            pfd.events = POLLOUT;
            pfd.revents = 0;
            rc = poll(&pfd, 1, (int)tmo_ms);
            if (rc == 1) {
                err = 0;
                getsockopt((int)fd, SOL_SOCKET, SO_ERROR, &err, &el);
                rc = err == 0 ? 0 : -1;
            } else if (rc == 0) {
                err = ETIMEDOUT;
                rc = -1;
            } else {
                err = errno;
                rc = -1;
            }
        } else if (rc < 0) {
            err = errno;
        }
        fcntl((int)fd, F_SETFL, fl);
        return rc == 0 ? 0 : -(int64_t)(err ? err : errno);
    }
#endif
}

/* ---- UDP datagrams (#219 prerequisite) ----
 * Addressed + connected operation over one fd. Addresses cross the
 * boundary as a caller-supplied 6+ byte scratch: [ip0..ip3][port hi lo]
 * big-endian, ip in the packed-h32 order net.oxl's parse_ipv4 produces
 * — keeps struct sockaddr_in inside rt.c. */
static void rt_put_addr4(RtSlice out, const struct sockaddr_in *a) {
    unsigned char *o = (unsigned char *)out.ptr;
    uint32_t ip;
    uint16_t port;
    if (!o || out.len < 6) return;
    ip = ntohl(a->sin_addr.s_addr);
    port = ntohs(a->sin_port);
    o[0] = (unsigned char)(ip >> 24);
    o[1] = (unsigned char)(ip >> 16);
    o[2] = (unsigned char)(ip >> 8);
    o[3] = (unsigned char)ip;
    o[4] = (unsigned char)(port >> 8);
    o[5] = (unsigned char)port;
}

static void rt_get_addr4(struct sockaddr_in *a, int64_t ip_h32, int64_t port) {
    memset(a, 0, sizeof *a);
    a->sin_family = AF_INET;
    a->sin_port = htons((uint16_t)port);
    a->sin_addr.s_addr = htonl((uint32_t)ip_h32);
}

/* sendto to a packed IPv4 h32 — fire-and-forget per the UDP contract:
 * ICMP unreachable answers land on a LATER recv on connected sockets,
 * never here. EINTR retried so signals never surface to oxl. */
int64_t rt_sock_sendto(int64_t fd, RtSlice b, int64_t ip_h32, int64_t port) {
    struct sockaddr_in a;
    rt_get_addr4(&a, ip_h32, port);
#ifdef _WIN32
    for (;;) {
        int n = sendto((SOCKET)fd, (const char *)b.ptr, (int)b.len, 0,
                       (struct sockaddr *)&a, sizeof a);
        if (n >= 0) return (int64_t)n;
        int we = WSAGetLastError();
        if (we != WSAEINTR) return -(int64_t)we;
    }
#else
    for (;;) {
        ssize_t n = sendto((int)fd, b.ptr, (size_t)b.len, 0,
                           (struct sockaddr *)&a, sizeof a);
        if (n >= 0) return (int64_t)n;
        if (errno != EINTR) return -(int64_t)errno;
    }
#endif
}

/* recvfrom + peer-address capture. Truncation is loud, never silent:
 * POSIX recvmsg reports MSG_TRUNC in msg_flags when the datagram
 * outgrew the buffer — the standard truncation signal on Linux, macOS
 * and the BSDs — and WinSock fails recvfrom with WSAEMSGSIZE (the
 * prefix still lands in the buffer, from is still written): both map
 * to the same -EMSGSIZE surface. A timed-out SO_RCVTIMEO wait reports
 * EAGAIN (POSIX) / WSAETIMEDOUT — rt_sock_err_class decodes both
 * spellings for the oxl layer. */
int64_t rt_sock_recvfrom(int64_t fd, RtSlice b, RtSlice addr_out) {
    struct sockaddr_in a;
#ifdef _WIN32
    for (;;) {
        int n;
        socklen_t al = sizeof a;
        memset(&a, 0, sizeof a);
        n = recvfrom((SOCKET)fd, (char *)b.ptr, (int)b.len, 0,
                     (struct sockaddr *)&a, &al);
        rt_put_addr4(addr_out, &a);
        if (n >= 0) return (int64_t)n;
        int we = WSAGetLastError();
        if (we != WSAEINTR) return -(int64_t)we;
    }
#else
    for (;;) {
        ssize_t n;
        struct iovec io;
        struct msghdr mh;
        memset(&a, 0, sizeof a);
        memset(&mh, 0, sizeof mh);
        io.iov_base = b.ptr;
        io.iov_len = (size_t)b.len;
        mh.msg_name = &a;
        mh.msg_namelen = sizeof a;
        mh.msg_iov = &io;
        mh.msg_iovlen = 1;
        /* MSG_TRUNC as an INPUT flag is Linux-only: there it makes the
         * return value the real datagram length, while msg_flags still
         * reports truncation. XNU/BSD kernels reject it (EINVAL) —
         * their msg_flags already reports truncation unrequested, so
         * pass 0 there. */
#ifdef __linux__
        n = recvmsg((int)fd, &mh, MSG_TRUNC);
#else
        n = recvmsg((int)fd, &mh, 0);
#endif
        if (n >= 0) {
            rt_put_addr4(addr_out, &a);
            if (mh.msg_flags & MSG_TRUNC) return -(int64_t)EMSGSIZE;
            return (int64_t)n;
        }
        if (errno != EINTR) return -(int64_t)errno;
    }
#endif
}

/* UDP connect — fixes the default peer + incoming filter; the call is
 * a pure sockaddr stash (no handshake), so no timeout knob is needed */
int64_t rt_sock_udp_connect(int64_t fd, int64_t ip_h32, int64_t port) {
    struct sockaddr_in a;
    rt_get_addr4(&a, ip_h32, port);
    if (connect((oxl_sock_t)fd, (struct sockaddr *)&a, sizeof a) != 0) {
#ifdef _WIN32
        return -(int64_t)WSAGetLastError();
#else
        return -(int64_t)errno;
#endif
    }
    return 0;
}

/* getsockname/getpeername into the 6-byte addr scratch — same wire as
 * recvfrom's capture, so one decoder serves all three */
int64_t rt_sock_name(int64_t fd, RtSlice addr_out) {
    struct sockaddr_in a;
    socklen_t al = sizeof a;
    memset(&a, 0, sizeof a);
    if (getsockname((oxl_sock_t)fd, (struct sockaddr *)&a, &al) != 0) {
#ifdef _WIN32
        return -(int64_t)WSAGetLastError();
#else
        return -(int64_t)errno;
#endif
    }
    rt_put_addr4(addr_out, &a);
    return 0;
}

int64_t rt_sock_peer(int64_t fd, RtSlice addr_out) {
    struct sockaddr_in a;
    socklen_t al = sizeof a;
    memset(&a, 0, sizeof a);
    if (getpeername((oxl_sock_t)fd, (struct sockaddr *)&a, &al) != 0) {
#ifdef _WIN32
        return -(int64_t)WSAGetLastError();
#else
        return -(int64_t)errno;
#endif
    }
    rt_put_addr4(addr_out, &a);
    return 0;
}

/* classify a positive error code off the -errno channel so oxl never
 * hardcodes platform errno spellings: 1 = receive-deadline expiry,
 * 2 = datagram larger than the buffer, 0 = anything else. */
int64_t rt_sock_err_class(int64_t code) {
#ifdef _WIN32
    if (code == WSAETIMEDOUT || code == WSAEWOULDBLOCK) return 1;
    if (code == WSAEMSGSIZE) return 2;
#else
    if (code == EAGAIN || code == EWOULDBLOCK || code == ETIMEDOUT) return 1;
    if (code == EMSGSIZE) return 2;
#endif
    return 0;
}

/* bounded readability wait — SO_RCVTIMEO can bound a read but not
 * leave it unconsumed, so poll(2)/select() answers "would a read
 * block" without touching the stream. 1 readable (or hangup/error —
 * the subsequent read surfaces it), 0 on timeout, -errno on failure */
int64_t rt_sock_poll(int64_t fd, int64_t tmo_ms) {
#ifdef _WIN32
    /* WSAPoll, not select(): FD_SETSIZE bounds the fd_set ENTRY COUNT,
     * not the numeric SOCKET value — a high-valued handle is legal.
     * Same primitive rt_sock_connect_ipv4 already uses. */
    if (fd < 0) return -(int64_t)WSAEINVAL;
    /* negative would wrap to a huge INT — clamp to "no wait" */
    if (tmo_ms < 0) tmo_ms = 0;
    if (tmo_ms > 2147483647) tmo_ms = 2147483647;
    WSAPOLLFD pfd;
    pfd.fd = (SOCKET)fd;
    pfd.events = POLLRDNORM;
    pfd.revents = 0;
    int n = WSAPoll(&pfd, 1, (INT)tmo_ms);
    if (n < 0) return -((int64_t)WSAGetLastError() | RT_GLE_TAG);
    /* revents error/hup bits still mean "a read would not block" —
     * the subsequent read surfaces the real condition */
    return (pfd.revents & (POLLRDNORM | POLLERR | POLLHUP | POLLNVAL)) ? 1 : 0;
#else
    /* negative fd matches the Windows lane's WSAEINVAL refusal —
     * poll(2) would silently skip the entry and look like a timeout;
     * beyond INT_MAX truncates p.fd the same way */
    if (fd < 0 || fd > 2147483647) return -(int64_t)EINVAL;
    struct pollfd p;
    p.fd = (int)fd;
    p.events = POLLIN;
    p.revents = 0;
    /* poll(2) takes an int ms — an i64 beyond INT_MAX would wrap
     * negative and wait forever; a negative input does the same, so
     * clamp both ends (Windows lane maps negative to "no wait") */
    int tmo = tmo_ms > 2147483647 ? 2147483647 : (int)tmo_ms;
    if (tmo < 0) tmo = 0;
    /* EINTR: a caught signal must not fail the wait — retry; the
     * re-armed timeout can over-wait by at most the signal latency */
    int rc;
    do {
        rc = poll(&p, 1, tmo);
    } while (rc < 0 && errno == EINTR);
    if (rc < 0) return -(int64_t)errno;
    if (p.revents & POLLNVAL) return -(int64_t)EBADF;
    return p.revents ? 1 : 0;
#endif
}
#endif /* OXL_NET */

/* process-wide runtime init — WinSock needs WSAStartup before the
 * first socket call (OXL_NET only); POSIX has no equivalent. The
 * _setmode block is unconditional — binary stdio isn't socket work */
void rt_init(void) {
#if defined(_WIN32) && defined(OXL_NET)
    WSADATA wd;
    if (WSAStartup(MAKEWORD(2, 2), &wd) != 0)
        fprintf(stderr, "oxl: WSAStartup failed\n");
#endif
#ifdef _WIN32
    /* the CRT opens the standard streams in text mode: \n expands to
     * \r\n on write, \r\n collapses on read and Ctrl-Z reads as EOF.
     * POSIX fds carry bytes verbatim — binary mode keeps oxl stdio
     * byte-identical across platforms and piped binary I/O intact */
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
    /* console stdin stays in text mode: in binary the CRT passes
     * Ctrl-Z through as data instead of signaling EOF, and an
     * interactive read-until-EOF would never end. Piped and
     * redirected input still gets byte-identical binary mode. */
    if (!_isatty(_fileno(stdin)))
        _setmode(_fileno(stdin), _O_BINARY);
#endif
}

/* ---------------- sqlite3 shims ----------------
 * Built only under -DOXL_SQLITE: the compiler defines it (and links
 * -lsqlite3) when the emitted program references rt_sqlite_*, so a
 * stock system without the sqlite dev headers can still build oxl
 * programs that never touch a database. */
#ifdef OXL_SQLITE

#include <sqlite3.h>

void *rt_sqlite_open(const char *path) {
    sqlite3 *db = NULL;
    if (sqlite3_open(path, &db) != SQLITE_OK) {
        /* sqlite3_open can allocate a handle even on failure — it owns
         * the error text, so report through it before closing */
        if (db) {
            fprintf(stderr, "sqlite open failed: %s\n", sqlite3_errmsg(db));
            sqlite3_close(db);
        }
        return NULL;
    }
    sqlite3_busy_timeout(db, 5000); /* serialize concurrent writers */
    sqlite3_exec(db, "PRAGMA journal_mode=WAL", NULL, NULL, NULL);
    return db;
}
int64_t rt_sqlite_exec(void *db, const char *sql) {
    return sqlite3_exec((sqlite3 *)db, sql, NULL, NULL, NULL);
}
/* prepared-statement insert for request-supplied values — body text is
 * bound, never concatenated into SQL */
int64_t rt_sqlite_exec_bind(void *db, const char *sql, OxlStr param) {
    sqlite3_stmt *st = NULL;
    for (int i = 0; i < 500; i++) {
        if (sqlite3_prepare_v2((sqlite3 *)db, sql, -1, &st, NULL) != SQLITE_OK)
            return -1;
        sqlite3_bind_text(st, 1, param.p, (int)param.n, SQLITE_TRANSIENT);
        int rc = sqlite3_step(st);
        sqlite3_finalize(st);
        if (rc != SQLITE_BUSY && rc != SQLITE_LOCKED)
            return rc == SQLITE_DONE ? 0 : rc;
        sleep_us(10000);
    }
    return SQLITE_BUSY;
}
OxlStr rt_sqlite_query(void *db, const char *sql) {
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2((sqlite3 *)db, sql, -1, &st, NULL) != SQLITE_OK)
        return rt_str("");
    /* rt_strcat re-copies the prefix per field — quadratic on wide or
     * long result sets. Accumulate in a doubling scratch, then pay one
     * copy into scope memory for the result. */
    size_t cap = 4096, n = 0;
    char *buf = xmalloc(cap);
    while (sqlite3_step(st) == SQLITE_ROW) {
        int cols = sqlite3_column_count(st);
        for (int c = 0; c < cols; c++) {
            const unsigned char *t = sqlite3_column_text(st, c);
            size_t tl = t ? strlen((const char *)t) : 0;
            if (n + tl + 2 > cap) { /* field + separator + slack */
                while (n + tl + 2 > cap) cap *= 2;
                buf = xrealloc(buf, cap);
            }
            if (tl) { memcpy(buf + n, t, tl); n += tl; }
            if (c + 1 < cols) buf[n++] = '|';
        }
        buf[n++] = '\n';
    }
    sqlite3_finalize(st);
    char *p = rt_alloc((int64_t)n + 1);
    memcpy(p, buf, n);
    p[n] = 0;
    free(buf);
    return (OxlStr){ p, (int64_t)n };
}
void rt_sqlite_close(void *db) { sqlite3_close_v2((sqlite3 *)db); }

/* cursor lane for database/sql's descriptor-driven scan — a prepared
 * stmt is the rows object: step/cols/col_* read the live row, reset
 * rewinds for a second pass, finalize releases. */
void *rt_sqlite_prepare(void *db, const char *sql) {
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2((sqlite3 *)db, sql, -1, &st, NULL) != SQLITE_OK)
        return NULL;
    return st;
}
int64_t rt_sqlite_step(void *st) {
    int rc = sqlite3_step((sqlite3_stmt *)st);
    if (rc == SQLITE_ROW) return 1;
    if (rc == SQLITE_DONE) return 0;
    return -rc; /* sqlite rcs are positive — negate so <0 reports error */
}
int64_t rt_sqlite_reset(void *st) { return sqlite3_reset((sqlite3_stmt *)st); }
int64_t rt_sqlite_readonly(void *st) { return sqlite3_stmt_readonly((sqlite3_stmt *)st); }
int64_t rt_sqlite_cols(void *st) { return sqlite3_column_count((sqlite3_stmt *)st); }
int64_t rt_sqlite_col_type(void *st, int64_t i) {
    return sqlite3_column_type((sqlite3_stmt *)st, (int)i);
}
int64_t rt_sqlite_col_int(void *st, int64_t i) {
    return sqlite3_column_int64((sqlite3_stmt *)st, (int)i);
}
double rt_sqlite_col_f64(void *st, int64_t i) {
    return sqlite3_column_double((sqlite3_stmt *)st, (int)i);
}
OxlStr rt_sqlite_col_text(void *st, int64_t i) {
    /* sqlite3_column_text's buffer dies on the next step — scope-copy
     * like rt_sqlite_query's row accumulation does */
    const unsigned char *t = sqlite3_column_text((sqlite3_stmt *)st, (int)i);
    size_t n;
    char *p;
    if (!t) return rt_str("");
    n = strlen((const char *)t);
    p = rt_alloc((int64_t)n + 1);
    memcpy(p, t, n);
    p[n] = 0;
    return (OxlStr){ p, (int64_t)n };
}
OxlStr rt_sqlite_col_name(void *st, int64_t i) {
    /* sqlite3_column_name's buffer is stmt-owned — scope-copy so the
     * name outlives the cursor */
    const char *t = sqlite3_column_name((sqlite3_stmt *)st, (int)i);
    size_t n;
    char *p;
    if (!t) return rt_str("");
    n = strlen(t);
    p = rt_alloc((int64_t)n + 1);
    memcpy(p, t, n);
    p[n] = 0;
    return (OxlStr){ p, (int64_t)n };
}
OxlStr rt_sqlite_col_decl(void *st, int64_t i) {
    /* sqlite3_column_decltype is NULL for expression columns — report
     * "" so the sql lane's declared-type field degrades to absent */
    const char *t = sqlite3_column_decltype((sqlite3_stmt *)st, (int)i);
    size_t n;
    char *p;
    if (!t) return rt_str("");
    n = strlen(t);
    p = rt_alloc((int64_t)n + 1);
    memcpy(p, t, n);
    p[n] = 0;
    return (OxlStr){ p, (int64_t)n };
}
void rt_sqlite_finalize(void *st) { sqlite3_finalize((sqlite3_stmt *)st); }
OxlStr rt_sqlite_errstr(void *db) {
    /* errmsg's buffer is sqlite-owned — scope-copy before the next db
     * call can overwrite it */
    const char *m = sqlite3_errmsg((sqlite3 *)db);
    size_t n;
    char *p;
    if (!m) return rt_str("");
    n = strlen(m);
    p = rt_alloc((int64_t)n + 1);
    memcpy(p, m, n);
    p[n] = 0;
    return (OxlStr){ p, (int64_t)n };
}
OxlStr rt_sqlite_errstr_rc(int64_t rc) {
    /* sqlite3_errstr is process-global — no db handle needed, which is
     * what lets Rows report step errors without carrying the db */
    const char *m = sqlite3_errstr((int)rc);
    size_t n;
    char *p;
    if (!m) return rt_str("");
    n = strlen(m);
    p = rt_alloc((int64_t)n + 1);
    memcpy(p, m, n);
    p[n] = 0;
    return (OxlStr){ p, (int64_t)n };
}

#endif /* OXL_SQLITE */

/* ---------------- S3: str ordering, platform probe, clock, libm ---- */

/* byte-wise lexicographic order — the shared str < str semantics:
 * prefix decides, then length breaks the tie ("a" < "ab") */
int64_t rt_str_cmp(OxlStr a, OxlStr b) {
    size_t n = a.n < b.n ? (size_t)a.n : (size_t)b.n;
    int c = n ? memcmp(a.p, b.p, n) : 0;
    if (c) return c;
    return a.n < b.n ? -1 : a.n > b.n ? 1 : 0;
}

/* the binary knows its own platform — filepath keys OS semantics off it */
int64_t rt_is_windows(void) {
#ifdef _WIN32
    return 1;
#else
    return 0;
#endif
}

/* host CPU arch — the llvm lane picks its C-boundary aggregate ABI
 * spelling from this (byval stack copies only exist on SysV x86-64;
 * AAPCS64 and win64 both pass a pointer to the composite). */
OxlStr rt_host_arch(void) {
#if defined(__x86_64__) || defined(_M_X64)
    return rt_str("x86_64");
#elif defined(__aarch64__) || defined(_M_ARM64)
    return rt_str("aarch64");
#elif defined(__arm__) || defined(_M_ARM)
    return rt_str("arm");
#elif defined(__i386__) || defined(_M_IX86)
    return rt_str("x86");
#else
    return rt_str("unknown");
#endif
}

/* "YYYY-MM-DD HH:MM:SS" local time — log line stamps, time.stamp() */
OxlStr rt_timestr(void) {
    char buf[20];
    time_t t = time(NULL);
    struct tm tmv;
#ifdef _WIN32
    localtime_s(&tmv, &t);
#else
    localtime_r(&t, &tmv);
#endif
    size_t n = strftime(buf, sizeof buf, "%Y-%m-%d %H:%M:%S", &tmv);
    char *p = rt_alloc((int64_t)n + 1);
    memcpy(p, buf, n);
    p[n] = 0;
    return (OxlStr){ p, (int64_t)n };
}

/* crypto entropy — the rt_csrand prefix is what emit_and_cc and
 * tests/run.sh grep for -DOXL_CRYPTO (+ -lbcrypt on Windows, the
 * ws2_32/net pairing). Fills b.ptr[0..b.len); 0 on success,
 * -errno/-GLE on failure — the fd contract. */
#ifdef OXL_CRYPTO
#if defined(_WIN32)
#include <bcrypt.h>
#include <winternl.h>
#elif defined(__linux__) || defined(__ANDROID__)
#include <sys/random.h>
#endif
int64_t rt_csrand(RtSlice b) {
    if (b.len <= 0) return 0;
    uint8_t *p = (uint8_t *)b.ptr;
    int64_t left = b.len;
#ifdef _WIN32
    /* CNG system-preferred RNG — the only flag the client fill needs.
     * NTSTATUS is not a GetLastError code and failure values are
     * negative: report CNG failures as -EIO in the errno domain
     * rt_errstr decodes — a bare -st would flip the sign and read as
     * success-tagged garbage. */
    while (left > 0) {
        ULONG chunk = left > 0xFFFFFFFFLL ? 0xFFFFFFFFUL : (ULONG)left;
        NTSTATUS st = BCryptGenRandom(NULL, p, chunk,
                                      BCRYPT_USE_SYSTEM_PREFERRED_RNG);
        if (st != 0)
            return -(int64_t)EIO;
        p += chunk;
        left -= chunk;
    }
    return 0;
#elif defined(__linux__) || defined(__ANDROID__)
    while (left > 0) {
        ssize_t r = getrandom(p, (size_t)left, 0);
        if (r < 0) {
            if (errno == EINTR) continue;
            return -(int64_t)errno;
        }
        if (r == 0) return -5; /* EIO — getrandom can't legally short-fill */
        p += r;
        left -= r;
    }
    return 0;
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || \
      defined(__NetBSD__) || defined(__DragonFly__) || defined(__sun)
    arc4random_buf(p, (size_t)left);
    return 0;
#else
    /* no getrandom/arc4random — drain /dev/urandom to full */
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0) return -(int64_t)errno;
    while (left > 0) {
        ssize_t r = read(fd, p, (size_t)left);
        if (r < 0) {
            if (errno == EINTR) continue;
            int e = errno;
            close(fd);
            return -(int64_t)e;
        }
        if (r == 0) { /* short read before EOF would be an urandom bug */
            close(fd);
            return -5; /* EIO */
        }
        p += r;
        left -= r;
    }
    close(fd);
    return 0;
#endif
}
#endif /* OXL_CRYPTO */

/* libm wrappers — the rt_m_ prefix is what the driver greps for
 * -DOXL_MATH + -lm. Unguarded would force -lm onto every build even
 * without gc-sections; the flag/lib pair arrives together, like
 * sqlite. All C99; msvcrt/mingw carry the same names (no -lm). */
#ifdef OXL_MATH
double rt_m_sqrt(double x) { return sqrt(x); }
double rt_m_pow(double x, double y) { return pow(x, y); }
double rt_m_exp(double x) { return exp(x); }
double rt_m_log(double x) { return log(x); }
double rt_m_log10(double x) { return log10(x); }
double rt_m_log2(double x) { return log2(x); }
double rt_m_floor(double x) { return floor(x); }
double rt_m_ceil(double x) { return ceil(x); }
double rt_m_trunc(double x) { return trunc(x); }
double rt_m_round(double x) { return round(x); }
double rt_m_fmod(double x, double y) { return fmod(x, y); }
double rt_m_fabs(double x) { return fabs(x); }
double rt_m_hypot(double x, double y) { return hypot(x, y); }
double rt_m_sin(double x) { return sin(x); }
double rt_m_cos(double x) { return cos(x); }
double rt_m_tan(double x) { return tan(x); }
double rt_m_asin(double x) { return asin(x); }
double rt_m_acos(double x) { return acos(x); }
double rt_m_atan(double x) { return atan(x); }
double rt_m_atan2(double y, double x) { return atan2(y, x); }
double rt_m_nan(void) { return NAN; }
double rt_m_inf(int64_t sign) { return sign < 0 ? -INFINITY : INFINITY; }
int64_t rt_m_isnan(double x) { return isnan(x) ? 1 : 0; }
int64_t rt_m_isinf(double x) { return isinf(x) ? 1 : 0; }
int64_t rt_m_signbit(double x) { return signbit(x) ? 1 : 0; }
#endif /* OXL_MATH */


/* ---------------- process & dir primitives (T0) ----------------
 * argv/env arrive as []str (RtSlice of OxlStr elems). argv[0] is the
 * program; PATH resolution applies (posix_spawnp / CreateProcess both
 * search it). env entries are "K=V" overrides merged onto the inherited
 * environment — an empty env slice inherits unchanged.
 * Return contract: >=0 is the child exit status (POSIX exit code, or
 * 128+signal when killed; Windows GetExitCodeProcess). <0 is a negative
 * errno / GetLastError for a failure in spawn/pipe/wait itself — a
 * nonzero child exit is a status, never an error. */

static char *os_cstr(OxlStr s) {
    char *p = xmalloc((size_t)s.n + 1);
    memcpy(p, s.p, (size_t)s.n);
    p[s.n] = 0;
    return p;
}

/* NULL-terminated argv copy; NULL on an embedded-NUL arg (caller maps
 * to -EINVAL — the truncated arg would otherwise silently rename the
 * program being run) */
static char **argv_c(RtSlice argv) {
    char **a = xmalloc(((size_t)argv.len + 1) * sizeof(char *));
    for (int64_t i = 0; i < argv.len; i++) {
        OxlStr s = ((OxlStr *)argv.ptr)[i];
        if (s.n > 0 && memchr(s.p, 0, (size_t)s.n)) { free(a); return NULL; }
        a[i] = os_cstr(s);
    }
    a[argv.len] = NULL;
    return a;
}

#ifndef _WIN32
extern char **environ;
#endif

#ifdef _WIN32
/* UTF-8 <-> UTF-16 for the wide process APIs — oxl strings are UTF-8
 * and the A-suffixed calls would reinterpret them in the ANSI code
 * page, mangling any arg/path/env value that isn't ASCII */
static wchar_t *u2w(const char *s, int64_t n) {
    int wn = MultiByteToWideChar(CP_UTF8, 0, s, (int)n, NULL, 0);
    wchar_t *w = xmalloc(((size_t)wn + 1) * sizeof *w);
    MultiByteToWideChar(CP_UTF8, 0, s, (int)n, w, wn);
    w[wn] = 0;
    return w;
}

static wchar_t *u2wz(const char *s) { return u2w(s, (int64_t)strlen(s) + 1); }

static char *w2u(const wchar_t *w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    char *s = xmalloc((size_t)n);
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL);
    return s;
}
#endif

static int env_key_eq(const char *base, OxlStr ov) {
    const char *eq = strchr(base, '=');
    const char *oeq = memchr(ov.p, '=', (size_t)ov.n);
    if (!eq) return 0;
    /* a bare-key override (no '=') still matches — it strips the
     * inherited entry rather than replacing its value */
    size_t k = (size_t)(eq - base), ok = oeq ? (size_t)(oeq - ov.p) : (size_t)ov.n;
    return k == ok && memcmp(base, ov.p, k) == 0;
}

/* envp = inherited environment with overrides applied (replace on key
 * match, else append). NULL when env is empty → caller inherits. */
/* inherited env as UTF-8 strings: _wenviron is authoritative on
 * Windows (_environ entries would arrive ANSI-decoded and mangle
 * non-ASCII values in the merged block); POSIX borrows environ */
static char **env_base(void) {
#ifdef _WIN32
    size_t n = 0;
    if (_wenviron) {
        while (_wenviron[n]) n++;
        char **r = xmalloc((n + 1) * sizeof *r);
        for (size_t i = 0; i < n; i++) r[i] = w2u(_wenviron[i]);
        r[n] = NULL;
        return r;
    }
    /* _wenviron is created lazily by the UCRT — a wmain entry or the
     * first wide-env call — so under main() it can still be null here.
     * Fall back to the OS block or the merged child environment would
     * contain only the overrides and drop PATH/SystemRoot. */
    wchar_t *blk = GetEnvironmentStringsW();
    if (!blk) return NULL;
    for (wchar_t *p = blk; *p; p += wcslen(p) + 1) n++;
    char **r = xmalloc((n + 1) * sizeof *r);
    n = 0;
    for (wchar_t *p = blk; *p; p += wcslen(p) + 1) r[n++] = w2u(p);
    r[n] = NULL;
    FreeEnvironmentStringsW(blk);
    return r;
#else
    return environ;
#endif
}

static char **env_merge(RtSlice env, int64_t *napp) {
    *napp = 0;
    if (env.len <= 0) return NULL;
    char **base = env_base();
    if (!base) return NULL;   /* inherited env unreadable — callers must error, not spawn with overrides only */
    size_t nb = 0;
    while (base[nb]) nb++;
    char **r = xmalloc((nb + (size_t)env.len + 1) * sizeof(char *));
    size_t w = 0;
    for (size_t i = 0; i < nb; i++) {
        int drop = 0;
        for (int64_t j = 0; j < env.len; j++)
            if (env_key_eq(base[i], ((OxlStr *)env.ptr)[j])) { drop = 1; break; }
        if (!drop) r[w++] = base[i];
    }
    for (int64_t j = 0; j < env.len; j++) {
        OxlStr ov = ((OxlStr *)env.ptr)[j];
        if (!memchr(ov.p, '=', (size_t)ov.n)) continue;   /* strip key — never appended */
        r[w++] = os_cstr(ov);
        (*napp)++;
    }
    r[w] = NULL;
#ifdef _WIN32
    free(base);   /* the w2u'd strings live on in r — only the array goes */
#endif
    return r;
}

/* release an env_merge result: the trailing nov entries are always
 * os_cstr copies; the kept base strings point into environ on POSIX
 * but are w2u allocations on Windows, so there every entry frees */
static void env_merge_free(char **ev, int64_t nov) {
    if (!ev) return;
    size_t n = 0;
    while (ev[n]) n++;
    size_t first = (nov >= 0 && (size_t)nov <= n) ? n - (size_t)nov : 0;
#ifdef _WIN32
    first = 0;
#endif
    for (size_t i = first; i < n; i++) free(ev[i]);
    free(ev);
}

/* process environment as name/value pairs — rt_lsdir's contract on a
 * bigger axis: each element is an OxlStr[2] (name, value), heap-
 * retained, a read-only snapshot. env_base() already does the
 * platform dance (_wenviron / GetEnvironmentStringsW on Windows —
 * UTF-8, never ANSI — environ on POSIX); an entry with no '=' is a
 * bare name with no value to pair and is skipped. The strings are
 * borrowed into the slice: on Windows they are the w2u allocations,
 * on POSIX they point into environ — both live for the process's
 * lifetime either way. */
RtSlice rt_environ(void) {
#ifdef _WIN32
    /* env_base()'s w2u strings are xmalloc'd while the slice only
     * borrows them — snapshot once and retain the whole block for the
     * process (the runtime's standing policy for interned data)
     * rather than leaking an environment copy per call */
    static char **environ_snap;
    if (!environ_snap) environ_snap = env_base();
    char **base = environ_snap;
#else
    char **base = env_base();
#endif
    if (!base) return (RtSlice){ NULL, 0, 0, 1, NULL };
    size_t nb = 0;
    while (base[nb]) nb++;
    OxlStr *elems = rt_alloc_own((nb > 0 ? nb : 1) * 2 * sizeof *elems);
    size_t n = 0;
    for (size_t i = 0; i < nb; i++) {
        const char *eq = strchr(base[i], '=');
        if (!eq) continue;
#ifdef _WIN32
        /* hidden per-drive entries ("=C:=path") carry '=' inside the
         * name — split at the SECOND '=' so the pair stays
         * name/value shaped instead of yielding an empty name */
        if (eq == base[i]) {
            const char *eq2 = strchr(eq + 1, '=');
            if (!eq2) continue;
            eq = eq2;
        }
#endif
        elems[2 * n]     = (OxlStr){ base[i], (int64_t)(eq - base[i]) };
        elems[2 * n + 1] = (OxlStr){ eq + 1, (int64_t)strlen(eq + 1) };
        n++;
    }
    /* no free(base): POSIX borrows environ outright; Windows keeps the
     * cached snapshot — only the elems array is the caller's to free */
    return (RtSlice){ elems, (int64_t)n, (int64_t)n, 1, elems };
}

/* release an argv_c result — every string is an os_cstr copy */
static void argv_free(char **av) {
    if (!av) return;
    for (size_t i = 0; av[i]; i++) free(av[i]);
    free(av);
}

/* growable byte buffer for captured child output — xmalloc'd, process-
 * lifetime retained (the runtime's standing policy for interned data) */
static void bufcat(char **b, int64_t *len, int64_t *cap, const char *d, int64_t n) {
    if (*len + n > *cap) {
        int64_t nc = *cap ? *cap : 4096;
        while (*len + n > nc) nc *= 2;
        char *nb = xmalloc((size_t)nc);
        if (*b) memcpy(nb, *b, (size_t)*len);
        *b = nb;
        *cap = nc;
    }
    memcpy(*b + *len, d, (size_t)n);
    *len += n;
}

int64_t rt_mkdir(OxlStr path) {
    if (path.n > 0 && memchr(path.p, 0, (size_t)path.n)) return -EINVAL;
    const char *cp = rt_cstr(path);
#ifdef _WIN32
    return CreateDirectoryA(cp, NULL) ? 0 : RT_GLE();
#else
    return mkdir(cp, 0777) < 0 ? -(int64_t)errno : 0;
#endif
}

int64_t rt_rmdir(OxlStr path) {
    if (path.n > 0 && memchr(path.p, 0, (size_t)path.n)) return -EINVAL;
    const char *cp = rt_cstr(path);
#ifdef _WIN32
    return RemoveDirectoryA(cp) ? 0 : RT_GLE();
#else
    return rmdir(cp) < 0 ? -(int64_t)errno : 0;
#endif
}

int64_t rt_rename(OxlStr old_p, OxlStr new_p) {
    if ((old_p.n > 0 && memchr(old_p.p, 0, (size_t)old_p.n)) ||
        (new_p.n > 0 && memchr(new_p.p, 0, (size_t)new_p.n))) return -EINVAL;
    const char *oc = rt_cstr(old_p), *nc = rt_cstr(new_p);
#ifdef _WIN32
    /* rename() can't cross volumes or replace — MoveFileEx can both */
    return MoveFileExA(oc, nc, MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED)
        ? 0 : RT_GLE();
#else
    return rename(oc, nc) < 0 ? -(int64_t)errno : 0;
#endif
}

/* chmod: POSIX mode bits; on Windows only the owner-write bit is
 * honored (_chmod maps to the read-only file attribute) — mode with
 * owner write clears read-only, without it sets read-only. */
int64_t rt_chmod(OxlStr path, int64_t mode) {
    if (path.n > 0 && memchr(path.p, 0, (size_t)path.n)) return -EINVAL;
    const char *cp = rt_cstr(path);
#ifdef _WIN32
    return _chmod(cp, (mode & 0200) ? (_S_IREAD | _S_IWRITE) : _S_IREAD)
        ? RT_GLE() : 0;
#else
    return chmod(cp, (mode_t)(mode & 0777)) < 0 ? -(int64_t)errno : 0;
#endif
}

#ifndef _WIN32
static int64_t child_status(pid_t pid) {
    int st;
    while (waitpid(pid, &st, 0) < 0) {
        if (errno == EINTR) continue;
        return -(int64_t)errno;
    }
    if (WIFEXITED(st)) return WEXITSTATUS(st);
    if (WIFSIGNALED(st)) return 128 + WTERMSIG(st);
    return st;
}

int64_t rt_proc_run(RtSlice argv, RtSlice env) {
    if (argv.len < 1) return -EINVAL;
    char **av = argv_c(argv);
    if (!av) return -EINVAL;
    int64_t napp = 0;
    char **ev = env_merge(env, &napp);
    if (env.len > 0 && !ev) { argv_free(av); return -EIO; }
    pid_t pid;
    int rc = posix_spawnp(&pid, av[0], NULL, NULL, av, ev ? ev : environ);
    argv_free(av);
    env_merge_free(ev, napp);
    if (rc != 0) return -(int64_t)rc;   /* spawn failures report errno directly */
    return child_status(pid);
}

int64_t rt_proc_output(RtSlice argv, RtSlice env, RtSlice *out, RtSlice *errb) {
    if (argv.len < 1) return -EINVAL;
    char **av = argv_c(argv);
    if (!av) return -EINVAL;
    int64_t napp = 0;
    char **ev = env_merge(env, &napp);
    if (env.len > 0 && !ev) { argv_free(av); return -EIO; }
    int op[2] = { -1, -1 }, ep[2] = { -1, -1 };
    if (pipe(op) < 0) {
        int e = errno;
        argv_free(av); env_merge_free(ev, napp);
        return -(int64_t)e;
    }
    if (pipe(ep) < 0) {
        int e = errno;
        close(op[0]); close(op[1]);
        argv_free(av); env_merge_free(ev, napp);
        return -(int64_t)e;
    }
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, op[1], STDOUT_FILENO);
    posix_spawn_file_actions_adddup2(&fa, ep[1], STDERR_FILENO);
    posix_spawn_file_actions_addclose(&fa, op[0]);
    posix_spawn_file_actions_addclose(&fa, op[1]);
    posix_spawn_file_actions_addclose(&fa, ep[0]);
    posix_spawn_file_actions_addclose(&fa, ep[1]);
    pid_t pid;
    int rc = posix_spawnp(&pid, av[0], &fa, NULL, av, ev ? ev : environ);
    posix_spawn_file_actions_destroy(&fa);
    argv_free(av);
    env_merge_free(ev, napp);
    close(op[1]);
    close(ep[1]);
    if (rc != 0) {
        close(op[0]); close(ep[0]);
        return -(int64_t)rc;
    }
    /* drain both pipes concurrently — a child that fills one pipe while
     * the parent blocks reading the other deadlocks; poll covers both */
    char *ob = NULL, *eb = NULL;
    int64_t olen = 0, ocap = 0, elen = 0, ecap = 0;
    int fds[2] = { op[0], ep[0] };
    for (;;) {
        if (fds[0] < 0 && fds[1] < 0) break;
        struct pollfd pf[2];
        for (int i = 0; i < 2; i++) {
            pf[i].fd = fds[i];
            pf[i].events = POLLIN;
            pf[i].revents = 0;
        }
        if (poll(pf, 2, -1) < 0) {
            if (errno == EINTR) continue;
            break;
        }
        for (int i = 0; i < 2; i++) {
            if (pf[i].fd < 0 || !pf[i].revents) continue;
            char tmp[8192];
            /* POLLHUP/ERR can still carry buffered data — read first */
            ssize_t n = read(pf[i].fd, tmp, sizeof tmp);
            if (n > 0) {
                if (i == 0) bufcat(&ob, &olen, &ocap, tmp, n);
                else bufcat(&eb, &elen, &ecap, tmp, n);
            } else {
                close(pf[i].fd);
                fds[i] = -1;
            }
        }
    }
    int64_t st = child_status(pid);
    /* base NULL on both: bufcat buffers are xmalloc'd and retained
     * for the process lifetime — not rt-own blocks, nothing to free */
    out->ptr = ob;  out->len = olen;  out->cap = ocap;  out->heap = 1; out->base = NULL;
    errb->ptr = eb; errb->len = elen; errb->cap = ecap; errb->heap = 1; errb->base = NULL;
    return st;
}

#else /* _WIN32 */

/* CommandLineToArgvW-compatible quoting: quote when empty/space/tab/
 * quote present; inside quotes, backslashes preceding a quote double,
 * the quote escapes as \", and trailing backslashes double. */
static char *win_quote(OxlStr a) {
    int need = a.n == 0;
    for (int64_t i = 0; i < a.n && !need; i++) {
        char c = a.p[i];
        if (c == ' ' || c == '\t' || c == '"') need = 1;
    }
    if (!need) return os_cstr(a);
    char *b = xmalloc((size_t)a.n * 2 + 3), *w = b;
    *w++ = '"';
    int64_t bs = 0;
    for (int64_t i = 0; i < a.n; i++) {
        char c = a.p[i];
        if (c == '\\') { bs++; continue; }
        if (c == '"') {
            /* a quote doubles the pending backslashes and takes one
             * more to escape itself */
            for (int64_t k = 0; k < 2 * bs + 1; k++) *w++ = '\\';
        } else {
            /* backslashes not preceding a quote are literal */
            for (int64_t k = 0; k < bs; k++) *w++ = '\\';
        }
        bs = 0;
        *w++ = c;
    }
    for (int64_t k = 0; k < 2 * bs; k++) *w++ = '\\';
    *w++ = '"';
    *w = 0;
    return b;
}

static char *join_cmdline(RtSlice argv) {
    char **q = xmalloc((size_t)argv.len * sizeof(char *));
    size_t n = 1;
    for (int64_t i = 0; i < argv.len; i++) {
        q[i] = win_quote(((OxlStr *)argv.ptr)[i]);
        n += strlen(q[i]) + 1;
    }
    char *b = xmalloc(n), *w = b;
    for (int64_t i = 0; i < argv.len; i++) {
        size_t l = strlen(q[i]);
        memcpy(w, q[i], l);
        w += l;
        if (i + 1 < argv.len) *w++ = ' ';
        free(q[i]);
    }
    *w = 0;
    free(q);
    return b;
}

/* Unicode env blocks must be sorted or CreateProcessW rejects them —
 * case-insensitive primary key, codepoint order on ties (uppercase
 * before lowercase, matching the system's own block layout) */
static int wenv_cmp(const void *a, const void *b) {
    const wchar_t *x = *(const wchar_t *const *)a;
    const wchar_t *y = *(const wchar_t *const *)b;
    int c = _wcsicmp(x, y);
    return c ? c : wcscmp(x, y);
}

/* merged env as the sorted double-NUL wide block CreateProcessW
 * expects (paired with CREATE_UNICODE_ENVIRONMENT) */
static wchar_t *env_block_w(RtSlice env) {
    int64_t napp = 0;
    char **m = env_merge(env, &napp);
    if (!m) return NULL;
    int64_t n = 0;
    for (char **p = m; *p; p++) n++;
    wchar_t **ws = xmalloc((size_t)n * sizeof *ws);
    for (int64_t i = 0; i < n; i++) ws[i] = u2wz(m[i]);
    qsort(ws, (size_t)n, sizeof *ws, wenv_cmp);
    size_t total = 1;
    for (int64_t i = 0; i < n; i++) total += wcslen(ws[i]) + 1;
    wchar_t *b = xmalloc(total * sizeof *b), *o = b;
    for (int64_t i = 0; i < n; i++) {
        size_t l = wcslen(ws[i]);
        memcpy(o, ws[i], l * sizeof *o);
        o += l;
        *o++ = 0;
        free(ws[i]);
    }
    *o = 0;
    free(ws);
    env_merge_free(m, napp);
    return b;
}

int64_t rt_proc_run(RtSlice argv, RtSlice env) {
    if (argv.len < 1) return -EINVAL;
    char *cmd = join_cmdline(argv);
    wchar_t *cmdw = u2wz(cmd);
    wchar_t *envw = env_block_w(env);
    if (env.len > 0 && !envw) {
        free(cmd); free(cmdw);
        return -EIO;
    }
    STARTUPINFOW si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION pi;
    int64_t rc = 0;
    if (!CreateProcessW(NULL, cmdw, NULL, NULL, TRUE,
                        CREATE_UNICODE_ENVIRONMENT, envw, NULL, &si, &pi)) {
        rc = RT_GLE();
    } else {
        WaitForSingleObject(pi.hProcess, INFINITE);
        DWORD code = 0;
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        rc = (int64_t)code;
    }
    free(cmd); free(cmdw); free(envw);
    return rc;
}

typedef struct { HANDLE h; char *buf; int64_t len, cap; } RtDrain;
static DWORD WINAPI drain_th(void *pv) {
    RtDrain *d = pv;
    char tmp[8192];
    for (;;) {
        DWORD n = 0;
        if (!ReadFile(d->h, tmp, sizeof tmp, &n, NULL) || n == 0) break;
        bufcat(&d->buf, &d->len, &d->cap, tmp, (int64_t)n);
    }
    return 0;
}

int64_t rt_proc_output(RtSlice argv, RtSlice env, RtSlice *out, RtSlice *errb) {
    if (argv.len < 1) return -EINVAL;
    char *cmd = join_cmdline(argv);
    wchar_t *cmdw = u2wz(cmd);
    wchar_t *envw = env_block_w(env);
    if (env.len > 0 && !envw) {
        free(cmd); free(cmdw);
        return -EIO;
    }
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    HANDLE outR = NULL, outW = NULL, errR = NULL, errW = NULL;
    if (!CreatePipe(&outR, &outW, &sa, 0)) {
        DWORD e = GetLastError();
        free(cmd); free(cmdw); free(envw);
        return -((int64_t)e | RT_GLE_TAG);
    }
    SetHandleInformation(outR, HANDLE_FLAG_INHERIT, 0);
    if (!CreatePipe(&errR, &errW, &sa, 0)) {
        DWORD e = GetLastError();
        CloseHandle(outR); CloseHandle(outW);
        free(cmd); free(cmdw); free(envw);
        return -((int64_t)e | RT_GLE_TAG);
    }
    SetHandleInformation(errR, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = outW;
    si.hStdError = errW;
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(NULL, cmdw, NULL, NULL, TRUE,
                        CREATE_UNICODE_ENVIRONMENT, envw, NULL, &si, &pi)) {
        DWORD e = GetLastError();
        CloseHandle(outR); CloseHandle(outW);
        CloseHandle(errR); CloseHandle(errW);
        free(cmd); free(cmdw); free(envw);
        return -((int64_t)e | RT_GLE_TAG);
    }
    CloseHandle(outW);
    CloseHandle(errW);
    /* two drain threads — same don't-block-one-pipe-on-the-other rule */
    RtDrain d1 = { outR, NULL, 0, 0 }, d2 = { errR, NULL, 0, 0 };
    HANDLE t1 = CreateThread(NULL, 0, drain_th, &d1, 0, NULL);
    HANDLE t2 = CreateThread(NULL, 0, drain_th, &d2, 0, NULL);
    WaitForSingleObject(pi.hProcess, INFINITE);
    if (t1) { WaitForSingleObject(t1, INFINITE); CloseHandle(t1); }
    if (t2) { WaitForSingleObject(t2, INFINITE); CloseHandle(t2); }
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CloseHandle(outR);
    CloseHandle(errR);
    free(cmd); free(cmdw); free(envw);
    out->ptr = d1.buf;  out->len = d1.len;  out->cap = d1.cap;  out->heap = 1; out->base = NULL;
    errb->ptr = d2.buf; errb->len = d2.len; errb->cap = d2.cap; errb->heap = 1; errb->base = NULL;
    return (int64_t)code;
}
#endif /* _WIN32 */

/* ---------------- runtime type descriptors (R1) ---------------- */
/* codegen always emits `o_desc_tab`/`o_desc_tab_n` — a {0}-row stub
 * when no tdesc fold ran, so rt_desc_count() -> 0 makes every td arg
 * below out-of-bounds and table-free programs behave identically to
 * today. (A same-object weak stub here does NOT work: rt.o's own
 * references bind section-locally to it at assemble time, so
 * --gc-sections would strip the generated emit's strong table.) */

static const RtTypeDesc *desc_at(int64_t td) {
    if (td < 0 || td >= o_desc_tab_n) return 0;
    return &o_desc_tab[td];
}
static const RtFieldDesc *desc_f_at(int64_t td, int64_t i) {
    const RtTypeDesc *d = desc_at(td);
    if (!d || i < 0 || i >= d->nfields) return 0;
    return &d->fields[i];
}
static const RtVariantDesc *desc_v_at(int64_t td, int64_t vi) {
    const RtTypeDesc *d = desc_at(td);
    if (!d || vi < 0 || vi >= d->nvars) return 0;
    return &d->vars[vi];
}
static const RtFieldDesc *desc_vf_at(int64_t td, int64_t vi, int64_t fi) {
    const RtVariantDesc *v = desc_v_at(td, vi);
    if (!v || fi < 0 || fi >= v->nfields) return 0;
    return &v->fields[fi];
}

/* --- field reads --- */
int64_t rt_field_i64(int64_t a) { return *(int64_t *)(uintptr_t)a; }
int64_t rt_field_i32(int64_t a) { return *(int32_t *)(uintptr_t)a; }
int64_t rt_field_u8(int64_t a) { return *(uint8_t *)(uintptr_t)a; }
double rt_field_f64(int64_t a) { return *(double *)(uintptr_t)a; }
OxlStr rt_field_str(int64_t a) { return *(OxlStr *)(uintptr_t)a; }
OxlStr rt_field_cstr(int64_t a) {
    const char *p = *(const char **)(uintptr_t)a;
    return p ? rt_str(p) : rt_str("");
}
int64_t rt_field_ptr(int64_t a) { return (int64_t)(uintptr_t)*(void **)(uintptr_t)a; }

/* --- field writes --- */
void rt_field_set_i64(int64_t a, int64_t v) { *(int64_t *)(uintptr_t)a = v; }
void rt_field_set_i32(int64_t a, int64_t v) { *(int32_t *)(uintptr_t)a = (int32_t)v; }
void rt_field_set_u8(int64_t a, int64_t v) { *(uint8_t *)(uintptr_t)a = (uint8_t)v; }
void rt_field_set_f64(int64_t a, double v) { *(double *)(uintptr_t)a = v; }
int64_t rt_field_f64bits(int64_t a) { union { double d; int64_t i; } u; u.d = *(double *)(uintptr_t)a; return u.i; }
int64_t rt_f64bits(double v) { union { double d; int64_t i; } u; u.d = v; return u.i; }
void rt_field_set_f64bits(int64_t a, int64_t v) { union { double d; int64_t i; } u; u.i = v; *(double *)(uintptr_t)a = u.d; }
void rt_field_set_str(int64_t a, OxlStr v) { *(OxlStr *)(uintptr_t)a = v; }
void rt_field_set_ptr(int64_t a, int64_t v) { *(void **)(uintptr_t)a = (void *)(uintptr_t)v; }
void rt_field_set_slice(int64_t a, int64_t hdr) { *(RtSlice *)(uintptr_t)a = *(RtSlice *)(uintptr_t)hdr; }

/* --- descriptor accessors --- */
int64_t rt_desc_count(void) { return o_desc_tab_n; }
OxlStr rt_desc_name(int64_t td) {
    const RtTypeDesc *d = desc_at(td);
    return d && d->name ? rt_str(d->name) : rt_str("");
}
int64_t rt_desc_kind(int64_t td) { const RtTypeDesc *d = desc_at(td); return d ? d->kind : -1; }
int64_t rt_desc_size(int64_t td) { const RtTypeDesc *d = desc_at(td); return d ? d->size : -1; }
int64_t rt_desc_align(int64_t td) { const RtTypeDesc *d = desc_at(td); return d ? d->align : -1; }
int64_t rt_desc_nfields(int64_t td) { const RtTypeDesc *d = desc_at(td); return d ? d->nfields : -1; }
int64_t rt_desc_elem(int64_t td) { const RtTypeDesc *d = desc_at(td); return d ? d->elem : -1; }
int64_t rt_desc_elem_ptr(int64_t td) { const RtTypeDesc *d = desc_at(td); return d ? d->elem_ptr : -1; }
int64_t rt_desc_nvars(int64_t td) { const RtTypeDesc *d = desc_at(td); return d ? d->nvars : -1; }
OxlStr rt_desc_v_name(int64_t td, int64_t vi) {
    const RtVariantDesc *v = desc_v_at(td, vi);
    return v && v->name ? rt_str(v->name) : rt_str("");
}
int64_t rt_desc_v_nfields(int64_t td, int64_t vi) { const RtVariantDesc *v = desc_v_at(td, vi); return v ? v->nfields : -1; }
OxlStr rt_desc_v_f_name(int64_t td, int64_t vi, int64_t fi) {
    const RtFieldDesc *f = desc_vf_at(td, vi, fi);
    return f && f->name ? rt_str(f->name) : rt_str("");
}
int64_t rt_desc_v_f_td(int64_t td, int64_t vi, int64_t fi) { const RtFieldDesc *f = desc_vf_at(td, vi, fi); return f ? f->td : -1; }
int64_t rt_desc_v_f_off(int64_t td, int64_t vi, int64_t fi) { const RtFieldDesc *f = desc_vf_at(td, vi, fi); return f ? f->off : -1; }
int64_t rt_desc_v_f_ptr(int64_t td, int64_t vi, int64_t fi) { const RtFieldDesc *f = desc_vf_at(td, vi, fi); return f ? f->ptr : -1; }
int64_t rt_desc_v_base(int64_t td) { const RtTypeDesc *d = desc_at(td); return d ? d->v_base : -1; }

/* enum re-tag scrub: zero the union payload region
 * [addr+v_base, addr+size) so a variant switch can't reinterpret the
 * previous variant's scalar bytes as a live pointer slot. The tag
 * word sits below v_base and is never touched; bad td / null addr /
 * non-positive span no-op like the other desc helpers' sentinels. */
void rt_desc_zero_payload(int64_t td, int64_t addr) {
    const RtTypeDesc *d = desc_at(td);
    int64_t n;
    if (!d || addr == 0 || d->v_base < 0) return;
    n = d->size - d->v_base;
    if (n <= 0) return;
    memset((void *)(uintptr_t)(addr + d->v_base), 0, (size_t)n);
}
OxlStr rt_desc_f_sname(int64_t td, int64_t i) {
    const RtFieldDesc *f = desc_f_at(td, i);
    return f && f->name ? rt_str(f->name) : rt_str("");
}
int64_t rt_desc_f_off(int64_t td, int64_t i) { const RtFieldDesc *f = desc_f_at(td, i); return f ? f->off : -1; }
int64_t rt_desc_f_td(int64_t td, int64_t i) { const RtFieldDesc *f = desc_f_at(td, i); return f ? f->td : -1; }
OxlStr rt_desc_f_tag(int64_t td, int64_t i) {
    const RtFieldDesc *f = desc_f_at(td, i);
    return f && f->tag ? rt_str(f->tag) : rt_str("");
}
int64_t rt_desc_f_ptr(int64_t td, int64_t i) { const RtFieldDesc *f = desc_f_at(td, i); return f ? f->ptr : -1; }

int64_t rt_desc_alloc(int64_t td) {
    const RtTypeDesc *d = desc_at(td);
    int64_t sz;
    void *p;
    if (!d) return -1;
    sz = d->size > 0 ? d->size : 1;
    /* alloc_in rounds +15 then adds ObjHdr — an unrepresentable total
     * must fail here, not wrap into an under-sized malloc */
    if (sz > INT64_MAX - 15 - (int64_t)sizeof(ObjHdr)) return -1;
    p = rt_alloc_own(sz);
    memset(p, 0, (size_t)sz);
    return (int64_t)(uintptr_t)p;
}

/* decode lane for SLICE fields: td is the ELEMENT descriptor — mints
 * a live RtSlice{ptr,len,cap,heap,base} header + n*elem-size backing on the
 * own lane; callers store it per FieldDesc.ptr (rt_field_set_ptr for
 * `own []T`, rt_field_set_slice for inline `[]T`) */
int64_t rt_desc_alloc_slice(int64_t std, int64_t n) {
    const RtTypeDesc *sd = desc_at(std);
    const RtTypeDesc *d;
    RtSlice *h;
    int64_t esz, total;
    if (!sd || n < 0 || sd->kind != 5 /* KindSlice */) return -1;
    d = desc_at(sd->elem);
    if (!d) return -1;
    /* elem_ptr lanes ([]own T) store pointers at stride sizeof(void*)
     * — sizing off the pointee desc under-allocates when sizeof(T)<8 */
    esz = sd->elem_ptr ? (int64_t)sizeof(void *) : (d->size > 0 ? d->size : 1);
    /* validate the COMPLETE backing size before touching malloc: esz*n
     * itself, alloc_in's 16-byte alignment rounding, and the ObjHdr it
     * prepends. A huge n (e.g. 2^61) passes the n<0 check yet overflows
     * int64 in the product — wrapping to a small alloc the memset then
     * walks past */
    if (n > 0 && esz > INT64_MAX / n) return -1;
    total = esz * (n > 0 ? n : 1);
    if (total > INT64_MAX - 15 - (int64_t)sizeof(ObjHdr)) return -1;
    h = rt_alloc_own(sizeof *h);
    h->ptr = rt_alloc_own(total);
    memset(h->ptr, 0, (size_t)(esz * n));
    h->len = n;
    h->cap = n;
    h->heap = 1;
    h->base = h->ptr;
    return (int64_t)(uintptr_t)h;
}

/* ---------------- entry ---------------- */

int main(int argc, char **argv) {
    rt_init();
    /* select's uniform pick draws on rand() — seed per-process or every
     * run replays the same arm-pick sequence */
    srand((unsigned)(time(NULL) ^ oxl_pid()));
#ifdef _WIN32
    /* the CRT argv is ANSI-decoded — rebuild from the wide command
     * line so UTF-8 args spawned via CreateProcessW reach argv() */
    {
        int wargc = 0;
        LPWSTR *wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
        if (wargv) {
            char **u = xmalloc(((size_t)wargc + 1) * sizeof *u);
            for (int i = 0; i < wargc; i++) u[i] = w2u(wargv[i]);
            u[wargc] = NULL;
            LocalFree(wargv);
            argc = wargc;
            argv = u;
        }
    }
#endif
    rt_set_args(argc, argv);
    RtScope base;
    rt_scope_enter(&base);
    oxl_main();
    rt_scope_leave(&base);
    return 0;
}
