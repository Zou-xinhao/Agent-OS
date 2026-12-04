// B2 自检：CLOCK（二次机会）淘汰。
//
// 语义：query/read 过的记录会被置「引用位」。区满后 push 时，从 head
// 开始扫描——引用位为 0 的格子直接淘汰，为 1 的清位并往后让一格，
// 于是「刚读过的记录」比「一直没人读的记录」活得更久。
//
// 用例：填满 256 条 → 只读第 0 条 → 再 push 一条。
//   FIFO 会淘汰第 0 条（head），CLOCK 应该保住它、去淘汰第 1 条。
#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/agent_abi.h"
#include "kernel/agent_proto.h"
#include "user/user.h"

static void
fail(const char *what)
{
  printf("ctxclock: FAIL %s\n", what);
  exit(1);
}

// 在 Context 里找 value，返回是否找到
static int
has_value(int slots, int value, int *index)
{
  int v, i;

  for (i = 0; i < slots; i++) {
    if (context_query(i, &v, sizeof(v)) != sizeof(v))
      fail("query");
    if (v == value) {
      if (index)
        *index = i;
      return 1;
    }
  }
  return 0;
}

int
main(void)
{
  struct agent_info info;
  int slots, i, v, idx;
  int pid;

  pid = agent_create(AGENT_TYPE_AGENT, 0, 65536);
  if (pid < 0)
    fail("agent_create");
  if (pid > 0) { // 父进程只等子进程跑完
    int st = -1;

    if (wait(&st) < 0 || st != 0) {
      printf("ctxclock: FAIL child status %d\n", st);
      exit(1);
    }
    printf("ctxclock: OK\n");
    exit(0);
  }

  // 子进程 = Agent
  if (agent_info(getpid(), &info) != 0)
    fail("agent_info");
  slots = info.quota / sizeof(struct agent_record);
  if (slots <= 2)
    fail("slots");

  // 1) 填满
  for (i = 0; i < slots; i++)
    if (context_push(&i, sizeof(i)) != 0)
      fail("push fill");
  if (agent_info(getpid(), &info) != 0 || info.count != slots)
    fail("count full");

  // 2) 只读第 0 条：给最老的记录留下引用位
  if (context_query(0, &v, sizeof(v)) != sizeof(v) || v != 0)
    fail("query 0");

  // 3) 再 push 一条：CLOCK 应跳过 0、淘汰 1
  v = 9999;
  if (context_push(&v, sizeof(v)) != 0)
    fail("push extra");

  if (!has_value(slots, 0, &idx))
    fail("clock 淘汰了被读过的记录（退化成 FIFO）");
  if (has_value(slots, 1, 0))
    fail("没被读过的记录没被淘汰");

  // 新记录应该落在一次扫描之后的 head 位置（环形顺序的最后一条）
  if (context_query(slots - 1, &v, sizeof(v)) != sizeof(v) || v != 9999)
    fail("新记录位置");

  // 4) 引用位只保一轮：连续 push 到全部格子都被扫过一次后，
  //    最早被保住的记录也会被淘汰（不能变成"永不淘汰"）。
  for (i = 0; i < slots; i++) {
    v = 100000 + i;
    if (context_push(&v, sizeof(v)) != 0)
      fail("push sweep");
  }
  if (has_value(slots, 0, 0))
    fail("老记录在整圈扫描后仍存活（引用位没清）");

  exit(0);
}
