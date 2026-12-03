// rt-browser.mjs — browser flavor of the JS-target env shims.
// Contract per docs/specs/2026-11-10-web-target: the same names as
// rt-node.mjs, each returning err where the contract permits an err
// and trapping where it does not — never unbound. The DOM backend
// does not route through this file; it registers its own externs.

let S = null
const dec = new TextDecoder()

const s_of_js = (js) => S.rt_str(js)
const js_of_s = (s) => S.rt_str_cstr(s)
const empty_slice = () => ({ a: [], off: 0, len: 0, cap: 0 })
// rt_trap_native: full scope-marking machinery inside the scheduler,
// the checked __oxl_trap sentinel outside it (stub/test contexts)
const trap21 = () => S.rt_trap_native(21n)

export function install(api) {
  S = api
  const env = api.env
  const F = api.F

  // console-backed writer (lossy decode — documented divergence),
  // line-buffered so partial writes aren't split one line per call
  const wbuf = { 1: '', 2: '' }
  env.write = (fd, u8, off, len) => {
    wbuf[fd] = (wbuf[fd] || '') + dec.decode(u8.subarray(off, off + len))
    let i
    while ((i = wbuf[fd].indexOf('\n')) >= 0) {
      const line = wbuf[fd].slice(0, i)
      wbuf[fd] = wbuf[fd].slice(i + 1)
      if (fd === 2) console.error(line)
      else console.log(line)
    }
  }
  env.argv = [] // no argv: argv(0) reads as empty
  env.setExitCode = () => {}
  env.exitCodeOf = () => 0n
  env.exit = () => {} // no process exit

  const I = {
    rt_getenv: () => s_of_js(''),
    rt_environ: () => empty_slice(),
    rt_stat: () => -38n, // ENOSYS — no fs in the browser lane
    rt_exepath: () => s_of_js(''),
    rt_exit: () => {},
    rt_is_windows: () => 0n,
    rt_sigpipe_ignore: () => 0n,
    rt_errstr: (code) => s_of_js(`error ${code}`),
    rt_fexists: () => 0n,
    rt_isdir: () => 0n,
    rt_isfile: () => 0n,
    rt_isfilex: () => 0n,
    rt_islnk: () => 0n,
    rt_fullpath: (p) => s_of_js(js_of_s(p)),
    rt_readfile: () => ({ u8: new Uint8Array(0), off: 0, len: 0 }),
    rt_writefile: () => -22n, // EINVAL — err contract
    rt_open_read: () => -22n,
    rt_open_write: () => -22n,
    rt_open_write_mode: () => -22n,
    rt_fd_read: () => -22n,
    rt_fd_write: () => -22n,
    rt_fd_close: () => 0n,
    rt_isatty: () => 0n,
    rt_term_size: () => -25n, // ENOTTY
    rt_term_raw: () => -38n, // ENOSYS
    rt_term_restore: () => -38n,
    rt_term_suspend: () => -38n,
    rt_term_resume: () => -38n,
    rt_signal_arm: () => -38n,
    rt_signal_disarm: () => -38n,
    rt_signal_take: () => -38n,
    rt_signal_raise: () => -38n,
    rt_remove: () => -22n,
    rt_mkdir: () => -22n,
    rt_rmdir: () => -22n,
    rt_rename: () => -22n,
    rt_chmod: () => -22n,
    rt_clone_attrs: () => -22n,
    rt_lsdir: () => empty_slice(),
    rt_file_readable: () => 0n,
    // UTF-8 byte length, matching rt.c's rt_strlen — s.length counts
    // UTF-16 code units and diverges on any non-ASCII or astral char
    rt_strlen: (s) => BigInt(typeof s === 'string' ? new TextEncoder().encode(s).length : 0),
    // WebCrypto fill — chunked under the 65,536-byte getRandomValues
    // quota; the err contract carries a failure as -EIO like rt.c
    rt_csrand: (b) => {
      try {
        for (let i = 0; i < b.len; i += 65536)
          crypto.getRandomValues(b.a.subarray(b.off + i, b.off + Math.min(i + 65536, b.len)))
        return 0n
      } catch (e) {
        return -5n
      }
    },
    // blocking-capable surfaces with no browser equivalent — trap
    rt_proc_run: trap21,
    rt_proc_output: trap21,
    rt_sock_open: trap21,
    rt_sock_listen: trap21,
    rt_sock_accept: trap21,
    rt_sock_close: trap21,
    rt_sock_read: trap21,
    rt_sock_write: trap21,
    rt_sock_port: trap21,
    rt_sock_poll: trap21,
    rt_sock_connect_ipv4: trap21,
    rt_sock_unix_bind: trap21,
    rt_sock_unix_connect: trap21,
    rt_sock_unix_unlink: trap21,
    rt_sock_sendto: trap21,
    rt_sock_recvfrom: trap21,
    rt_sock_udp_connect: trap21,
    rt_sock_name: trap21,
    rt_sock_peer: trap21,
    rt_sock_err_class: trap21,
    rt_bind_any: trap21,
    rt_set_reuseaddr: trap21,
    rt_set_rcvtimo: trap21,
    rt_set_rcvtimo_ms: trap21,
    rt_set_sndtimo: trap21,
    rt_lookup_start: trap21,
    rt_lookup_release: () => 0n,
    rt_sqlite_open: trap21,
    rt_sqlite_exec: trap21,
    rt_sqlite_query: trap21,
    rt_sqlite_close: trap21,
    rt_sqlite_exec_bind: trap21,
    rt_sqlite_prepare: trap21,
    rt_sqlite_step: trap21,
    rt_sqlite_reset: trap21,
    rt_sqlite_readonly: trap21,
    rt_sqlite_cols: trap21,
    rt_sqlite_col_type: trap21,
    rt_sqlite_col_int: trap21,
    rt_sqlite_col_f64: trap21,
    rt_sqlite_col_text: trap21,
    rt_sqlite_col_name: trap21,
    rt_sqlite_col_decl: trap21,
    rt_sqlite_finalize: trap21,
    rt_sqlite_errstr: trap21,
    rt_sqlite_errstr_rc: trap21,
  }
  for (const k in I) F[k] = I[k]
}
