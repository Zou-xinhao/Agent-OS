# 场景B：Agent 系统管理员（多轮自主巡检）

`agentsysadmin` 演示 Agent 以系统管理员身份完成一次「感知 → 决策 → 处置 → 记录 → 复核」的闭环。
巡检由 Agent 进程自己在用户态驱动，内核只负责观测接口、进程控制和 Context 记录，符合赛题
「策略在用户态、状态与配额在内核」的分工。

任务五的心跳与事件唤醒当前仍是桩（`agent_heartbeat_set/stop`、`agent_watch/wait/unwatch`
返回 `AGENT_E_NOSYS`），因此本演示用 `pause(1)` 做轮次间隔；等事件机制落地后，把这一行换成
`agent_wait` 即可，巡检循环和决策逻辑不变。

## 巡检流程

Agent 先用 `fork` 拉起两个自己的被监控进程，再连续跑 `ROUNDS` 轮：

| 被监控进程 | 行为 | 预期 |
|---|---|---|
| `busy` | 只调用 `uptime()` 的忙等循环，不会自己退出 | 连续存活超过预算 → 判定失控 |
| `idle` | 阻塞在管道 `read` 上 | 处于 `sleeping` → 正常，保留 |

每轮做四件事：

1. `get_system_status` 取系统快照（`runnable` / `sleeping` 计数）；
2. `query_process`（不带过滤）取整张进程表，按 pid 匹配两个被监控进程；
3. 按决策表处置；
4. 把本轮观测和决策写进自己的 Context。

处置之后立即 `wait` 回收，并重新查询进程表确认 pid 已经消失，才算处置生效。

## 决策表

| 观测 | 判据 | 决策 | 写入 Context 的记录 |
|---|---|---|---|
| `busy` 存活轮数 < 预算 | 尚未超时 | 继续观察 | — |
| `busy` 存活轮数 ≥ `LIVENESS_BUDGET` | 超预算 | `kill(busy)` | `round N action=kill pid=P reason=budget` |
| 处置后进程表仍有该 pid | 处置失败 | 判 FAIL | — |
| 处置后 pid 消失 | 处置生效 | 记录复核结果 | `round N kill-verify pid=P result=gone` |
| `idle` 状态为 `sleeping` | 预期休眠 | 保留，不打扰 | `round N action=keep pid=P reason=expected-idle` |
| 能读到进程表但没有 `busy` | 感知失效 | 判 FAIL | — |

## 参数与两道限额

| 参数 | 值 | 作用 |
|---|---|---|
| `ROUNDS` | 3 | 巡检轮数 |
| `LIVENESS_BUDGET` | 2 | 连续存活多少轮判定超预算 |
| `CTX_QUOTA` | 4096 | Context 配额，即 16 条 256 字节记录 |

Context 配额是第二道限额：决策链写完后再写入 `capacity + 1` 条探测记录，内核按 FIFO 淘汰最旧
记录，记录数稳定在 16，`context_query(0)` 读到的已不是最早那条。这样同时验证了任务三的
「满时覆盖最旧」语义。

## 实际输出

```
agentsysadmin: round 1 status runnable=1 sleeping=3
agentsysadmin: round 1 action=keep pid=6 reason=expected-idle
agentsysadmin: round 2 status runnable=1 sleeping=4
agentsysadmin: round 2 action=kill pid=5 reason=budget
agentsysadmin: round 2 kill-verify pid=5 result=gone
agentsysadmin: round 2 action=keep pid=6 reason=expected-idle
agentsysadmin: round 3 status runnable=0 sleeping=4
agentsysadmin: round 3 action=keep pid=6 reason=expected-idle
agentsysadmin: history records=8 verified=8
agentsysadmin: quota count=16 evicted=oldest
agentsysadmin: summary rounds=3 kills=1 keeps=3 records=16
agentsysadmin: PASS
```

进程计数和 pid 随调度变化，测试只断言格式和关键字段：轮次、处置动作、复核结果、记录数与
`PASS`。

## 复现

```bash
make kernel/kernel fs.img
./test-xv6.py agentsysadmin
```

也可以 `make qemu` 后在 `$` 提示符输入 `agentsysadmin` 手工观察。退出 QEMU 用 Ctrl+A 再按 X。

## 验证记录

2026-11-29 在 WSL2 Ubuntu 24.04、RISC-V GCC 13.3.0、QEMU 8.2.2 上构建并运行，输出与上面一致；
同轮回归里 `agenttests`、`agent_demo`、`usertests` 均通过。详见 [测试报告](test-report.md)。
