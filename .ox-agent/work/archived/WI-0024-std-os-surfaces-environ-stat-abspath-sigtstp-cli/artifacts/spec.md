# WI-0024 spec — std/os surfaces

API-shape decisions for issues #235, #238, #239, #241, #243.

## #238 os.environ
- `struct EnvVar { name: str, value: str }`
- `os.environ() -> own []EnvVar` — runtime shim `rt_environ() -> []EnvVar`
  (RtSlice of 2-OxlStr elements, ABI-identical to the struct).
- POSIX: `extern char **environ`; Windows: `_wenviron` /
  `GetEnvironmentStringsW` via the existing `env_base()` helper (same
  UTF-8 conversion as the proc env merge). Read-only snapshot; no setenv.
- Entries without '=' are skipped (POSIX admits bare names).

## #241 os.stat
- `struct Stat { size: int, mtime_ns: int, mode: int, is_dir: bool }`
- `os.stat(path) -> [Stat, err]` — PathError-shaped err ("stat <path>: <errno>").
- Shim `rt_stat(path, out: mut []int) -> int` fills out[0..3] =
  {size, mtime_ns, mode, is_dir}; follows symlinks (stat(2)).
- POSIX st_mtim for ns precision; Windows uses
  CreateFileA+GetFileInformationByHandle (the rt_isfilex pattern —
  opens the symlink's TARGET so stat follows links, unlike _stat64)
  with FILETIME→ns `(ft - 116444736000000000LL) * 100` and a
  synthesized mode (dir 0040000|0444, file 0100000|0444/0666).

## #235 os.abspath + fullpath doc
- `os.abspath(path) -> [str, err]` — Go filepath.Abs semantics,
  lexical, works on non-existent paths: `isabs -> clean`,
  else `clean(cwd + "/" + p)` with cwd from `fullpath(".")`.
  Windows drive-relative `C:foo` resolves against the drive root
  (documented approximation — no per-drive cwd in the runtime).
  err on cwd resolution failure / embedded NUL. Uses
  std/path/filepath's lexical clean/isabs/volume_name.
- `os.fullpath` keeps `-> str`; doc comment updated to state the
  existence requirement (realpath-backed, "" when missing).

## #243 SIGTSTP suspend/resume
- SIGTSTP/SIGCONT/SIGTTIN/SIGTTOU already resolve in oxl_sig_lookup —
  `signal.arm("SIGTSTP")` + `take` deliver on POSIX today; test it.
- New `signal.raise(name) -> err` — `rt_signal_raise` -> raise(3) on
  POSIX (armed signals set the flag instead of stopping, which makes
  delivery testable); -ENOTSUP on Windows (CRT raise doesn't reach the
  console-ctrl handler).
- New `term.suspend(fd) -> err` / `term.resume(fd) -> err` —
  `rt_term_suspend`/`rt_term_resume` in rt.c. POSIX: hand the tty to
  the parent's process group via tcsetpgrp when fd is a tty, restore
  SIGTSTP to SIG_DFL, then kill(getpid(), SIGTSTP). resume: tcsetpgrp
  back to our own group (no-op success when fd isn't a tty).
  Windows: -ENOTSUP ("not supported" err) — same gating pattern as
  rt_term_raw/rt_signal_arm.

## #239 std/os/clipboard
- New subpackage `std/os/clipboard` (matches exec/signal/term layout):
  `clipboard.set(text) -> err`, `clipboard.get() -> [str, err]`.
- Spawn-based via std/os/exec; payload travels through an env var
  (OXL_CLIP) — never through the command string, so no quoting/injection.
- POSIX set: `sh -c 'printf %s "$OXL_CLIP" | TOOL'`; tool order
  pbcopy -> wl-copy -> xclip (-selection clipboard) -> xsel (-b -i).
- POSIX get: pbpaste -> wl-paste -> xclip -o -> xsel -o.
- Windows set: powershell -NoProfile -Command 'Set-Clipboard -Value
  $env:OXL_CLIP'; get: powershell ... Get-Clipboard (one trailing
  newline trimmed). Spawn failure or nonzero exit falls through to the
  next tool; all fail -> err "clipboard: <tool>: <reason>" chain ending
  in "no clipboard tool available".

## Tests (tests/run.sh new section "== os surfaces (s7) ==" before
## "ALL TESTS PASSED")
- tests/os_surfaces_test.oxl: environ (non-empty, contains a var set by
  the parent), stat (temp file: size/mode/is_dir/mtime>0), abspath
  (nonexistent lexical path, isabs), clipboard guarded by tool probing.
- tests/sigststp_probe.oxl + run.sh probe: arm SIGTSTP, raise it,
  take() must observe without the process stopping; suspend/resume
  smoke (stop+CONT under a watchdog). Unix-only via `case $(uname -s)`.
