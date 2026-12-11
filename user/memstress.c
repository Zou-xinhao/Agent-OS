// 模块 A 压测：并发提交、大流水记录、内存压力下的优雅降级、反复回收。
//
// 与 memselftest 的分工：memselftest 断言语义（配额、边界、回滚、隔离、保护页），
// 本程序只管"量"——多 Agent 同时写满、物理页被吃干时的失败路径、以及反复
// 创建/回收是否泄漏。输出四行，最后一行必须是 "memstress: OK"。
//
// 计时用 rdtime（QEMU virt timebase = 10 MHz，1 tick = 100 ns），
// 只用来给"每条记录多少纳秒"一个量级参考，不作为性能结论。
#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/agent_abi.h"
#include "kernel/agent_proto.h"
#include "user/user.h"

#define PGSIZE 4096
// 每条记录最多 240 B 正文（AGENT_CONTEXT_DATA），写满即 16 页 = 64 KiB。
#define DATA_LEN AGENT_CONTEXT_DATA
// 并发 Agent 数：QEMU 给 3 个 hart，4 个 Agent 已能覆盖"多核同时提交"。
#define CONC_AGENTS 4
// 压力阶段每次 sbrk 的粒度与上限（128 MiB 机器上留出内核与 shell 的余量）。
#define CHUNK        (8 * 1024 * 1024)
#define PRESSURE_MAX (96 * 1024 * 1024)
// 回收阶段：轮数 × 每轮 Agent 数。
#define RECLAIM_ROUNDS  3
#define RECLAIM_BATCH   6
#define RECLAIM_RECORDS 8

#define CHECK(condition)                                                       \
  do {                                                                         \
    if (!(condition)) {                                                        \
      printf("memstress: FAIL line %d: %s\n", __LINE__, #condition);           \
      exit(1);                                                                 \
    }                                                                          \
  } while (0)

static uint64
rdtime(void)
{
  uint64 x;

  asm volatile("rdtime %0" : "=r"(x));
  return x;
}

static struct agent_info
self_info(void)
{
  struct agent_info info;

  CHECK(agent_info(getpid(), &info) == 0);
  return info;
}

static int
push_rec(char *data, int len)
{
  return context_push(data, len);
}

static int
query_rec(int index, char *out, int len)
{
  return context_query(index, out, len);
}

static void
wait_ok(void)
{
  int status = -1;

  CHECK(wait(&status) >= 0);
  CHECK(status == 0);
}

// 用 (value & 0xff) 填满一条记录，便于 memcmp 校验有没有串槽。
static void
fill(char *buf, int value)
{
  for (int i = 0; i < DATA_LEN; i++)
    buf[i] = (char)((value + i) & 0xff);
}

static void
phase_concurrent(void)
{
  int agents = CONC_AGENTS, i, pid;
  uint64 t0, t1;

  t0 = rdtime();
  for (i = 0; i < agents; i++) {
    pid = agent_create(AGENT_TYPE_AGENT, 0, AGENT_MAX_QUOTA);
    CHECK(pid >= 0);
    if (pid == 0) {
      struct agent_info info = self_info();
      int cap = (int)(info.quota / AGENT_CONTEXT_RECORD);
      char buf[DATA_LEN], back[DATA_LEN];

      CHECK(cap == AGENT_CONTEXT_SLOTS);
      for (int v = 0; v < cap; v++) {
        fill(buf, v);
        if (push_rec(buf, DATA_LEN) != 0)
          exit(2);
      }

      CHECK(self_info().count == (uint32)cap);
      // 抽查三条：最老、中间、最新，都必须原样读回（并发下最易串槽）。
      fill(buf, 0);
      CHECK(query_rec(0, back, DATA_LEN) == DATA_LEN &&
            memcmp(buf, back, DATA_LEN) == 0);
      fill(buf, cap / 2);
      CHECK(query_rec(cap / 2, back, DATA_LEN) == DATA_LEN &&
            memcmp(buf, back, DATA_LEN) == 0);
      fill(buf, cap - 1);
      CHECK(query_rec(cap - 1, back, DATA_LEN) == DATA_LEN &&
            memcmp(buf, back, DATA_LEN) == 0);

      // 子进程不打印：xv6 的控制台 printf 不按行原子，多个 Agent 并发输出会互相截断。
      // 计时由父进程包住整段"创建 + 全部 wait"，除以总记录数得到聚合 ns/rec。
      exit(0);
    }
  }
  for (i = 0; i < agents; i++)
    wait_ok();
  t1 = rdtime();

  printf("memstress: concurrent agents=%d records=%d ns/rec=%d ok\n", agents,
         agents * AGENT_CONTEXT_SLOTS,
         (int)((t1 - t0) * 100 / (uint64)(agents * AGENT_CONTEXT_SLOTS)));
}

// 压力阶段：先把物理页吃到大半，再在压力下创建 Agent 写满。
// 允许创建失败、允许 push 返回 AGENT_E_QUOTA——不允许 panic，也不允许读回脏数据。
static void
phase_pressure(void)
{
  char *base, *p;
  char buf[DATA_LEN];
  int held = 0, refused = 0, pid;

  while (held < PRESSURE_MAX) {
    base = sbrk(CHUNK);
    if (base == (char *)-1)
      break;
    held += CHUNK;
    // sbrk 只抬 sz，必须逐页触碰才会真正占物理页。
    for (int off = 0; off < CHUNK; off += PGSIZE)
      base[off] = 1;
  }
  CHECK(held > 0);

  pid = agent_create(AGENT_TYPE_AGENT, 0, AGENT_MAX_QUOTA);
  if (pid < 0) {
    // 物理页不够时创建会被拒，这本身就是可接受的降级路径。
    refused = 1;
  } else if (pid == 0) {
    int cap = (int)(self_info().quota / AGENT_CONTEXT_RECORD);

    for (int v = 0; v < cap; v++) {
      int r;

      fill(buf, v);
      r = push_rec(buf, DATA_LEN);
      // 只接受成功或"配额/资源不足"，别的错误码说明内核在压力下语义乱了。
      if (r != 0 && r != AGENT_E_QUOTA)
        exit(3);
    }
    exit(0);
  } else {
    wait_ok();
  }

  // 释放吃完的页，再做一次完整写满：内存应当能回到可用状态。
  p = sbrk(-held);
  CHECK(p != (char *)-1);

  pid = agent_create(AGENT_TYPE_AGENT, 0, AGENT_MAX_QUOTA);
  CHECK(pid >= 0);
  if (pid == 0) {
    int cap = (int)(self_info().quota / AGENT_CONTEXT_RECORD);
    char back[DATA_LEN];

    for (int v = 0; v < cap; v++) {
      fill(buf, v);
      if (push_rec(buf, DATA_LEN) != 0)
        exit(4);
    }
    fill(buf, cap - 1);
    CHECK(query_rec(cap - 1, back, DATA_LEN) == DATA_LEN);
    CHECK(memcmp(buf, back, DATA_LEN) == 0);
    exit(0);
  }
  wait_ok();

  printf("memstress: pressure held=%dMB refused=%d recover=ok\n",
         held / (1024 * 1024), refused);
}

static void
phase_reclaim(void)
{
  char buf[DATA_LEN];
  int round, i, pid;

  for (round = 0; round < RECLAIM_ROUNDS; round++) {
    for (i = 0; i < RECLAIM_BATCH; i++) {
      pid = agent_create(AGENT_TYPE_AGENT, 0, AGENT_MAX_QUOTA);
      CHECK(pid >= 0);
      if (pid == 0) {
        for (int v = 0; v < RECLAIM_RECORDS; v++) {
          fill(buf, v);
          if (push_rec(buf, DATA_LEN) != 0)
            exit(2);
        }
        exit(0);
      }
    }
    for (i = 0; i < RECLAIM_BATCH; i++)
      wait_ok();
  }

  // 收尾：新建的 Agent 必须是空的，说明前 18 个的 PCB 与 Context 都回收了。
  pid = agent_create(AGENT_TYPE_AGENT, 0, AGENT_MAX_QUOTA);
  CHECK(pid >= 0);
  if (pid == 0) {
    CHECK(self_info().count == 0);
    exit(0);
  }
  wait_ok();

  printf("memstress: reclaim rounds=%d agents=%d ok\n", RECLAIM_ROUNDS,
         RECLAIM_ROUNDS * RECLAIM_BATCH + 1);
}

int
main(void)
{
  phase_concurrent();
  phase_pressure();
  phase_reclaim();
  printf("memstress: OK\n");
  exit(0);
}
