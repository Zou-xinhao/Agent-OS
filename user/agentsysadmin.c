// 多轮自主巡检（任务六 场景B）：Agent 自己拉起两个被监控进程，连续多轮采样
// 系统状态与进程表，按存活预算判定异常并执行处置，最后复核 Context 里的
// 决策链和配额淘汰行为。
#include "kernel/param.h"
#include "user/agent.h"
#include "user/user.h"

#define ROUNDS          3
#define LIVENESS_BUDGET 2 // 连续存活达到该轮数即判定超预算
#define CTX_QUOTA       4096

struct tool_arg {
  const char *key;
  const char *value;
};

static struct {
  struct agent_resp header;
  char data[NPROC * sizeof(struct agent_proc_row)];
} reply;

static int
fail(const char *step)
{
  fprintf(2, "agentsysadmin: FAIL %s\n", step);
  return 1;
}

// Context 记录里要带轮次和 pid，内核里没有 snprintf，这里手写最小格式化。
static char *
put(char *p, const char *s)
{
  while (*s)
    *p++ = *s++;
  return p;
}

static char *
put_int(char *p, int v)
{
  char digits[12];
  int n = 0;

  if (v < 0) {
    *p++ = '-';
    v = -v;
  }
  do {
    digits[n++] = '0' + v % 10;
    v /= 10;
  } while (v > 0);
  while (n > 0)
    *p++ = digits[--n];
  return p;
}

// 请求头后先排列所有长度头，再放入各键和值的字节。
static int
call_tool(uint16 id, const struct tool_arg *args, uint16 argc)
{
  struct {
    struct agent_req header;
    char payload[64];
  } request = {.header = {.magic = AGENT_MAGIC, .tool_id = id, .argc = argc}};
  uint offset = argc * sizeof(struct agent_kv);

  if (offset > sizeof(request.payload))
    return -1;
  for (uint i = 0; i < argc; i++) {
    uint key_len = strlen(args[i].key);
    uint value_len = strlen(args[i].value);
    if (key_len + value_len > sizeof(request.payload) - offset)
      return -1;
    struct agent_kv len = {.klen = key_len, .vlen = value_len};
    memmove(request.payload + i * sizeof(len), &len, sizeof(len));
    memmove(request.payload + offset, args[i].key, key_len);
    offset += key_len;
    memmove(request.payload + offset, args[i].value, value_len);
    offset += value_len;
  }
  request.header.payload_len = offset;
  if (tool_call(&request, sizeof(request.header) + offset, &reply,
                sizeof(reply)) != AGENT_OK ||
      reply.header.magic != AGENT_MAGIC || reply.header.reserved != 0 ||
      reply.header.status != AGENT_OK ||
      reply.header.data_len > sizeof(reply.data))
    return -1;
  return reply.header.data_len;
}

// 不加过滤条件取整张进程表，返回行数。
static int
query_rows(struct agent_proc_row *rows, int max)
{
  int len = call_tool(TOOL_QUERY_PROCESS, 0, 0);

  if (len < 0 || len % (int)sizeof(struct agent_proc_row) != 0)
    return -1;
  if (len / (int)sizeof(struct agent_proc_row) > max)
    return -1;
  memmove(rows, reply.data, len);
  return len / sizeof(struct agent_proc_row);
}

static int
patrol(void)
{
  char note[AGENT_CONTEXT_DATA];
  char *w;
  struct agent_proc_row rows[NPROC];
  struct agent_info info;
  int gate[2];
  int busy, idle;
  int nrows, round;
  int kills = 0, keeps = 0, busy_seen = 0;

  if (pipe(gate) < 0)
    return fail("gate pipe");

  // 失控任务：只做只读系统调用，持续占用 CPU，用于触发超预算处置。
  busy = fork();
  if (busy < 0) {
    close(gate[0]);
    close(gate[1]);
    return fail("busy fork");
  }
  if (busy == 0) {
    close(gate[0]);
    close(gate[1]);
    for (;;)
      uptime();
  }

  // 预期空闲任务：阻塞在管道上，代表应当保留的正常进程。
  idle = fork();
  if (idle < 0) {
    int status;
    kill(busy);
    wait(&status);
    close(gate[0]);
    close(gate[1]);
    return fail("idle fork");
  }
  if (idle == 0) {
    char ignored;
    int result;
    close(gate[1]);
    result = read(gate[0], &ignored, 1);
    close(gate[0]);
    exit(result == 0 ? 0 : 1);
  }

  for (round = 1; round <= ROUNDS; round++) {
    struct agent_system_status status;
    int busy_alive = 0, idle_sleeping = 0;

    if (call_tool(TOOL_GET_SYSTEM_STATUS, 0, 0) != sizeof(status))
      return fail("system status reply");
    memmove(&status, reply.data, sizeof(status));

    w = note;
    w = put(w, "round ");
    w = put_int(w, round);
    w = put(w, " status runnable=");
    w = put_int(w, status.processes[AGENT_PROC_RUNNABLE]);
    w = put(w, " sleeping=");
    w = put_int(w, status.processes[AGENT_PROC_SLEEPING]);
    if (context_push(note, w - note) != AGENT_OK)
      return fail("status push");
    printf("agentsysadmin: round %d status runnable=%d sleeping=%d\n", round,
           (int)status.processes[AGENT_PROC_RUNNABLE],
           (int)status.processes[AGENT_PROC_SLEEPING]);

    nrows = query_rows(rows, NPROC);
    if (nrows < 0)
      return fail("query_process");
    for (int i = 0; i < nrows; i++) {
      if (rows[i].pid == busy && rows[i].state != AGENT_PROC_ZOMBIE)
        busy_alive = 1;
      if (rows[i].pid == idle && rows[i].state == AGENT_PROC_SLEEPING)
        idle_sleeping = 1;
    }

    // 决策一：连续存活超预算 -> 处置。
    if (busy_alive && kills == 0) {
      busy_seen++;
      if (busy_seen >= LIVENESS_BUDGET) {
        int status;

        if (kill(busy) < 0)
          return fail("kill busy");
        kills++;
        w = note;
        w = put(w, "round ");
        w = put_int(w, round);
        w = put(w, " action=kill pid=");
        w = put_int(w, busy);
        w = put(w, " reason=budget");
        if (context_push(note, w - note) != AGENT_OK)
          return fail("kill push");
        printf("agentsysadmin: round %d action=kill pid=%d reason=budget\n",
               round, busy);

        if (wait(&status) != busy)
          return fail("reap busy");
        nrows = query_rows(rows, NPROC);
        if (nrows < 0)
          return fail("query after kill");
        for (int i = 0; i < nrows; i++)
          if (rows[i].pid == busy)
            return fail("kill verify");

        w = note;
        w = put(w, "round ");
        w = put_int(w, round);
        w = put(w, " kill-verify pid=");
        w = put_int(w, busy);
        w = put(w, " result=gone");
        if (context_push(note, w - note) != AGENT_OK)
          return fail("verify push");
        printf("agentsysadmin: round %d kill-verify pid=%d result=gone\n",
               round, busy);
      }
    }

    // 决策二：预期中的休眠 -> 保留，并记下理由。
    if (idle_sleeping) {
      keeps++;
      w = note;
      w = put(w, "round ");
      w = put_int(w, round);
      w = put(w, " action=keep pid=");
      w = put_int(w, idle);
      w = put(w, " reason=expected-idle");
      if (context_push(note, w - note) != AGENT_OK)
        return fail("keep push");
      printf("agentsysadmin: round %d action=keep pid=%d "
             "reason=expected-idle\n",
             round, idle);
    }

    if (round < ROUNDS)
      pause(1);
  }

  // 一轮都没判定出异常说明进程表没有反映 fork 出来的子进程，直接判失败。
  if (kills == 0) {
    int status;
    kill(busy);
    wait(&status);
    return fail("busy not detected");
  }

  // 复核：决策链应能按最旧到最新完整读回（agent_info 需要传自身 pid）。
  if (agent_info(getpid(), &info) < 0)
    return fail("agent_info");
  int verified = 0;
  for (int i = 0; i < (int)info.count; i++) {
    char buf[AGENT_CONTEXT_DATA];
    int len = context_query(i, buf, sizeof(buf));
    if (len <= 0)
      return fail("history read");
    verified++;
  }
  printf("agentsysadmin: history records=%d verified=%d\n", (int)info.count,
         verified);

  // 限额：把 Context 推到容量上限再多写一条，最旧记录应按 FIFO 被淘汰。
  int capacity = (int)(info.quota / AGENT_CONTEXT_RECORD);
  char oldest[AGENT_CONTEXT_DATA];
  int oldest_len = context_query(0, oldest, sizeof(oldest));
  if (oldest_len <= 0)
    return fail("oldest read");
  for (int i = 0; i <= capacity; i++) {
    w = note;
    w = put(w, "quota probe ");
    w = put_int(w, i);
    if (context_push(note, w - note) != AGENT_OK)
      return fail("quota probe push");
  }
  if (agent_info(getpid(), &info) < 0)
    return fail("agent_info after quota");
  if ((int)info.count != capacity)
    return fail("quota capacity");
  char first[AGENT_CONTEXT_DATA];
  int first_len = context_query(0, first, sizeof(first));
  if (first_len == oldest_len && memcmp(first, oldest, first_len) == 0)
    return fail("quota eviction");
  printf("agentsysadmin: quota count=%d evicted=oldest\n", capacity);

  close(gate[1]);
  int idle_status;
  if (wait(&idle_status) != idle || idle_status != 0)
    return fail("idle worker exit");

  printf("agentsysadmin: summary rounds=%d kills=%d keeps=%d records=%d\n",
         ROUNDS, kills, keeps, (int)info.count);
  return 0;
}

int
main(void)
{
  int admin = agent_create(AGENT_TYPE_AGENT, 0, CTX_QUOTA);
  int status = -1;

  if (admin == 0)
    exit(patrol());
  if (admin < 0) {
    fprintf(2, "agentsysadmin: FAIL agent_create\n");
    exit(1);
  }
  if (wait(&status) != admin || status != 0) {
    fprintf(2, "agentsysadmin: FAIL child status\n");
    exit(1);
  }
  printf("agentsysadmin: PASS\n");
  exit(0);
}
