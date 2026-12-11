#!/bin/sh
# 从干净检出构建并验收 Agent-OS，运行记录按批次保存。
set -eu

root=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)
cd "$root"
unset XV6_QEMU_TARGET

log_root=${DEMO_LOG_DIR:-"$root/demo/logs"}
mkdir -p "$log_root"
log_dir=$(mktemp -d "$log_root/run.XXXXXXXX")
printf '日志目录 %s\n' "$log_dir"
printf 'check\tstatus\tlog\n' > "$log_dir/results.tsv"

run() {
  label=$1
  shift
  log="$log_dir/$label.txt"
  printf '\n[%s]\n' "$label"
  if "$@" > "$log" 2>&1; then
    status=0
  else
    status=$?
  fi
  printf '%s\t%s\t%s\n' "$label" "$status" "$(basename "$log")" >> "$log_dir/results.tsv"
  cat "$log"
  if [ "$status" -ne 0 ]; then
    printf '用例失败，退出码 %s。日志 %s\n' "$status" "$log" >&2
    return "$status"
  fi
}

environment() {
  git log -1 --format='source=%H%nsubject=%s'
  git status --short
  uname -sr
  riscv64-linux-gnu-gcc --version
  qemu-system-riscv64 --version
  python3 --version
  clang-format --version
}

format_check() {
  clang-format --version | grep -F '20.1.8'
  clang-format --dry-run --Werror kernel/*.[ch] user/*.[ch] mkfs/*.c
}

build() {
  run clean make clean
  run build make -j"${DEMO_JOBS:-4}" kernel/kernel fs.img
}

suite() {
  run "$1-$2" env CPUS="$1" python3 test-xv6.py "$2"
}

tests() {
  for harts in 1 3; do
    suite "$harts" agentevents
    suite "$harts" agentsysadmin
  done
  for test in agenttests agentnamed agentdemo memselftest ctxclock memstress; do
    suite 3 "$test"
  done
}

bench() {
  suite 1 contextbench
  suite 3 contextbench
}

case "${1:-}" in
  env) run environment environment ;;
  build) build ;;
  guard) suite 3 memselftest ;;
  tests) tests ;;
  bench) bench ;;
  usertests) suite 3 usertests ;;
  crash) suite 3 crash ;;
  interactive) exec make qemu ;;
  all)
    run environment environment
    run format format_check
    build
    tests
    bench
    suite 3 usertests
    suite 3 crash
    printf '\n全部验收通过。汇总 %s/results.tsv\n' "$log_dir"
    ;;
  *)
    printf '用法: sh tools/demo.sh {env|build|guard|tests|bench|usertests|crash|interactive|all}\n' >&2
    exit 2
    ;;
esac
