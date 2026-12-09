// 多轮自主巡检（任务六 场景B）：Agent 自己拉起两个被监控进程，连续多轮采样
// 系统状态与进程表，按存活预算判定异常并执行处置，最后复核 Context 里的
// 决策链和配额淘汰行为。
#include "kernel/param.h"
#include "user/agent.h"
#include "user/user.h"

#define ROUNDS          3
#define LIVENESS_BUDGET 2 // 连续存活达到该轮数即判定超预算
#define CTX_QUOTA       4096

#include "user/patroltool.h"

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
patrol(int signal_fd)
{
  char note[AGENT_CONTEXT_DATA];
  char *w;
  static struct agent_proc_row rows[NPROC];
  struct agent_info info;
  int gate[2];
  int busy, idle;
  int nrows, round;
  int busy_reaped = 0;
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
    close(signal_fd);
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
    close(signal_fd);
    result = read(gate[0], &ignored, 1);
    close(gate[0]);
    exit(result == 0 ? 0 : 1);
  }

  const char *error = 0;
#define PATROL_FAIL(stage)                                                     \
  do {                                                                         \
    error = stage;                                                             \
    goto cleanup;                                                              \
  } while (0)
  int watch = agent_watch(AGENT_EVENT_INSPECT);
  if (watch < 0)
    PATROL_FAIL("subscribe");
  for (round = 1; round <= ROUNDS; round++) {
    struct agent_system_status status;
    int busy_alive = 0, idle_sleeping = 0;
    int expected = round == 2 ? AGENT_EVENT_INSPECT : AGENT_EVENT_HEARTBEAT;
    if (round == 2) {
      if (write(signal_fd, "!", 1) != 1)
        PATROL_FAIL("request notification");
    } else if (agent_heartbeat_set(2) < 0)
      PATROL_FAIL("heartbeat start");
    int event = agent_wait(100);
    if (event != expected || agent_heartbeat_stop() < 0)
      PATROL_FAIL("wake source");
    printf("agentsysadmin: round %d wake=%s\n", round,
           event == AGENT_EVENT_INSPECT ? "notification" : "heartbeat");
    if (call_tool(TOOL_GET_SYSTEM_STATUS, 0, 0) != sizeof(status))
      PATROL_FAIL("system status reply");
    memmove(&status, reply.data, sizeof(status));

    w = note;
    w = put(w, "round ");
    w = put_int(w, round);
    w = put(w, " status runnable=");
    w = put_int(w, status.processes[AGENT_PROC_RUNNABLE]);
    w = put(w, " sleeping=");
    w = put_int(w, status.processes[AGENT_PROC_SLEEPING]);
    if (context_push(note, w - note) != AGENT_OK)
      PATROL_FAIL("status push");
    printf("agentsysadmin: round %d status runnable=%d sleeping=%d\n", round,
           (int)status.processes[AGENT_PROC_RUNNABLE],
           (int)status.processes[AGENT_PROC_SLEEPING]);

    nrows = query_rows(rows, NPROC);
    if (nrows < 0)
      PATROL_FAIL("query_process");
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
          PATROL_FAIL("kill busy");
        kills++;
        w = note;
        w = put(w, "round ");
        w = put_int(w, round);
        w = put(w, " action=kill pid=");
        w = put_int(w, busy);
        w = put(w, " reason=budget");
        if (context_push(note, w - note) != AGENT_OK)
          PATROL_FAIL("kill push");
        printf("agentsysadmin: round %d action=kill pid=%d reason=budget\n",
               round, busy);

        if (wait(&status) != busy)
          PATROL_FAIL("reap busy");
        busy_reaped = 1;
        nrows = query_rows(rows, NPROC);
        if (nrows < 0)
          PATROL_FAIL("query after kill");
        for (int i = 0; i < nrows; i++)
          if (rows[i].pid == busy)
            PATROL_FAIL("kill verify");

        w = note;
        w = put(w, "round ");
        w = put_int(w, round);
        w = put(w, " kill-verify pid=");
        w = put_int(w, busy);
        w = put(w, " result=gone");
        if (context_push(note, w - note) != AGENT_OK)
          PATROL_FAIL("verify push");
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
        PATROL_FAIL("keep push");
      printf("agentsysadmin: round %d action=keep pid=%d "
             "reason=expected-idle\n",
             round, idle);
    }
  }

  // 一轮都没判定出异常说明进程表没有反映 fork 出来的子进程，直接判失败。
  if (kills == 0) {
    PATROL_FAIL("busy not detected");
  }

  // 复核：决策链应能按最旧到最新完整读回（agent_info 需要传自身 pid）。
  if (agent_info(getpid(), &info) < 0)
    PATROL_FAIL("agent_info");
  int verified = 0;
  for (int i = 0; i < (int)info.count; i++) {
    char buf[AGENT_CONTEXT_DATA];
    int len = context_query(i, buf, sizeof(buf));
    if (len <= 0)
      PATROL_FAIL("history read");
    verified++;
  }
  printf("agentsysadmin: history records=%d verified=%d\n", (int)info.count,
         verified);

  if (agent_unwatch(watch) < 0)
    PATROL_FAIL("unsubscribe");

  // 限额：把 Context 推到容量上限再多写一条，最旧记录应按 FIFO 被淘汰。
  int capacity = (int)(info.quota / AGENT_CONTEXT_RECORD);
  char oldest[AGENT_CONTEXT_DATA];
  int oldest_len = context_query(0, oldest, sizeof(oldest));
  if (oldest_len <= 0)
    PATROL_FAIL("oldest read");
  for (int i = 0; i <= capacity; i++) {
    w = note;
    w = put(w, "quota probe ");
    w = put_int(w, i);
    if (context_push(note, w - note) != AGENT_OK)
      PATROL_FAIL("quota probe push");
  }
  if (agent_info(getpid(), &info) < 0)
    PATROL_FAIL("agent_info after quota");
  if ((int)info.count != capacity)
    PATROL_FAIL("quota capacity");
  char first[AGENT_CONTEXT_DATA];
  int first_len = context_query(0, first, sizeof(first));
  if (first_len == oldest_len && memcmp(first, oldest, first_len) == 0)
    PATROL_FAIL("quota eviction");
  printf("agentsysadmin: quota count=%d evicted=oldest\n", capacity);

cleanup:
  close(gate[0]);
  close(gate[1]);
  close(signal_fd);
  if (error) {
    if (!busy_reaped)
      kill(busy);
    while (wait(0) > 0) {
    }
    return fail(error);
  }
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
  int gate[2];
  if (pipe(gate) < 0)
    exit(fail("notification pipe"));
  int admin = agent_create(AGENT_TYPE_AGENT, 0, CTX_QUOTA);
  if (admin == 0) {
    close(gate[0]);
    exit(patrol(gate[1]));
  }
  if (admin < 0)
    exit(fail("admin create"));
  int notifier = agent_create(AGENT_TYPE_AGENT, 0, CTX_QUOTA);
  if (notifier == 0) {
    char token;
    close(gate[1]);
    exit(read(gate[0], &token, 1) == 1 && notify_pid(admin, 1) == 0 ? 0 : 1);
  }
  close(gate[0]);
  close(gate[1]);
  int ok = notifier > 0;
  if (!ok)
    kill(admin);
  for (int i = 0; i < (notifier > 0 ? 2 : 1); i++) {
    int status;
    if (wait(&status) < 0 || status)
      ok = 0;
  }
  if (!ok)
    exit(fail("child status"));
  printf("agentsysadmin: PASS\n");
  exit(0);
}
