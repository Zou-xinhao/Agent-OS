# 测试报告（C：验证与交付）

本报告只覆盖 C 负责的验收范围：Agent 用户态接口、工具调用协议、Context 路径、场景B 系统管理员
场景，以及 xv6 原有功能的回归。内核实现本身的单元级检查由 A、B 各自负责。

## 1. 环境

| 组件 | 版本 |
|---|---|
| 宿主 | Windows 11 + WSL2 |
| 发行版 | Ubuntu 24.04 |
| riscv64-linux-gnu-gcc | 13.3.0 |
| qemu-system-riscv64 | 8.2.2 |
| clang-format | 20.1.8（`make fmt` 用） |

## 2. 用例矩阵

测试入口统一为 `./test-xv6.py <name>`：脚本启动 QEMU、在 xv6 shell 里执行对应程序、按行匹配
输出并以退出码判定结果，避免手工敲命令带来的复现差异。

| 编号 | 用例 | 覆盖内容 | 结果 |
|---|---|---|---|
| T1 | `agenttests` | 普通父进程与 Agent 子进程共存；三个工具各两轮共六轮结构化调用；`context_push/query` 与映射区直读比对；FIFO 回绕、超额淘汰、回溯、清空；地址空间隔离；`fork`/`exec`/`sbrk` 语义；2048 次最大配额创建与回收 | PASS |
| T2 | `agent_demo` | Context 区自检（基址、大小、空闲页、淘汰计数） | PASS |
| T3 | `agentsysadmin` | 场景B：3 轮自主巡检、超预算判定、`kill` 处置与 `wait` 回收、处置后复核、决策链读回、Context 配额淘汰 | PASS |
| T4 | `usertests` | xv6 原有用户态全量回归 | ALL TESTS PASSED |
| T5 | `crash` | 日志崩溃恢复、孤儿文件 inode 恢复（`forphan` / `dorphan`） | 见第 4 节 |
| T6 | `agentnamed` | 按工具名称调用（B 的名称协议） | PASS（12-03 起） |
| T7 | `agentevents` | 心跳、订阅合并与定向唤醒 | PASS |
| T8 | `memselftest` / `ctxclock` | 配额淘汰、回滚、隔离、回收；CLOCK 二次机会 | PASS |

## 3. 复现

```bash
make kernel/kernel fs.img
./test-xv6.py agenttests
./test-xv6.py agentnamed
./test-xv6.py agentdemo
./test-xv6.py agentevents
./test-xv6.py agentsysadmin
./test-xv6.py memselftest
./test-xv6.py ctxclock
./test-xv6.py usertests
./test-xv6.py crash
```

## 4. 结果摘要

2026-11-29，在 `feat/c-test` 的代码上重新构建并运行：

```
agenttests: PASS
agent_demo: PASS
agentsysadmin: PASS
usertests: ALL TESTS PASSED
```

`agentsysadmin` 的完整输出见 [场景B 说明](agent-sysadmin.md)，关键行：

```
agentsysadmin: round 2 action=kill pid=5 reason=budget
agentsysadmin: round 2 kill-verify pid=5 result=gone
agentsysadmin: history records=8 verified=8
agentsysadmin: quota count=16 evicted=oldest
agentsysadmin: summary rounds=3 kills=1 keeps=3 records=16
agentsysadmin: PASS
```

## 5. 历史阻塞项：`agentnamed`（已解除）

11 月 29 日，`agentnamed` 在 `feat/c-test` 上失败：

```
agenttests: FAIL line 107: call_selected(TOOL_QUERY_PROCESS, named ? "query_process" : 0, ...) == AGENT_OK
```

原因是当时内核 `kernel/agent_tool.c` 只按数字 `tool_id` 分发，没有名称解析。12 月 3 日 B 的
`1d8cb36` / `ffabf46` 合入后，该用例已通过并纳入 CI；本节保留失败记录，便于追溯。

## 6. 11 月 29 日结论与遗留

- C 负责的基础任务验收（T1、T2、T4）与场景B（T3）全部通过。
- 当时场景B 是用户态轮询实现；12 月 3 日起已改为事件驱动（心跳 + 兄弟 Agent 通知），
  见第 7 节。
- 演示视频与截图尚未产出；`demo/` 目录需要按周补充 30 秒素材。
- `README.md` 的团队姓名仍需补齐后作为最终提交快照。

## 7. 12 月 3 日第三轮联调

B 的名称调用和通知工具已与 A 的事件等待、C 的自动巡检集成。`agentnamed` 已通过并纳入 CI。单核、三核分别运行 `agentevents` 和 `agentsysadmin` 均通过，三核另通过 `agenttests` 和 `agentdemo`。巡检实测顺序是心跳、兄弟 Agent 通知、心跳，回收一个超预算子进程并读回八条历史记录。[演示和复现命令](agent-sysadmin.md)

本轮完整回归对应源码 `7b15fde`，其中 A 为 `e446a48`，B 为 `5d5f052`。Codex 在 WSL2 Ubuntu 24.04 上用 clang-format 20.1.8、RISC-V GCC 和 QEMU 执行了以下命令。

```sh
make fmt && git diff --exit-code
make clean && make -j6 kernel/kernel fs.img
for harts in 1 3; do
  CPUS=$harts ./test-xv6.py agentevents || exit 1
  CPUS=$harts ./test-xv6.py agentsysadmin || exit 1
done
CPUS=3 ./test-xv6.py agentnamed
CPUS=3 ./test-xv6.py agenttests
CPUS=3 ./test-xv6.py agentdemo
CPUS=3 ./test-xv6.py usertests
CPUS=3 ./test-xv6.py crash
```

格式检查和干净构建通过。事件与巡检在两种核数下均报告 PASS，名称和数字调用各完成六轮，Context 演示通过。完整 `usertests` 输出 `ALL TESTS PASSED`；日志、普通文件孤儿和目录孤儿的恢复用例均通过。

## 8. 12 月 4 日提交前复核

在 `b4479d9`（C 分支最新）上重新全量构建并跑完 C 的验收集合：

```sh
make -j4 kernel/kernel
make fs.img
./test-xv6.py agenttests
./test-xv6.py agentnamed
./test-xv6.py agentdemo
./test-xv6.py agentevents
./test-xv6.py agentsysadmin
./test-xv6.py memselftest
./test-xv6.py ctxclock
./test-xv6.py usertests
```

结果：`agenttests: PASS`、`agentnamed: PASS`、`agent_demo: PASS`、`agentevents: PASS`、
`agentsysadmin: PASS`、`memselftest: OK`、`ctxclock: OK`、`usertests: ALL TESTS PASSED`。
本轮没有新增失败项，可以按此快照推送。

## 9. 12 月 8 日第四轮 Context 性能与冻结回归

本轮从比赛 GitLab `dev`（`0643aa2`）构建候选源码。本地合并提交为 `d81a181014f13c676c2bb67a1fb2453991168b16`，基准代码提交为 `557606ee2271989423e9b6842e75dfb0ffaf9129`。比赛 `dev` 已包含第三轮的 A、B、C。A 分支上的新保护页和 `memstress` 仍待评审。

### 配对测量

同一个 Agent 写入 64 条 Context 记录，每条载荷 128 字节。计时前逐条比较两种读取结果的所有字节，并按预期数据核对索引顺序。每次测量预热两条路径，之后做 7 组配对试验。每组让两条路径各读取同一批记录 64 遍（共 4,096 次），都复制 128 字节到同一大小的用户缓冲区，核对累计校验值。相邻组交换先测的路径。运行期间保留原记录。

计量单位是 QEMU RISC-V `rdtime` 计数。表中耗时是各路径七个批次的中位数，倍率用同一配置下的两个中位数相除。测量涵盖该模拟器里的批量读回、数据复制和系统调用往返。耗时受宿主机负载和 QEMU 配置影响。

| QEMU hart 数 | 映射直读中位数 | `context_query` 中位数 | 系统调用耗时 / 直读耗时 |
|---|---:|---:|---:|
| 1 | 7,905 | 647,103 | 81.86× |
| 3 | 7,700 | 659,018 | 85.59× |

七组样本、先后顺序及校验值见 [单核原始输出](evidence/round4-context-1hart.txt) 和 [三核原始输出](evidence/round4-context-3hart.txt)。

### 复现和回归

Codex 在 WSL2 Ubuntu 24.04 使用 RISC-V GCC 13.3.0、QEMU 8.2.2 和 clang-format 20.1.8。基准由 `mem_bench paired` 执行，原来的 `mem_bench` 入口仍运行内存路径微基准。

```sh
make fmt && git diff --exit-code
make clean && make -j6 kernel/kernel fs.img
for harts in 1 3; do
  CPUS=$harts ./test-xv6.py contextbench || exit 1
  CPUS=$harts ./test-xv6.py agentevents || exit 1
done
for suite in agentnamed agenttests agentdemo agentsysadmin ctxclock memselftest usertests crash; do
  CPUS=3 ./test-xv6.py "$suite" || exit 1
done
```

格式检查和干净构建均通过。单核与三核的 `contextbench`、`agentevents` 均通过。三核的数字与名称调用各完成六轮，Context 演示、自动巡检、CLOCK 淘汰、配额和隔离测试均通过。完整 `usertests` 输出 `ALL TESTS PASSED`，日志恢复、普通文件孤儿恢复和目录孤儿恢复均通过。此版本作为本轮冻结候选，记录与源码一起交接。

## 10. 12 月 11 日最终候选验收

比赛基线为 GitLab `dev` 的 `449412a`，实测源码为 `efbec79954d2eadf18a66dced1a2add482c4794c`。在 WSL2 Ubuntu 24.04 的独立干净检出中，从仓库外目录用 `sh /path/to/agent-os/tools/demo.sh all` 运行验收。工具链为 RISC-V GCC 13.3.0、QEMU 8.2.2、Python 3.12.3、clang-format 20.1.8。

| 检查 | 实测结果 |
|---|---|
| 工具链、格式和构建 | 格式检查通过，内核和文件系统镜像成功构建 |
| 单核与三核 | 事件投递、自动巡检和配对性能用例均通过 |
| 三核 Agent 功能 | 数字与名称调用均完成六轮，Context 演示、配额与保护页、CLOCK 和内存压力专项均通过 |
| xv6 完整回归 | `ALL TESTS PASSED` |
| 崩溃恢复 | 日志恢复、普通文件孤儿恢复、目录孤儿恢复均通过 |

用替代命令模拟 clang-format 版本 21.0.0，脚本返回非零并停在构建前。日志记录每一步的单独退出码。 [执行清单](evidence/final/results.tsv) · [格式版本负例](evidence/final/format-reject.txt) · [完整用户态回归](evidence/final/3-usertests.txt) · [崩溃恢复](evidence/final/3-crash.txt)

### 最终候选的 Context 读回性能

同一 Agent 在两条路径中读取同一批 64 条记录，每条载荷 128 字节。计时前逐字节核对，七组配对中交换测试顺序，每条路径每组完成 4,096 次复制。表中为七组的中位数，单位是 QEMU `rdtime` 计数。倍率为系统调用耗时除以直读耗时。

| QEMU hart 数 | 映射区直读 | `context_query` | 耗时比 |
|---|---:|---:|---:|
| 1 | 7,714 | 653,241 | 84.68× |
| 3 | 8,236 | 646,594 | 78.51× |

上述数据为最终验收批次的测量。录制时再次独立运行了同一基准，视频中的数字以对应串口为准。 [单核原始数据](evidence/final/1-contextbench.txt) · [三核原始数据](evidence/final/3-contextbench.txt) · [录制说明](../demo/README.md)
