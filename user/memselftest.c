// 模块 A 自检：Context 区的配额、边界与回收。
//
// 六组断言（G1–G5 对应《提交计划》P2，G6 对应 P3）：
//   G1 quota    配额写满后按淘汰策略腾位，最老的让位给新记录
//   G2 bounds   单条长度上限 240 B、缓冲区不足、下标越界、非 Agent 调用
//   G3 rollback 回滚到空，回滚后可继续写入（head 归零）
//   G4 isolate  两个 Agent 先后使用同一片固定高位地址，内容不串
//   G5 reclaim  反复创建/写/退出，PCB 与 Context 页能回收且状态不残留
//   G6 guard    Context 区之上有一页保护页，越界写立即被杀
//
// 输出约定：成功打印 "memselftest: OK"，失败打印
// "memselftest: FAIL line <行号>: <断言原文>" 并以非零码退出。
#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/agent_abi.h"
#include "kernel/agent_proto.h"
#include "user/user.h"

#define CHECK(condition)                                                       \
  do {                                                                         \
    if (!(condition)) {                                                        \
      printf("memselftest: FAIL line %d: %s\n", __LINE__, #condition);         \
      exit(1);                                                                 \
    }                                                                          \
  } while (0)

static struct agent_info
self_info(void)
{
  struct agent_info info;

  CHECK(agent_info(getpid(), &info) == 0);
  return info;
}

static int
push_int(int value)
{
  return context_push(&value, sizeof(value));
}

static int
query_int(int index, int *out)
{
  return context_query(index, out, sizeof(*out));
}

// 在 Context 里找 value，找到返回 1
static int
has_value(int slots, int value)
{
  int i, v;

  for (i = 0; i < slots; i++) {
    if (query_int(i, &v) != sizeof(v))
      continue;
    if (v == value)
      return 1;
  }
  return 0;
}

static void
wait_child(int pid)
{
  int status = -1;

  CHECK(wait(&status) == pid);
  CHECK(status == 0);
}

// wait() 是按进程表顺序找僵尸子进程、不保证与创建顺序一致，
// 所以批量场景只能计个数、校验状态，不能按 pid 逐个对号。
static void
wait_any(void)
{
  int status = -1;

  CHECK(wait(&status) >= 0);
  CHECK(status == 0);
}

// G1：quota = 4096 → 16 个槽位；写满后再写一条，应淘汰"最老且没人读过"的那条。
static void
group_quota(void)
{
  int pid = agent_create(AGENT_TYPE_AGENT, 0, 4096);

  CHECK(pid >= 0);
  if (pid == 0) {
    struct agent_info info = self_info();
    int cap = (int)(info.quota / AGENT_CONTEXT_RECORD);
    int i, v;

    CHECK(info.type == AGENT_TYPE_AGENT);
    CHECK(info.count == 0);
    CHECK(cap == 16);

    for (i = 0; i < cap; i++)
      CHECK(push_int(i) == 0);
    CHECK(self_info().count == cap);

    // 读一次第 0 条：它获得"第二次机会"，应该在本轮淘汰中活下来。
    CHECK(query_int(0, &v) == sizeof(v) && v == 0);

    // 再写一条：新记录进队，某条老记录被淘汰。
    CHECK(push_int(100) == 0);
    CHECK(self_info().count == cap);
    CHECK(has_value(cap, 0));   // 被读过的 0 保住
    CHECK(!has_value(cap, 1));  // 最老的未读记录让位
    CHECK(has_value(cap, 100)); // 新记录在

    // 用户态直接解引用 context_base 也应看得见新记录
    {
      struct agent_record *rec = (struct agent_record *)info.context_base;
      int seen = 0;

      for (i = 0; i < cap; i++) {
        int head_value;

        memmove(&head_value, rec[i].data, sizeof(head_value));
        if (head_value == 100)
          seen = 1;
      }
      CHECK(seen);
    }
    exit(0);
  }
  wait_child(pid);
}

// G2：边界与错误码。
static void
group_bounds(void)
{
  int pid = agent_create(AGENT_TYPE_AGENT, 0, 4096);

  CHECK(pid >= 0);
  if (pid == 0) {
    static char big[AGENT_CONTEXT_DATA];
    static char back[AGENT_CONTEXT_DATA];
    char small[8];
    int v = 0;

    memset(big, 'a', sizeof(big));

    CHECK(context_push(big, 0) == AGENT_E_ARG);  // 长度 0
    CHECK(context_push(big, -1) == AGENT_E_ARG); // 负长度
    CHECK(context_push(big, AGENT_CONTEXT_DATA + 1) ==
          AGENT_E_QUOTA);                              // 超单条上限
    CHECK(context_push(big, AGENT_CONTEXT_DATA) == 0); // 恰好 240 B 可以
    CHECK(self_info().count == 1);

    CHECK(context_query(0, small, sizeof(small)) ==
          AGENT_E_QUOTA); // 缓冲区不足以放下 240 B
    CHECK(context_query(0, back, sizeof(back)) == AGENT_CONTEXT_DATA);
    CHECK(memcmp(back, big, AGENT_CONTEXT_DATA) == 0); // 内容逐字节一致

    CHECK(context_query(1, small, sizeof(small)) == AGENT_E_ARG); // 下标越界
    CHECK(context_query(-1, small, sizeof(small)) == AGENT_E_ARG);
    CHECK(context_query(0, back, -1) == AGENT_E_ARG); // 负缓冲区

    CHECK(context_rollback(2) == AGENT_E_ARG); // 超过已有条数
    CHECK(context_rollback(-1) == AGENT_E_ARG);

    CHECK(context_clear() == 0);
    CHECK(self_info().count == 0);
    CHECK(query_int(0, &v) == AGENT_E_ARG); // 清空后无记录
    exit(0);
  }
  wait_child(pid);
}

// G3：回滚到空，且回空后还能继续写。
static void
group_rollback(void)
{
  int pid = agent_create(AGENT_TYPE_AGENT, 0, 4096);

  CHECK(pid >= 0);
  if (pid == 0) {
    int i, v;

    for (i = 0; i < 5; i++)
      CHECK(push_int(i) == 0);
    CHECK(self_info().count == 5);

    CHECK(context_rollback(3) == 0);
    CHECK(self_info().count == 2);
    CHECK(query_int(0, &v) == sizeof(v) && v == 0);
    CHECK(query_int(1, &v) == sizeof(v) && v == 1);
    CHECK(query_int(2, &v) == AGENT_E_ARG);

    CHECK(context_rollback(2) == 0);
    CHECK(self_info().count == 0);
    CHECK(query_int(0, &v) == AGENT_E_ARG);

    // 回空之后 head 应已归零，继续写要能从头开始
    CHECK(push_int(7) == 0);
    CHECK(self_info().count == 1);
    CHECK(query_int(0, &v) == sizeof(v) && v == 7);

    CHECK(context_clear() == 0);
    CHECK(self_info().count == 0);
    exit(0);
  }
  wait_child(pid);
}

// G4：两个 Agent 先后使用同一片固定高位地址，内容不能串。
static void
group_isolate(void)
{
  int pid = agent_create(AGENT_TYPE_AGENT, 0, 4096);

  CHECK(pid >= 0);
  if (pid == 0) {
    int v;

    CHECK(push_int(10) == 0);
    CHECK(push_int(11) == 0);
    CHECK(push_int(12) == 0);
    CHECK(self_info().count == 3);
    CHECK(query_int(0, &v) == sizeof(v) && v == 10);
    CHECK(query_int(1, &v) == sizeof(v) && v == 11);
    CHECK(query_int(2, &v) == sizeof(v) && v == 12);
    exit(0);
  }
  wait_child(pid);

  pid = agent_create(AGENT_TYPE_AGENT, 0, 4096);
  CHECK(pid >= 0);
  if (pid == 0) {
    int v;

    // 新 Agent 不应继承上一个 Agent 的 3 条记录
    CHECK(self_info().count == 0);
    CHECK(query_int(0, &v) == AGENT_E_ARG);

    CHECK(push_int(20) == 0);
    CHECK(self_info().count == 1);
    CHECK(query_int(0, &v) == sizeof(v) && v == 20);
    exit(0);
  }
  wait_child(pid);
}

// G5：反复创建/写/退出，验证 PCB 与 Context 能被回收、状态不残留。
#define RECLAIM_ROUNDS 3
#define RECLAIM_BATCH  30

static void
group_reclaim(void)
{
  int round, i, pid;

  for (round = 0; round < RECLAIM_ROUNDS; round++) {
    for (i = 0; i < RECLAIM_BATCH; i++) {
      pid = agent_create(AGENT_TYPE_AGENT, 0, 4096);
      CHECK(pid >= 0);
      if (pid == 0) {
        int value = round * 100 + i;

        if (push_int(value) != 0)
          exit(2);
        exit(0);
      }
    }
    for (i = 0; i < RECLAIM_BATCH; i++)
      wait_any();
  }

  // 第 4 轮：状态必须干净
  pid = agent_create(AGENT_TYPE_AGENT, 0, 4096);
  CHECK(pid >= 0);
  if (pid == 0) {
    int v;

    CHECK(self_info().count == 0);
    CHECK(push_int(999) == 0);
    CHECK(self_info().count == 1);
    CHECK(query_int(0, &v) == sizeof(v) && v == 999);
    exit(0);
  }
  wait_child(pid);
}

// G6 guard   上下文区上边界之外是一页未映射的保护页：
//            最后一页可正常写入，越过 quota 一字节立刻缺页被杀。
static void
group_guard(void)
{
  struct agent_info info;
  int pid, st;

  pid = agent_create(AGENT_TYPE_AGENT, 0, AGENT_MAX_QUOTA);
  CHECK(pid >= 0);
  if (pid == 0) {
    info = self_info();
    // 最后一页可写（走缺页补页）
    char *last = (char *)(info.context_base + info.quota - 1);
    *last = 0x5a;
    if (*last != 0x5a) {
      printf("memselftest: FAIL last page not writable\n");
      exit(2);
    }
    // 越界一字节：保护页未映射，必须触发缺页并被杀死
    char *over = (char *)(info.context_base + info.quota);
    *over = 0x5a;
    // 能走到这里说明保护页被映射了（等价于没装保护页）
    printf("memselftest: FAIL guard page writable\n");
    exit(3);
  }

  // 子进程必须是被内核杀掉（exit(-1)），而不是自己 CHECK 失败退出 1：
  // 这样这条断言才能区分「保护页生效」与「用例写错」。
  CHECK(wait(&st) == pid);
  CHECK(st == -1);
}

int
main(void)
{
  int v = 0;

  // 普通进程（非 Agent）调用上下文接口必须被拒
  CHECK(context_push(&v, sizeof(v)) == AGENT_E_ARG);
  CHECK(context_query(0, &v, sizeof(v)) == AGENT_E_ARG);
  CHECK(context_rollback(0) == AGENT_E_ARG);
  CHECK(context_clear() == AGENT_E_ARG);
  printf("memselftest: normal process rejected\n");

  group_quota();
  printf("memselftest: quota-evict OK\n");
  group_bounds();
  printf("memselftest: bounds OK\n");
  group_rollback();
  printf("memselftest: rollback OK\n");
  group_isolate();
  printf("memselftest: isolate OK\n");
  group_reclaim();
  printf("memselftest: reclaim OK\n");
  group_guard();
  printf("memselftest: guard OK\n");

  printf("memselftest: OK\n");
  exit(0);
}
