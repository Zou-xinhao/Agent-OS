#include "kernel/param.h"
#include "user/agent.h"
#include "user/user.h"
#include "user/patroltool.h"

#define CHECK(x)                                                               \
  do {                                                                         \
    if (!(x)) {                                                                \
      fprintf(2, "agentevents: FAIL line %d %s\n", __LINE__, #x);              \
      exit(1);                                                                 \
    }                                                                          \
  } while (0)

static void
wait_until_blocked(int pid)
{
  struct agent_info info;
  uint start = uptime();
  do {
    CHECK(agent_info(pid, &info) == 0 && (uint)uptime() - start < 80);
    if (info.loop_state != AGENT_LOOP_WAITING)
      pause(1);
  } while (info.loop_state != AGENT_LOOP_WAITING);
}

// Parent observes WAITING before issuing the late notification. Pipe barriers
// separate this from the pair of pre-wait notifications.
static void
events(void)
{
  int ready[2], release[2], command[2], report[2];
  char token;
  CHECK(pipe(ready) == 0 && pipe(release) == 0 && pipe(command) == 0 &&
        pipe(report) == 0);
  CHECK(agent_watch(AGENT_EVENT_INSPECT) == -1 &&
        agent_unwatch(AGENT_EVENT_INSPECT) == -1);
  int target = agent_create(AGENT_TYPE_AGENT, 0, 4096);
  CHECK(target >= 0);
  if (target == 0) {
    close(ready[0]);
    close(release[1]);
    close(command[0]);
    close(command[1]);
    close(report[0]);
    close(report[1]);
    CHECK(agent_watch(99) < 0 && agent_unwatch(99) < 0);
    int watch = agent_watch(AGENT_EVENT_INSPECT);
    CHECK(watch == AGENT_EVENT_INSPECT &&
          agent_watch(AGENT_EVENT_INSPECT) == watch);
    CHECK(write(ready[1], "r", 1) == 1 && read(release[0], &token, 1) == 1);
    CHECK(agent_wait(0) == AGENT_EVENT_INSPECT && agent_wait(0) == -1);
    CHECK(write(ready[1], "w", 1) == 1);
    CHECK(agent_wait(100) == AGENT_EVENT_INSPECT);
    CHECK(write(ready[1], "c", 1) == 1 && read(release[0], &token, 1) == 1);
    CHECK(agent_unwatch(watch) == 0 && agent_wait(2) == -1 &&
          agent_unwatch(watch) < 0);
    CHECK(write(ready[1], "u", 1) == 1 && read(release[0], &token, 1) == 1);
    exit(0);
  }
  // A second subscribed sibling stays asleep while the first gets notifications.
  int peer = agent_create(AGENT_TYPE_AGENT, 0, 4096);
  CHECK(peer >= 0);
  if (peer == 0) {
    close(ready[0]);
    close(ready[1]);
    close(release[0]);
    close(release[1]);
    close(command[0]);
    close(command[1]);
    close(report[0]);
    close(report[1]);
    CHECK(agent_watch(AGENT_EVENT_INSPECT) == AGENT_EVENT_INSPECT);
    CHECK(agent_wait(200) == AGENT_EVENT_INSPECT && agent_wait(0) == -1);
    exit(0);
  }
  wait_until_blocked(peer);
  int sender = agent_create(AGENT_TYPE_AGENT, 0, 4096);
  CHECK(sender >= 0);
  if (sender == 0) {
    close(command[1]);
    close(report[0]);
    close(ready[0]);
    close(ready[1]);
    close(release[0]);
    close(release[1]);
    while (read(command[0], &token, 1) == 1) {
      int rc;
      if (token == 'p') {
        rc = notify_pid(peer, 1);
      } else if (token == 'x') {
        CHECK(agent_watch(AGENT_EVENT_INSPECT) == AGENT_EVENT_INSPECT);
        CHECK(notify_pid(getpid(), 0) == AGENT_E_ARG && agent_wait(0) == -1);
        struct tool_arg duplicate[] = {{"pid", "1"}, {"pid", "1"}};
        struct tool_arg overflow = {"pid", "2147483648"};
        CHECK(call_tool(TOOL_SEND_MESSAGE, 0, 0) == AGENT_E_ARG);
        CHECK(call_tool(TOOL_SEND_MESSAGE, duplicate, 2) == AGENT_E_ARG);
        CHECK(call_tool(TOOL_SEND_MESSAGE, &overflow, 1) == AGENT_E_ARG);
        int outsider = agent_create(AGENT_TYPE_AGENT, 0, 4096);
        CHECK(outsider >= 0);
        if (outsider == 0)
          exit(notify_pid(target, 0) == AGENT_E_ARG ? 0 : 1);
        int status;
        CHECK(wait(&status) == outsider && status == 0);
        rc = 0;
      } else {
        rc = notify_pid(target, token == 'n');
        if (token == 'u')
          rc = (rc == AGENT_E_ARG) ? 0 : -1;
      }
      CHECK(rc == 0 && write(report[1], "o", 1) == 1);
    }
    exit(0);
  }
  close(command[0]);
  close(report[1]);
  close(ready[1]);
  close(release[0]);
  CHECK(read(ready[0], &token, 1) == 1 && token == 'r');
  CHECK(notify_pid(target, 0) == AGENT_E_ARG); // Ordinary parent.
  CHECK(write(command[1], "xnd", 3) == 3);
  for (int i = 0; i < 3; i++)
    CHECK(read(report[0], &token, 1) == 1);
  CHECK(write(release[1], "g", 1) == 1 && read(ready[0], &token, 1) == 1 &&
        token == 'w');
  wait_until_blocked(target);
  CHECK(write(command[1], "n", 1) == 1 && read(report[0], &token, 1) == 1);
  CHECK(read(ready[0], &token, 1) == 1 && token == 'c');
  CHECK(write(command[1], "d", 1) == 1 && read(report[0], &token, 1) == 1);
  CHECK(write(release[1], "g", 1) == 1 && read(ready[0], &token, 1) == 1 &&
        token == 'u');
  CHECK(write(command[1], "u", 1) == 1 && read(report[0], &token, 1) == 1);
  CHECK(write(release[1], "g", 1) == 1);
  struct agent_info peer_info;
  CHECK(agent_info(peer, &peer_info) == 0 &&
        peer_info.loop_state == AGENT_LOOP_WAITING);
  CHECK(write(command[1], "p", 1) == 1 && read(report[0], &token, 1) == 1);
  close(command[1]);
  close(release[1]);
  for (int i = 0; i < 3; i++) {
    int status;
    CHECK(wait(&status) > 0 && status == 0);
  }
}

int
main(void)
{
  events();
  printf("agentevents: PASS\n");
  exit(0);
}
