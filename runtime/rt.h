/* oxl runtime — public surface for generated code.
 * Implements the contracts in docs/semantics/{ownership,concurrency}.md:
 * ObjHdr checks, scope arenas, scope-contained traps, task executor,
 * unbuffered ownership-transfer channels.
 */
#pragma once
/* ---- platform compat: sync/thread veneer ----
 * One contract over two host APIs — POSIX maps to pthreads, Win32 to
 * SRWLOCK + CONDITION_VARIABLE (Vista+). Either side: mutexes take a
 * static initializer (OXL_MUTEX_INIT) or dynamic init/destroy; waits
 * release the mutex and reacquire on wake (spurious wakes allowed);
 * Win32 destroys are no-ops (SRW primitives hold no kernel resources).
 * oxl_thread_* keeps the POSIX `void *(*)(void *)` spawn shape; Win32
 * routes through _beginthreadex so spawned fns get proper CRT TLS. */
#ifdef _WIN32
/* leaner, less macro-polluting <windows.h>: no min()/max() function
 * macros (they'd eat any .oxl extern with that spelling), no COM/RPC/
 * multimedia headers the runtime never touches */
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <shellapi.h>
#include <wchar.h>
#include <process.h>
#include <io.h>
#include <fcntl.h>

typedef SRWLOCK oxl_mutex_t;
typedef CONDITION_VARIABLE oxl_cond_t;
typedef HANDLE oxl_thread_t;
typedef SOCKET oxl_sock_t;
#define OXL_MUTEX_INIT SRWLOCK_INIT
#define OXL_CV_INIT CONDITION_VARIABLE_INIT

static inline int oxl_mu_init(oxl_mutex_t *m, const void *attr) { (void)attr; InitializeSRWLock(m); return 0; }
static inline int oxl_mu_lock(oxl_mutex_t *m)   { AcquireSRWLockExclusive(m); return 0; }
static inline int oxl_mu_unlock(oxl_mutex_t *m) { ReleaseSRWLockExclusive(m); return 0; }
static inline int oxl_mu_destroy(oxl_mutex_t *m){ (void)m; return 0; }

static inline int oxl_cv_init(oxl_cond_t *c, const void *attr) { (void)attr; InitializeConditionVariable(c); return 0; }
static inline int oxl_cv_wait(oxl_cond_t *c, oxl_mutex_t *m)   { return SleepConditionVariableSRW(c, m, INFINITE, 0) ? 0 : (int)GetLastError(); }
static inline int oxl_cv_signal(oxl_cond_t *c)    { WakeConditionVariable(c); return 0; }
static inline int oxl_cv_broadcast(oxl_cond_t *c) { WakeAllConditionVariable(c); return 0; }
static inline int oxl_cv_destroy(oxl_cond_t *c)   { (void)c; return 0; }

typedef struct { void *(*fn)(void *); void *arg; } OxlWinStart;
static unsigned __stdcall oxl_win_thunk(void *p) {
    OxlWinStart *w = (OxlWinStart *)p;
    void *(*fn)(void *) = w->fn;
    void *arg = w->arg;
    free(w);
    fn(arg);
    return 0;
}
static inline int oxl_thread_spawn(oxl_thread_t *t, const void *attr,
                                   void *(*fn)(void *), void *arg) {
    (void)attr;
    OxlWinStart *w = (OxlWinStart *)malloc(sizeof *w);
    if (!w) return -1;
    w->fn = fn;
    w->arg = arg;
    uintptr_t h = _beginthreadex(NULL, 0, oxl_win_thunk, w, 0, NULL);
    if (!h) { free(w); return -1; }
    *t = (HANDLE)h;
    return 0;
}
static inline int oxl_thread_detach(oxl_thread_t t) { CloseHandle(t); return 0; }
static inline void oxl_thread_exit(void *r) { (void)r; _endthreadex(0); }

static inline long oxl_pid(void) { return (long)_getpid(); }

#else /* POSIX */
#include <pthread.h>
#include <unistd.h>

typedef pthread_mutex_t oxl_mutex_t;
typedef pthread_cond_t oxl_cond_t;
typedef pthread_t oxl_thread_t;
typedef int oxl_sock_t;
#define OXL_MUTEX_INIT PTHREAD_MUTEX_INITIALIZER
#define OXL_CV_INIT PTHREAD_COND_INITIALIZER
#define oxl_mu_init pthread_mutex_init
#define oxl_mu_lock pthread_mutex_lock
#define oxl_mu_unlock pthread_mutex_unlock
#define oxl_mu_destroy pthread_mutex_destroy
#define oxl_cv_init pthread_cond_init
#define oxl_cv_wait pthread_cond_wait
#define oxl_cv_signal pthread_cond_signal
#define oxl_cv_broadcast pthread_cond_broadcast
#define oxl_cv_destroy pthread_cond_destroy
#define oxl_thread_spawn pthread_create
#define oxl_thread_detach pthread_detach
#define oxl_thread_exit pthread_exit

static inline long oxl_pid(void) { return (long)getpid(); }
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *p;
    int64_t n;
} OxlStr;

typedef struct RtScope RtScope;
/* Placement invariant: objects carrying an ObjHdr never relocate —
 * rt_alloc_own returns a stable address valid until the death path
 * (rt_free, drop_elem teardown, scope close, or process exit). FFI
 * consumers may borrow that address for the call's duration only;
 * checked retention is the parked `pin` primitive. */
typedef struct ObjHdr {
    uint32_t gen;
    uint8_t borrow; /* advisory last-seen mode — the borrow
                           * rules themselves are per-task lists on
                           * RtTask (rt_borrow_* in rt.c) */
    uint8_t arena;
    uint8_t poisoned;
    uint8_t _pad;
    /* heap-fallback tracking: non-own blocks that miss the arena are
     * still scope-lived — chained on the scope's `heap` list and freed
     * at join. hscope links back for rt_free's unlink. */
    RtScope *hscope;
    struct ObjHdr *hnext;
} ObjHdr;

/* --- frames & tasks ---
 * Suspendable fns compile to a heap frame (params + live locals +
 * resume counter) and a poll driver. Tasks carry a frame, not a stack;
 * the executor calls poll until it returns != PENDING. */
typedef struct RtTask RtTask;
typedef struct RtFrame {
    struct RtScope *cur_scope; /* innermost live scope at last suspend */
    int state;                 /* resume counter: 0 = entry */
    /* owned inner frame of an inline susp call (plain call child or
       susp-vtab descriptor make) — emitted code keeps it NULL outside
       a live suspension; task_release_frame frees whatever is still
       linked when the task settles without re-entering the poll
       (cancel-while-parked, trap, RT_CANCEL exit) */
    struct RtFrame *child;
} RtFrame;
typedef int (*RtPoll)(RtFrame *, RtTask *);
/* suspendable-vtable call descriptor: a susp iface method's vtab slot
 * points at one of these instead of a callable thunk. `make` builds a
 * fresh child frame from (erased data ptr, iface-declared args),
 * `poll` drives it, and `res_off` is the byte offset of the result
 * inside the child frame (0 for void rets). */
typedef struct { RtPoll poll; void *make; size_t res_off; } RtSuspDesc;
#define RT_READY 0   /* poll result: fn returned (result slot set) */
#define RT_PENDING 1 /* suspended; the waker re-enqueues the task */
#define RT_CANCEL 2  /* observed scope cancel at a suspend point */

/* --- scopes & tasks (concurrency.md) ---
 * Executor: fixed worker pool driving frame tasks on a shared MPMC
 * queue; blocking FFI still gets thread-per-task. Scopes join by
 * pending-task count — join is itself a suspend point for frames. */
struct RtScope {
    volatile int pending;
    volatile int trapped;
    volatile int cancel;
    int64_t err;
    struct RtScope *parent;
    oxl_mutex_t mu;
    oxl_cond_t cv;
    RtTask *join_task; /* frame suspended at join, if any */
    RtTask *parked;    /* tasks suspended inside this scope (pnext chain) */
    /* inner scopes live in the owning task's frame — if the owner dies
     * mid-block (trap/cancel) the scope is orphaned: the last child to
     * settle runs the teardown join_scope would have, then releases
     * the frame */
    RtTask *owner;
    volatile int orphan;
    /* descendants: a scope entered while this is tls_scope links into
     * `children` so a trap can cancel+wake the whole subtree — tasks
     * parked in nested scopes aren't on the trapping task's ancestor
     * chain. `dead` marks a scope whose teardown already committed;
     * trap walks skip it (its mu may be destroyed any moment). */
    struct RtScope *children;
    struct RtScope *sib;    /* next sibling in parent->children */
    struct RtScope *wnext;  /* scratch wake-list link, owned by rt_trap */
    /* heap scope (rt_scope_new): the struct is a bump allocation in the
     * enclosing scope's arena, so the enclosing scope must outlive it.
     * Creation takes a pending hold on that owner; teardown drops it —
     * the owner can only free the arena once every heap scope inside it
     * has torn down. NULL for frame-inline scopes (their memory is the
     * frame's, kept by the task's own holds). */
    struct RtScope *arena_owner;
    volatile int dead;
    /* implicit per-iteration scope (WI-0050): task creation walks
     * past these markers so an async task is owned by the first
     * explicit/task scope instead of deadlocking the iteration-end
     * join. Explicit `scope {}` blocks keep the bit clear. */
    volatile int implicit;
    /* scope-owned channels: `chan own T` registers here via
     * rt_mkchan_scoped; teardown marks each closed, wakes its waiters,
     * and drops every buffered payload through the chan's drop_elem.
     * The chan struct itself is NOT freed (foreign waiters may still
     * resume on it — matching today's never-freed chan objects) */
    struct RtChan *chans;
    /* arena: bump allocator freed on leave */
    char *arena_buf;
    int64_t arena_off, arena_cap;
    ObjHdr *heap;      /* non-own blocks that missed the arena (freed at join) */
    struct RtCapEntry *caps; /* strcat capacity entries registered to
                              * this scope — unlinked from the global
                              * table at teardown so a stale entry can
                              * never alias recycled arena memory */
};

/* the calling thread's innermost scope — frame drivers save/restore it
 * around poll() so interleaved tasks on one worker keep their own chain */
extern _Thread_local RtScope *tls_scope;

/* opaque size for emitters that can't see RtScope's layout (the LLVM
 * lane allocates scope storage as raw bytes in the entry block) */
int64_t rt_scope_sizeof(void);
void rt_scope_enter(RtScope *s);
void rt_scope_enter_iter(RtScope *s); /* implicit per-iteration scope */
void rt_scope_leave(RtScope *s);
int rt_scope_try(RtScope *s); /* join; return trap code without propagating */
int rt_scope_join_poll(RtScope *s, RtTask *t); /* frame join: READY/PENDING */
void rt_scope_join_wait(RtScope *s);
int rt_scope_finish(RtScope *s);              /* post-join teardown -> err */
void rt_scope_close_chans(RtScope *s);        /* early resource close: ret drains only */
void rt_scope_propagate(RtScope *p, int64_t err); /* trap err -> parent (or abort) */
void rt_sigpipe_ignore(void);                 /* SIGPIPE -> SIG_IGN (server write path) */
void *rt_scope_new(void);                     /* heap scope: opaque size for lib code */
int64_t rt_scope_join_free(void *s);          /* try-join + free: swallow trap code */
void rt_spawn(void *(*fn)(void *), void *arg);   /* fn task (non-susp fns) */
void rt_spawnb(void *(*fn)(void *), void *arg);  /* blocking pool (FFI) */
RtFrame *rt_task_new(RtPoll poll, int64_t bytes); /* one alloc: task+frame */
RtFrame *rt_task_new_in(void *scope, RtPoll poll, int64_t bytes); /* named-scope bind */
void rt_spawn_task(RtFrame *fr);                  /* enqueue frame task in scope */
void rt_spawnb_task(RtFrame *fr);                 /* frame task, blocking pool */
int rt_run_root(RtFrame *fr);                     /* drive a task to completion */
void rt_task_wake(RtTask *t);                    /* re-enqueue a suspended task */
int rt_cancelled(void);
int rt_is_root(void);              /* the rt_run_root-entered task mark */
void *rt_scope_current(void);      /* caller-visible scope handle (`curscope()`) */
void *rt_scope_lexical_current(void); /* internal live lexical scope cursor */
void *rt_scope_named(void);        /* mkscope(): named child scope handle */
int64_t rt_scope_join_named(void *s); /* blocking join (non-frame ctx) */
int64_t rt_scope_finish_named(void *s); /* join teardown after READY */
/* sjoin emits rt_scope_join_poll + rt_scope_finish_named at the resume label */
void rt_scope_cancel(void *s);     /* scancel(): cancel a named scope subtree */
int64_t rt_task_data(RtTask *t);                 /* delivered channel value */
void rt_trap(int64_t code);

/* --- defer: runtime registration stack, per task ---
 * `defer f(x)` pushes {thunk, captured env} at statement execution; fn
 * exits drain down to their entry mark (LIFO). The stack lives on the
 * task so entries survive suspends; trap/cancel unwinds drain whatever
 * remains before the task settles. */
typedef struct RtDefer {
    void (*fp)(void *);
    void *env;
    struct RtDefer *next;
} RtDefer;
RtDefer *rt_defer_mark(void);
void rt_defer_push(void (*fp)(void *), void *env);
void rt_defer_drain_to(RtDefer *mark);

/* --- Shared<T>: atomic word cell for cross-scope sharing --- */
typedef struct {
    volatile int64_t val;
    volatile int32_t writer; /* 1 while a writer holds it */
} RtShared;
RtShared *rt_mkshared(int64_t v);
int64_t rt_sget(RtShared *s);
void rt_sset(RtShared *s, int64_t v);
int64_t rt_scas(RtShared *s, int64_t expected, int64_t v); /* CAS → old */
int64_t rt_sadd(RtShared *s, int64_t delta);               /* fetch+add → old */
RtShared *rt_latch_alloc(void);                                /* pooled close-latch cell */
void rt_latch_free(RtShared *s);                               /* return a closed latch to the pool */
int64_t rt_now(void);          /* unix seconds */
int64_t rt_now_ms(void);       /* unix ms */
void rt_usleep(int64_t usecs);

/* --- allocation & ownership checks (ownership.md) --- */
void *rt_alloc(int64_t size);       /* scope arena if inside scope, else heap */
void *rt_alloc_own(int64_t size);   /* always heap (escaping data) */
void *rt_alloc_taskarg(int64_t size); /* spawn arg record in the selected task-owner scope */
void rt_borrow_read(void *obj);
void rt_borrow_mut(void *obj);
void rt_unborrow(void *obj);
void rt_free(void *obj);

/* --- channels ---
 * Two surfaces on one chan: blocking rt_send/rt_recv for thread tasks,
 * *_poll variants for frame tasks (READY = completed; PENDING = the
 * task was parked on the chan's wait queue and will be re-enqueued). */
typedef struct RtChan RtChan;
RtChan *rt_mkchan(int64_t cap);
/* `chan own T` + scope-targeted chans: drop_elem reclaims one buffered
 * payload (codegen's per-T thunk); owner scope teardown closes + drains
 * via rt_chan_teardown */
RtChan *rt_mkchan_scoped(void *owner_scope, int64_t cap, void (*drop_elem)(int64_t));
int rt_try_send(RtChan *ch, int64_t v);  /* nonblocking: 1 moved, 0 full/closed */
void rt_chan_teardown(RtChan *ch);       /* close + wake + drop queued payloads */
void rt_send(RtChan *ch, int64_t v);
int64_t rt_recv(RtChan *ch);
int rt_send_poll(RtChan *ch, int64_t v, RtTask *t);
int rt_recv_poll(RtChan *ch, RtTask *t);
void rt_close(RtChan *ch);
int rt_sleep_poll(int64_t secs, RtTask *t);
int rt_msleep_poll(int64_t ms, RtTask *t);   /* ms-granularity suspend */

/* --- select: park on N chans at once; first ready arm wins ---
 * sel_arm values: 0..n-1 = chan slot, RT_SEL_TMO = timeout, RT_SEL_ELSE */
#define RT_SEL_TMO (-2)
#define RT_SEL_ELSE (-3)
int rt_select_poll(RtChan **chs, int n, int64_t tmo_ms, int has_else, RtTask *t);
int64_t rt_select_arm(RtTask *t); /* cleanup parked waiters; returns arm */

/* --- runtime type descriptors (R1) ---
 * codegen always emits `const RtTypeDesc o_desc_tab[]` +
 * `o_desc_tab_n` — a `{0}` stub row when no tdesc/type_of/value_of
 * fold ran (rt.c explains why a weak stub cannot work). kind values are the frozen
 * order: INT FLOAT BOOL STR BYTE SLICE MAP STRUCT PTR CHAN IFACE FN
 * ERR ENUM VOID (MAP is reserved — no Ty produces it). `v_base`
 * extends the record for rt_desc_v_base: the codegen-pinned offsetof
 * of an enum's union blob (-1 elsewhere). */
typedef struct {
    const char *name;
    int64_t off;
    int64_t td;
    const char *tag;
    int64_t ptr;
} RtFieldDesc;
typedef struct {
    const char *name;
    int64_t nfields;
    const RtFieldDesc *fields;
} RtVariantDesc;
typedef struct {
    const char *name;
    uint8_t kind;
    int64_t size;
    int64_t align;
    int64_t nfields;
    const RtFieldDesc *fields;
    int64_t elem;
    int64_t elem_ptr;
    int64_t nvars;
    const RtVariantDesc *vars;
    int64_t v_base;
} RtTypeDesc;
extern const RtTypeDesc o_desc_tab[];
extern const int64_t o_desc_tab_n;

/* field reads — C loads interpreting `addr` per the desc's kind */
int64_t rt_field_i64(int64_t addr);      /* INT + ERR lane (8B) */
int64_t rt_field_i32(int64_t addr);      /* BOOL + enum tag lane (C int) */
int64_t rt_field_u8(int64_t addr);       /* BYTE lane */
double  rt_field_f64(int64_t addr);
int64_t rt_field_f64bits(int64_t addr);       /* IEEE-754 bits of the f64 lane */
int64_t rt_f64bits(double v);                 /* same pun, by value — compile-time helpers can't mint an addr */
OxlStr  rt_field_str(int64_t addr);      /* borrow — same lifetime as v */
OxlStr  rt_field_cstr(int64_t addr);     /* PTR lane — rt_str over char* */
int64_t rt_field_ptr(int64_t addr);      /* the pointer stored in the slot */
/* field writes — the decode lane */
void rt_field_set_i64(int64_t addr, int64_t v);
void rt_field_set_i32(int64_t addr, int64_t v);
void rt_field_set_u8(int64_t addr, int64_t v);
void rt_field_set_f64(int64_t addr, double v);
void    rt_field_set_f64bits(int64_t addr, int64_t v);
void rt_field_set_str(int64_t addr, OxlStr v); /* caller passes rt_str_own backing */
void rt_field_set_ptr(int64_t addr, int64_t v);
void rt_field_set_slice(int64_t addr, int64_t hdr); /* copies the RtSlice header at hdr */
/* descriptor accessors — every index arg bounds-checked; sentinels
 * are -1 for ints and "" for strs (rt_desc_count() -> 0 on the stub
 * table, so every td arg below oobs) */
int64_t rt_desc_count(void);
OxlStr  rt_desc_name(int64_t td);
int64_t rt_desc_kind(int64_t td);
int64_t rt_desc_size(int64_t td);
int64_t rt_desc_align(int64_t td);
int64_t rt_desc_nfields(int64_t td);
int64_t rt_desc_elem(int64_t td);        /* -1 when absent */
int64_t rt_desc_elem_ptr(int64_t td);    /* 1 when the elem SLOT is a ptr ([]own T) */
int64_t rt_desc_nvars(int64_t td);
OxlStr  rt_desc_v_name(int64_t td, int64_t i);
int64_t rt_desc_v_nfields(int64_t td, int64_t vi);
OxlStr  rt_desc_v_f_name(int64_t td, int64_t vi, int64_t fi); /* fN synthesized names */
int64_t rt_desc_v_f_td(int64_t td, int64_t vi, int64_t fi);
int64_t rt_desc_v_f_off(int64_t td, int64_t vi, int64_t fi);
int64_t rt_desc_v_f_ptr(int64_t td, int64_t vi, int64_t fi);
int64_t rt_desc_v_base(int64_t td);      /* codegen-pinned union-blob offsetof */
void    rt_desc_zero_payload(int64_t td, int64_t addr); /* enum re-tag scrub — memset [addr+v_base, addr+size) */
OxlStr  rt_desc_f_sname(int64_t td, int64_t i);
int64_t rt_desc_f_off(int64_t td, int64_t i);
int64_t rt_desc_f_td(int64_t td, int64_t i);
OxlStr  rt_desc_f_tag(int64_t td, int64_t i);  /* "" when absent */
int64_t rt_desc_f_ptr(int64_t td, int64_t i);  /* 1: slot is a ptr */
int64_t rt_desc_alloc(int64_t td);       /* zeroed pointee mint — rt_alloc_own */
int64_t rt_desc_alloc_slice(int64_t std, int64_t n); /* live RtSlice header + own backing — arg is the SLICE descriptor (elem stride derives from elem_ptr) */

/* --- slices: {ptr,len,cap,heap,base} fat header, erased element type ---
 * borrow-slice backing comes from rt_alloc (scope arena when inside a
 * scope) and dies with the scope; `heap` marks backings that must
 * outlive scopes (own slices) — views inherit it and growth preserves
 * it, so an own slice never follows a freed arena pointer. `base` is
 * the rt_alloc_own block the backing began at — views keep it while
 * ptr advances, so freeing an own slice (rt_slice_free, drop_elem)
 * reaches the block start instead of a resliced interior pointer. It
 * is NULL when the backing isn't an rt_own block (arena slices,
 * xmalloc'd results) — rt_slice_free only frees rt blocks. */
typedef struct {
    void *ptr;
    int64_t len;
    int64_t cap;
    int64_t heap;
    void *base;
} RtSlice;
RtSlice rt_mkslice(int64_t n, int64_t esz);            /* len==cap==n, zeroed */
RtSlice rt_slice_push(RtSlice s, int64_t esz, void *v); /* grow + append */
RtSlice *rt_slice_own(RtSlice s, int64_t esz);          /* deep-copy to heap: own []T */
RtSlice *rt_slice_ownp(RtSlice *s, int64_t esz);        /* rt_slice_own with pointer arg (native lane) */
RtSlice rt_slice_pushp(RtSlice *s, int64_t esz, void *v); /* rt_slice_push with pointer arg (native lane) */
void rt_slice_free(RtSlice *s);                         /* free base+box of an own []T */

/* --- function values (B4): {env, fnptr} fat pair. The callee
 * signature is always (void* env, args...) — named fns get a
 * zero-env wrapper so every call goes through the same shape */
typedef struct {
    void *env;
    void *fp;
} RtFnv;

/* --- interface values (D3): {data, vtable} fat pair.
 * vtab[i] is the fn ptr for the interface's i-th method; its signature
 * is always (void* data, args...) so any impl slots in uniformly */
typedef struct {
    void *data;
    void **vtab;
} RtIface;

/* --- misc builtins --- */
void rt_sleep(int64_t secs);
void rt_msleep(int64_t ms);               /* blocking ms sleep, cancel-aware */
OxlStr rt_str_lit(const char *s);
OxlStr rt_strcat(OxlStr a, OxlStr b);
int rt_streq(OxlStr a, OxlStr b);
OxlStr rt_itoa(int64_t v);
OxlStr rt_str(const char *s);
OxlStr rt_str_own(OxlStr s); /* deep-copy backing into own heap (escaping captures) */
void rt_str_free(OxlStr s);     /* release an rt_str_own copy's backing */
OxlStr rt_str_scope(OxlStr s); /* copy backing into scope-lived storage (gui read replies) */
int64_t rt_chan_is_closed(RtChan *ch); /* closed-state probe under ch->mu */
void rt_print_str(OxlStr s);
void rt_print_i64(int64_t v);
void rt_println_str(OxlStr s);
void rt_println_i64(int64_t v);
void rt_print_f64(double v);
void rt_println_f64(double v);
const char *rt_cstr(OxlStr s);

/* args + strings + byte buffers (stdlib wave-1 surface) */
void rt_set_args(int argc, char **argv);
int64_t rt_argc(void);
OxlStr rt_argv(int64_t i);
int64_t rt_len(OxlStr s);
int64_t rt_byteat(OxlStr s, int64_t i);
OxlStr rt_substr(OxlStr s, int64_t a, int64_t b);
int64_t rt_find(OxlStr s, OxlStr sub);
int64_t rt_atoi(OxlStr s);
double rt_atof(OxlStr s);
OxlStr rt_ftoa(double v);
OxlStr rt_ftoa_p(double v, int64_t prec);
void *rt_mkbuf(int64_t size);
RtSlice rt_bytes_str(OxlStr s);        /* arena copy -> []byte      */
OxlStr  rt_str_bytes(RtSlice b);       /* zero-copy view -> str     */
int64_t rt_err_new(OxlStr msg);        /* interned -> stable code   */
int64_t rt_err_wrap(OxlStr msg, int64_t cause); /* distinct entry, cause chain */
int64_t rt_err_cause(int64_t code);    /* 0 at chain end            */
OxlStr  rt_err_msg(int64_t code);      /* "" for unknown/0          */
/* R3 typed payloads — RtErrEnt extends with {td, pdata}: a box IS an
 * err end to end (chains through wrap/unwrap/is untouched). pdata is
 * always a pointer — codegen heap-copies by-value payloads into an
 * own-lane sizeof(T) block; `own T` args move their handle in.
 * rt_err_as walks the cause chain for the first box whose td matches
 * exactly (no implementability walk), copies the payload into the
 * caller's slot — mv=1 writes the handle itself for `own`-bound outs —
 * and clears the slot: a box answers exactly once. */
int64_t rt_err_box(int64_t td, int64_t pdata);
int64_t rt_err_as(int64_t code, int64_t td, int64_t addr, int64_t mv);
OxlStr rt_bufstr(void *buf, int64_t n);
void rt_poke8(void *buf, int64_t off, int64_t v);
void rt_poke16(void *buf, int64_t off, int64_t v);
void rt_poke32(void *buf, int64_t off, int64_t v);
void rt_init(void);                                    /* proc init (WinSock); main() calls it */
int64_t rt_file_readable(const char *path);            /* open+close probe */
RtSlice rt_lsdir(OxlStr path);
int64_t rt_isdir(OxlStr path);
int64_t rt_isfile(OxlStr path);
int64_t rt_isfilex(OxlStr path);
int64_t rt_islnk(OxlStr path);
int64_t rt_strlen(const char *s);                         /* strlen, name-safe */
#ifdef OXL_NET
int64_t rt_sock_open(int64_t domain, int64_t ty, int64_t proto); /* socket() */
int64_t rt_sock_listen(int64_t fd, int64_t backlog);             /* listen() */
int64_t rt_sock_accept(int64_t fd);                            /* accept() */
int64_t rt_sock_read(int64_t fd, RtSlice b);  /* read | recv, portable, -errno */
int64_t rt_sock_write(int64_t fd, RtSlice b); /* write | send, -errno */
int64_t rt_sock_port(int64_t fd);              /* getsockname -> bound port */
int64_t rt_sock_close(int64_t fd);                       /* close | closesocket */
int64_t rt_sock_poll(int64_t fd, int64_t tmo_ms); /* 1 readable, 0 timeout, -errno */
int64_t rt_set_rcvtimo(int64_t fd, int64_t secs);      /* SO_RCVTIMEO, portable */
int64_t rt_set_rcvtimo_ms(int64_t fd, int64_t ms);
int64_t rt_set_sndtimo(int64_t fd, int64_t secs);      /* SO_SNDTIMEO, portable */
int64_t rt_set_reuseaddr(int64_t fd);                  /* SO_REUSEADDR, portable */
int64_t rt_bind_any(int64_t fd, int64_t port);         /* bind INADDR_ANY, portable */
int64_t rt_sock_connect_ipv4(int64_t fd, int64_t ip_h32, int64_t port, int64_t tmo_ms); /* timed IPv4 dial */
int64_t rt_lookup_ipv4(OxlStr host);    /* getaddrinfo h32 — blocking, dedicated thread */
RtShared *rt_lookup_start(OxlStr host); /* detached-thread lookup — cell posts the result */
void rt_lookup_release(RtShared *s);    /* caller's ref out; last ref frees the handle */
int64_t rt_sock_unix_bind(int64_t fd, OxlStr path);              /* unlink + AF_UNIX bind, 0/err */
int64_t rt_sock_unix_connect(int64_t fd, OxlStr path, int64_t tmo_ms); /* timed AF_UNIX dial, -errno */
int64_t rt_sock_unix_unlink(OxlStr path);                          /* remove node iff socket, 0/err */
int64_t rt_sock_sendto(int64_t fd, RtSlice b, int64_t ip_h32, int64_t port); /* sendto, -errno */
int64_t rt_sock_recvfrom(int64_t fd, RtSlice b, RtSlice addr_out);         /* recvfrom + peer capture */
int64_t rt_sock_udp_connect(int64_t fd, int64_t ip_h32, int64_t port);     /* UDP default peer */
int64_t rt_sock_name(int64_t fd, RtSlice addr_out);   /* getsockname -> 6B addr scratch */
int64_t rt_sock_peer(int64_t fd, RtSlice addr_out);   /* getpeername -> 6B addr scratch */
int64_t rt_sock_err_class(int64_t code);              /* 1 timeout, 2 truncated, 0 other */
int64_t rt_htons(int64_t v);
int64_t rt_htonl(int64_t v);
#endif /* OXL_NET */
OxlStr rt_getenv(OxlStr name);
RtSlice rt_environ(void);             /* env pairs: elements are OxlStr[2] (name,value) */
int64_t rt_stat(OxlStr path, RtSlice *out); /* out[0..3]: size,mtime_ns,mode,is_dir; 0 or -errno */
int64_t rt_fexists(OxlStr path);
OxlStr rt_fullpath(OxlStr path);
OxlStr rt_exepath(void); /* canonical path of the running binary ("" on failure) */
int64_t rt_open_read(OxlStr path);     /* fd or -1                  */
int64_t rt_open_write(OxlStr path);    /* create|trunc, fd or -1    */
int64_t rt_fd_read(int64_t fd, RtSlice b);   /* n or -errno        */
int64_t rt_fd_write(int64_t fd, RtSlice b);  /* n or -errno        */
int64_t rt_fd_close(int64_t fd);   /* 0 or -errno              */
int64_t rt_isatty(int64_t fd);                     /* 1/0                     */
int64_t rt_term_size(int64_t fd);                  /* (w<<32)|h or -errno     */
int64_t rt_term_raw(int64_t fd);                   /* opaque handle or -errno */
int64_t rt_term_restore(int64_t fd, int64_t h);    /* 0 or -errno             */
int64_t rt_term_suspend(int64_t fd);  /* tty to shell + SIGTSTP self; -ENOTSUP win */
int64_t rt_term_resume(int64_t fd);   /* reclaim tty pgrp post-SIGCONT        */
int64_t rt_signal_arm(OxlStr name);    /* install flag handler, 0 or -errno */
int64_t rt_signal_disarm(OxlStr name); /* restore default, 0 or -errno       */
int64_t rt_signal_take(OxlStr name);   /* 1 pending+clear, 0, or -errno      */
int64_t rt_signal_raise(OxlStr name);  /* raise(3) self-delivery; -ENOTSUP win */
int64_t rt_remove(OxlStr path);      /* unlink, 0 or -errno      */
OxlStr  rt_errstr(int64_t code);      /* strerror text             */
int64_t rt_mkdir(OxlStr path);       /* mkdir 0777, 0 or -errno/GetLastError */
int64_t rt_rmdir(OxlStr path);       /* empty-dir remove, 0 or -errno/GLE    */
int64_t rt_rename(OxlStr a, OxlStr b); /* replace+cross-volume, 0 or -errno/GLE */
int64_t rt_chmod(OxlStr path, int64_t mode); /* chmod(2) mode&0777; Windows honors owner-write only */
int64_t rt_open_write_mode(OxlStr path, int64_t mode, OxlStr src); /* O_EXCL create under (mode|0200)&0777 (POSIX; Windows born owner-only) + src EFS attr, fd or -errno */
int64_t rt_clone_attrs(int64_t sfd, int64_t dfd); /* clone src fd's owner+mode (POSIX) / owner+DACL+attrs (Windows) onto dst fd */
/* argv/env are []str; argv[0]=program (PATH search), env="K=V" overrides
 * merged onto the inherited env (empty = inherit). Return: >=0 child exit
 * status (128+sig when signaled), <0 negative errno/GLE for spawn/pipe/
 * wait failure — a nonzero child exit is a status, never an error. */
int64_t rt_proc_run(RtSlice argv, RtSlice env);
int64_t rt_proc_output(RtSlice argv, RtSlice env, RtSlice *out, RtSlice *errb);
int64_t rt_str_cmp(OxlStr a, OxlStr b);      /* byte-lex order for str < str */
int64_t rt_is_windows(void);                  /* 1 under _WIN32              */
OxlStr  rt_host_arch(void);                   /* "x86_64" | "aarch64" | ...  */
OxlStr  rt_timestr(void);                     /* "YYYY-MM-DD HH:MM:SS" local */
double  rt_m_sqrt(double);
double  rt_m_pow(double, double);
double  rt_m_exp(double);
double  rt_m_log(double);
double  rt_m_log10(double);
double  rt_m_log2(double);
double  rt_m_floor(double);
double  rt_m_ceil(double);
double  rt_m_trunc(double);
double  rt_m_round(double);
double  rt_m_fmod(double, double);
double  rt_m_fabs(double);
double  rt_m_hypot(double, double);
double  rt_m_sin(double);
double  rt_m_cos(double);
double  rt_m_tan(double);
double  rt_m_asin(double);
double  rt_m_acos(double);
double  rt_m_atan(double);
double  rt_m_atan2(double, double);
double  rt_m_nan(void);
double  rt_m_inf(int64_t);
int64_t rt_m_isnan(double);
int64_t rt_m_isinf(double);
int64_t rt_m_signbit(double);
int64_t rt_csrand(RtSlice b);   /* crypto fill — 0 or -errno/GLE; -DOXL_CRYPTO */
OxlStr rt_readfile(OxlStr path);
int64_t rt_writefile(OxlStr path, OxlStr data);
void rt_exit(int64_t code);

/* sqlite3 shims — out-param (T**) FFI needs these until the type
 * system gains address-of; direct calls (strlen etc.) use `extern` */
void *rt_sqlite_open(const char *path);
int64_t rt_sqlite_exec(void *db, const char *sql);
int64_t rt_sqlite_exec_bind(void *db, const char *sql, OxlStr param); /* bind ?1 */
OxlStr rt_sqlite_query(void *db, const char *sql);
void rt_sqlite_close(void *db);
/* cursor lane for database/sql's descriptor-driven scan: prepare hands
 * back a sqlite3_stmt* (NULL on error), step reports 1 row / 0 done /
 * <0 negated sqlite rc, reset rewinds for a second pass, finalize
 * releases */
void *rt_sqlite_prepare(void *db, const char *sql);
int64_t rt_sqlite_step(void *st);
int64_t rt_sqlite_reset(void *st);
int64_t rt_sqlite_readonly(void *st);
int64_t rt_sqlite_cols(void *st);
int64_t rt_sqlite_col_type(void *st, int64_t i); /* SQLITE_INTEGER..NULL */
int64_t rt_sqlite_col_int(void *st, int64_t i);
double rt_sqlite_col_f64(void *st, int64_t i);
OxlStr rt_sqlite_col_text(void *st, int64_t i); /* scope-copied — step invalidates */
OxlStr rt_sqlite_col_name(void *st, int64_t i); /* scope-copied column name */
OxlStr rt_sqlite_col_decl(void *st, int64_t i); /* scope-copied decltype; "" for expressions */
void rt_sqlite_finalize(void *st);
OxlStr rt_sqlite_errstr(void *db); /* scope-copied last-error text */
OxlStr rt_sqlite_errstr_rc(int64_t rc); /* scope-copied text for a raw sqlite rc */

/* entry: generated code provides oxl_main() */
void oxl_main(void);

/* susp-poll lane support: poll drivers save/restore tls_scope across
 * invocations through this setter (the native lane cannot emit a TLS
 * load/store). Frame-inline RtScope storage needs a compile-time bound
 * — rt_scope_sizeof() is runtime; emitted code sizes sc fields by this. */
void rt_scope_set(void *s);
void *rt_scope_alloc_current(void);   /* allocation cursor (usually == current scope) */
void rt_scope_alloc_set(void *s);    /* ret-operand allocation redirect */
void rt_scope_alloc_redirect(void *s); /* compose nested ret redirects: outer ancestor wins */
void *rt_scope_parent(void *s);      /* entered parent link — ret-operand redirect target */
#define RT_SCOPE_MAX 512
