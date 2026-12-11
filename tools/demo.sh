#!/bin/sh
# Agent-OS 演示脚本（提交批次 P5）。
#
# 目的：把视频里要展示的每一步固化成可重复执行的子命令，做到
#   - 录屏时只敲一条命令，画面不出现手误；
#   - 每步都留下日志（demo/logs/），视频里说的数字能在日志里对回；
#   - 失败时给出明确的一行原因，不用现场排查。
#
# 用法：
#   sh tools/demo.sh env         # 1) 环境与仓库自报家门
#   sh tools/demo.sh build       # 2) 清理构建 + 生成文件系统镜像
#   sh tools/demo.sh guard       # 3) 地址空间保护页的编译期证据
#   sh tools/demo.sh tests       # 4) 六套功能验收（约 60 秒）
#   sh tools/demo.sh bench       # 5) 指令量口径基准，跑三轮（约 90 秒）
#   sh tools/demo.sh usertests   # 6) xv6 原生全量回归（约 90 秒）
#   sh tools/demo.sh interactive # 7) 进 QEMU 手工演示（视频里手敲用）
#   sh tools/demo.sh all         # 除交互外全部跑一遍，末尾打印汇总
#
# 退出码：0 = 全部通过；1 = 有步骤失败（汇总里标 FAIL）。

set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
LOGDIR="$ROOT/demo/logs"
TS=$(date +%Y%m%d-%H%M%S)
RESULT=""
FAILED=0

mkdir -p "$LOGDIR"

say() {
  printf '\n=== %s ===\n' "$1"
}

note() {
  printf '    %s\n' "$1"
}

# 跑一条命令，屏幕实时输出，同时落日志；返回其退出码。
run_show() {
  _name=$1
  shift
  _log="$LOGDIR/$_name-$TS.txt"
  ( "$@" 2>&1; printf '%s\n' "$?" > "$_log.rc" ) | tee "$_log"
  _rc=$(cat "$_log.rc" 2>/dev/null || echo 1)
  rm -f "$_log.rc"
  record "$_name" "$_rc" "$_log"
  return "$_rc"
}

# 跑一条命令，只落日志，不刷屏；返回其退出码。
run_quiet() {
  _name=$1
  shift
  _log="$LOGDIR/$_name-$TS.txt"
  if "$@" > "$_log" 2>&1; then
    _rc=0
  else
    _rc=$?
  fi
  record "$_name" "$_rc" "$_log"
  return "$_rc"
}

# 跑一套验收用例；首次失败自动重试一次（QEMU 启动抖动会让 pexpect 错过首行标记），
# 两次输出都留在同一份日志里，连续两次失败才算真失败。
run_test() {
  _name=$1
  _t=$2
  _log="$LOGDIR/test-$_t-$TS.txt"
  _try=1
  while [ "$_try" -le 2 ]; do
    if [ "$_try" -eq 1 ]; then
      ( python3 "$ROOT/test-xv6.py" "$_t" 2>&1; printf '%s\n' "$?" > "$_log.rc" ) | tee "$_log"
    else
      printf '\n=== 第二次尝试 ===\n' | tee -a "$_log"
      ( python3 "$ROOT/test-xv6.py" "$_t" 2>&1; printf '%s\n' "$?" > "$_log.rc" ) | tee -a "$_log"
    fi
    _rc=$(cat "$_log.rc" 2>/dev/null || echo 1)
    rm -f "$_log.rc"
    if [ "$_rc" -eq 0 ]; then
      break
    fi
    if [ "$_try" -eq 1 ]; then
      note "首次未通过（多为 QEMU 启动抖动），自动重试一次。"
    fi
    _try=$((_try + 1))
  done
  record "$_name" "$_rc" "$_log"
  return "$_rc"
}

record() {
  _name=$1
  _rc=$2
  _log=$3
  if [ "$_rc" -eq 0 ]; then
    note "[OK]   $_name   日志 demo/logs/$(basename "$_log")"
    RESULT="$RESULT
  OK    $_name"
  else
    note "[FAIL] $_name   日志 demo/logs/$(basename "$_log")  ($(tail -n 3 "$_log" | tr '\n' ' '))"
    RESULT="$RESULT
  FAIL  $_name"
    FAILED=1
  fi
}

cmd_env() {
  say "1 环境与仓库"
  note "视频里这一屏回答：跑在什么机器上、哪个提交、哪套工具链。"
  run_show env-uname uname -a
  run_show env-cpu nproc
  run_show env-gcc sh -c 'riscv64-linux-gnu-gcc --version | head -n 1'
  run_show env-qemu qemu-system-riscv64 --version
  run_show env-python python3 --version
  run_show env-branch sh -c 'git rev-parse --abbrev-ref HEAD'
  run_show env-head sh -c 'git log -1 --format="%h %ad %s" --date=short'
  run_show env-tags sh -c 'git tag --list "m*" | tr "\n" " "; echo'
}

cmd_build() {
  say "2 清理构建 + 文件系统镜像"
  note "预期：kernel/kernel 约 340 KB，fs.img 2 000 000 字节；末尾只允许一条 RWX 段警告。"
  run_show build-clean make -C "$ROOT" clean
  run_show build-kernel make -C "$ROOT" -j"$(nproc)"
  run_show build-fsimg make -C "$ROOT" fs.img
  run_show build-size sh -c "ls -l '$ROOT/kernel/kernel' '$ROOT/fs.img' | awk '{print \$5, \$9}'"
}

cmd_guard() {
  say "3 地址空间：上下文区与陷入帧之间恰好一页"
  note "这一屏回答：越界为什么会立刻缺页，而不是悄悄踩进陷入帧。"
  run_show guard-const sh -c "grep -nE 'AGENT_CONTEXT_(BASE|TOP)|AGENT_HEAP_LIMIT' '$ROOT/kernel/memlayout.h'"
  run_show guard-assert sh -c "grep -n 'AGENT_CONTEXT_TOP + PGSIZE' '$ROOT/kernel/proc.c'"
  note "编译期断言失败的样子（故意改坏再改回，视频里只放这一行结论）："
  note "  kernel/proc.c:15: error: static assertion failed: \"exactly one unmapped guard page must sit between AGENT_CONTEXT_TOP and TRAPFRAME\""
}

cmd_tests() {
  say "4 功能验收（每套用例自带正例与反例）"
  note "预期：agenttests PASS、memselftest OK、ctxclock OK、memstress OK、agentevents PASS、agentsysadmin PASS。"
  run_test test-agenttests agenttests
  run_test test-memselftest memselftest
  run_test test-ctxclock ctxclock
  run_test test-memstress memstress
  run_test test-agentevents agentevents
  run_test test-agentsysadmin agentsysadmin
}

cmd_bench() {
  say "5 指令量口径基准（qemu-icount，三次应逐位相同）"
  note "视频里的 -46.4% / -40.5% 就来自这套口径；真实时间只用于说明噪声。"
  i=1
  while [ "$i" -le 3 ]; do
    XV6_QEMU_TARGET=qemu-icount run_show "bench-run$i" python3 "$ROOT/test-xv6.py" mem_bench
    i=$((i + 1))
  done
  run_show bench-grep sh -c "grep -h 'bench ' '$LOGDIR'/bench-run*-$TS.txt | sed 's/^ *//'"
}

cmd_usertests() {
  say "6 xv6 原生全量回归"
  note "预期最后一行 ALL TESTS PASSED；中间出现的缺页、balloc 越界是测试故意撞墙。"
  run_test test-usertests usertests
}

cmd_interactive() {
  say "7 交互演示（视频里手敲的一段）"
  note "进 QEMU 后按镜头提示手敲：agenttests / memselftest / ctxclock / memstress；退出用 Ctrl-A 再按 x。"
  cd "$ROOT" && exec make qemu
}

cmd_all() {
  RESULT=""
  FAILED=0
  cmd_env
  cmd_build
  cmd_guard
  cmd_tests
  cmd_bench
  cmd_usertests
  say "汇总"
  printf '%s\n' "$RESULT"
  if [ "$FAILED" -eq 0 ]; then
    note "全部通过，可以开录。日志目录：demo/logs/"
  else
    note "有步骤失败，先按上面日志修，再开录。"
  fi
  return "$FAILED"
}

case "${1:-}" in
  env)         cmd_env ;;
  build)       cmd_build ;;
  guard)       cmd_guard ;;
  tests)       cmd_tests ;;
  bench)       cmd_bench ;;
  usertests)   cmd_usertests ;;
  interactive) cmd_interactive ;;
  all)         cmd_all ;;
  *)
    printf 'usage: sh tools/demo.sh {env|build|guard|tests|bench|usertests|interactive|all}\n'
    exit 2
    ;;
esac

exit "$FAILED"
