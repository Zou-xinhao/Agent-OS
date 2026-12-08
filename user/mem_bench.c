// A4：Context 与内存路径的微基准。
//
// 计时只用 rdtime（QEMU virt 的 timebase = 10 MHz，1 tick = 100 ns）。
// 每组采样排序后报 p50 / p99 / max，输出可直接贴进文档：
//   bench <name> n=<N> p50=<ns>ns p99=<ns>ns max=<ns>ns
//
// 覆盖四条路径：
//   push      一次 context_push（256 B 记录 → 追加 + 可能的页提交）
//   query     一次 context_query（按序号读回）
//   sbrk      一次 sbrk(PGSIZE)（只抬 sz，不分配物理页）
//   fault     触碰新页一次（懒分配：kalloc + 清零 + 建映射）
//   create    一次 agent_create + 立即退出 + wait（fork 式创建的全过程）
#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/agent_abi.h"
#include "kernel/agent_proto.h"
#include "user/user.h"

#define NMAX        400
#define DATA_LEN    128
#define CTX_RECORDS 64
#define CTX_REPEATS 64
#define CTX_TRIALS  7
// 用户态不 include kernel/riscv.h，这里只借用它的页大小常量。
#define PGSIZE 4096

static uint64 samples[NMAX];

// time CSR：start.c 里已打开 mcounteren.TM，U 态可以直接读。
static uint64
rdtime(void)
{
  uint64 x;

  asm volatile("rdtime %0" : "=r"(x) : : "memory");
  return x;
}

static void
sort64(uint64 *a, int n)
{
  for (int i = 1; i < n; i++) {
    uint64 v = a[i];
    int j = i - 1;

    while (j >= 0 && a[j] > v) {
      a[j + 1] = a[j];
      j--;
    }
    a[j + 1] = v;
  }
}

static void
report(const char *name, int n)
{
  uint64 p50, p99, mx;

  if (n <= 0) {
    printf("bench %s n=0 SKIP\n", name);
    return;
  }
  sort64(samples, n);
  p50 = samples[n / 2];
  p99 = samples[(n * 99) / 100 >= n ? n - 1 : (n * 99) / 100];
  mx = samples[n - 1];
  // 1 tick = 100 ns
  printf("bench %s n=%d p50=%dns p99=%dns max=%dns\n", name, n,
         (int)(p50 * 100), (int)(p99 * 100), (int)(mx * 100));
}

// 子进程：跑 push / query，各组之间先清空 Context 再重填。
static void
bench_context(void)
{
  static char buf[DATA_LEN];
  char out[DATA_LEN];
  struct agent_info info;
  int n = 0, i, pid;

  pid = agent_create(AGENT_TYPE_AGENT, 0, 65536);
  if (pid < 0) {
    printf("bench push n=0 SKIP\n");
    printf("bench query n=0 SKIP\n");
    return;
  }
  if (pid > 0) { // 父进程只等
    wait(0);
    return;
  }

  // 子进程 = Agent
  for (i = 0; i < DATA_LEN; i++)
    buf[i] = 'a' + (i % 26);

  // 预热：让首个 Context 页提交完毕，避免把首次缺页算进稳态
  context_push(buf, DATA_LEN);
  context_clear();

  for (i = 0; i < 200; i++) {
    uint64 t0 = rdtime();
    int r = context_push(buf, DATA_LEN);

    samples[n++] = rdtime() - t0;
    if (r < 0) {
      printf("bench push FAIL r=%d\n", r);
      exit(1);
    }
  }
  report("push", n);

  n = 0;
  for (i = 0; i < 200; i++) {
    uint64 t0 = rdtime();
    int r = context_query(i, out, DATA_LEN);

    samples[n++] = rdtime() - t0;
    if (r != DATA_LEN || out[0] != 'a' ||
        out[DATA_LEN - 1] != buf[DATA_LEN - 1]) {
      printf("bench query FAIL i=%d r=%d\n", i, r);
      exit(1);
    }
  }
  report("query", n);

  // 顺便把 Context 的用量打出来，便于对照"256 B 记录 / 64 KiB 区"
  if (agent_info(getpid(), &info) == 0)
    printf("bench ctx count=%d quota=%d base_hi=%x base_lo=%x\n",
           (int)info.count, (int)info.quota, (uint)(info.context_base >> 32),
           (uint)(info.context_base & 0xffffffff));

  // 批量平均：把 1000 次的墙钟总量平摊，噪声比单次采样小得多
  {
    uint64 t0, t1;

    context_clear();
    t0 = rdtime();
    for (i = 0; i < 1000; i++)
      context_push(buf, DATA_LEN);
    t1 = rdtime();
    printf("bench push_batch n=1000 avg=%dns total=%dns\n",
           (int)((t1 - t0) * 100 / 1000), (int)((t1 - t0) * 100));

    t0 = rdtime();
    for (i = 0; i < 1000; i++)
      context_query(i % 256, out, DATA_LEN);
    t1 = rdtime();
    printf("bench query_batch n=1000 avg=%dns total=%dns\n",
           (int)((t1 - t0) * 100 / 1000), (int)((t1 - t0) * 100));
  }
  exit(0);
}

static void
bench_mem(void)
{
  int n, i;

  // sbrk：只抬 sz
  n = 0;
  for (i = 0; i < 200; i++) {
    uint64 t0 = rdtime();
    char *p = sbrk(PGSIZE);

    samples[n++] = rdtime() - t0;
    if (p == (char *)-1)
      break;
    sbrk(-PGSIZE);
  }
  report("sbrk", n);

  // fault：触碰新页 → 懒分配（kalloc_clean + mappages）
  n = 0;
  for (i = 0; i < 300; i++) {
    char *p = sbrk(PGSIZE);
    uint64 t0, t1;

    if (p == (char *)-1)
      break;
    t0 = rdtime();
    p[0] = (char)i;
    t1 = rdtime();
    samples[n++] = t1 - t0;
    sbrk(-PGSIZE);
  }
  report("fault", n);
}

static void
bench_create(void)
{
  int n, i;

  n = 0;
  for (i = 0; i < 100; i++) {
    uint64 t0 = rdtime();
    int pid = agent_create(AGENT_TYPE_AGENT, 0, 65536);
    uint64 t1;

    if (pid == 0)
      exit(0); // 子 Agent 立刻退出
    t1 = rdtime();
    if (pid < 0)
      break;
    wait(0);
    samples[n++] = t1 - t0;
  }
  report("create", n);
}

// Read each record into the same size user buffer in both paths.
static uint
read_batch(const struct agent_info *info, int direct, uint *checksum)
{
  const struct agent_record *records = (void *)info->context_base;
  uchar out[DATA_LEN];
  uint total = 0;

  for (int repeat = 0; repeat < CTX_REPEATS; repeat++) {
    for (uint i = 0; i < CTX_RECORDS; i++) {
      if (direct) {
        uint slot = (info->head + i) % (info->quota / AGENT_CONTEXT_RECORD);
        memmove(out, records[slot].data, sizeof(out));
      } else if (context_query(i, out, sizeof(out)) != sizeof(out)) {
        return 0;
      }
      total += out[0] + out[DATA_LEN - 1];
    }
  }
  *checksum = total;
  return 1;
}

static void
bench_paired_reads(void)
{
  struct agent_info info;
  uchar data[DATA_LEN], out[DATA_LEN];
  uint checksum, expected = 0;

  if (agent_info(getpid(), &info) < 0 ||
      info.quota != CTX_RECORDS * AGENT_CONTEXT_RECORD)
    goto fail;

  for (uint i = 0; i < CTX_RECORDS; i++) {
    for (uint j = 0; j < DATA_LEN; j++)
      data[j] = (uchar)(i + j);
    if (context_push(data, sizeof(data)) != AGENT_OK)
      goto fail;
    expected += data[0] + data[DATA_LEN - 1];
  }
  if (agent_info(getpid(), &info) < 0 || info.count != CTX_RECORDS)
    goto fail;
  const struct agent_record *records = (void *)info.context_base;
  for (uint i = 0; i < CTX_RECORDS; i++) {
    uint slot = (info.head + i) % CTX_RECORDS;
    if (records[slot].len != sizeof(out) ||
        context_query(i, out, sizeof(out)) != sizeof(out) ||
        memcmp(records[slot].data, out, sizeof(out)) != 0)
      goto fail;
    for (uint j = 0; j < DATA_LEN; j++)
      if (out[j] != (uchar)(i + j))
        goto fail;
  }

  expected *= CTX_REPEATS;
  // Warm up both read paths before recording samples.
  for (int direct = 0; direct < 2; direct++)
    if (!read_batch(&info, direct, &checksum) || checksum != expected)
      goto fail;

  printf(
    "contextbench: records=%d bytes=%d reads=%d trials=%d checksum=%u unit=rdtime\n",
    CTX_RECORDS, DATA_LEN, CTX_RECORDS * CTX_REPEATS, CTX_TRIALS, expected);
  for (int trial = 0; trial < CTX_TRIALS; trial++) {
    uint64 ticks[2];
    for (int j = 0; j < 2; j++) {
      int direct = (trial + j + 1) % 2;
      uint64 start = rdtime();
      int ok = read_batch(&info, direct, &checksum);
      ticks[direct] = rdtime() - start;
      if (!ok || checksum != expected || ticks[direct] == 0)
        goto fail;
    }
    printf("contextbench: trial=%d first=%s direct=%lu syscall=%lu\n",
           trial + 1, trial % 2 ? "syscall" : "direct", ticks[1], ticks[0]);
  }
  exit(0);

fail:
  printf("contextbench: FAIL record contents or measurement\n");
  exit(1);
}

int
main(int argc, char **argv)
{
  if (argc == 2 && strcmp(argv[1], "paired") == 0) {
    int status;
    int pid =
      agent_create(AGENT_TYPE_AGENT, 0, CTX_RECORDS * AGENT_CONTEXT_RECORD);
    if (pid == 0)
      bench_paired_reads();
    if (pid < 0 || wait(&status) != pid || status != 0) {
      printf("contextbench: FAIL child status\n");
      exit(1);
    }
    printf("contextbench: PASS\n");
    exit(0);
  }
  printf("mem_bench: start (rdtime 10 MHz, 1 tick = 100 ns)\n");
  bench_mem();
  bench_create();
  bench_context();
  printf("mem_bench: OK\n");
  exit(0);
}
