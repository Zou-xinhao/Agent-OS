# Agent-OS 系统调用与工具协议

Agent-OS 在 xv6-riscv 内核中提供 Agent 进程、结构化工具调用与上下文路径。Agent 的策略和循环由用户程序执行，内核管理地址空间、配额、路径元信息及工具访问。

```mermaid
flowchart LR
    A[用户态 Agent] -->|系统调用| K[Agent 内核接口]
    A -->|直接读写| C[用户态 Context 区]
    K --> P[PCB 与页表]
    K --> T[四个结构化工具]
    K -->|受配额约束的记录写入| C
```

## Agent 进程

`agent_create(1, interval, quota)` 复用 xv6 子进程创建路径。父进程返回子 PID，子进程返回 0。类型、心跳间隔、Context 配额及 Loop 状态写入子进程的 PCB，子进程在初始化完成后才进入可运行状态。心跳间隔须为非负数，配额须为 4096–65536 字节且按页对齐。失败返回 -1。

Context 位于 `[AGENT_CONTEXT_BASE, AGENT_CONTEXT_TOP)`。上界是 `TRAPFRAME - PGSIZE`，下界从该上界向下预留最大配额 64 KiB。上方一页隔开 Context 和陷入帧，下方一页隔开 Context 和堆。实际可用范围从下界开始按进程配额截断。内核在首次访问时映射可读写、不可执行的页。占用低于 75% 时逐页提交，达到该阈值后最多一次提交 4 页。eager 与 lazy `sbrk` 均遵守堆上限。

普通 `fork` 创建普通进程，`agent_create` 创建拥有空 Context 的 Agent。成功 `exec` 释放旧 Context 并恢复普通进程，失败的 `exec` 保留原状态。进程回收时释放已映射的页。

`agent_info(pid, &info)` 查询自身或直属 Agent 子进程。查询成功返回 0，失败返回 -1。只有查询自身时，`context_base` 才是可用地址。Agent 可设定或停止心跳。初始间隔大于 0 时，从子进程变为可运行时开始计时。

## 上下文路径

`kernel/agent_abi.h` 定义用户态可访问的布局。Context 由 256 字节记录组成，每条记录含 tick、长度与最多 240 字节的数据。`agent_info` 返回槽位数量所需的配额，以及逻辑头位置和有效记录数。逻辑索引 `i` 的槽位为 `(head + i) % (quota / 256)`。

| 系统调用 | 成功行为 |
|---|---|
| `context_push(data, len)` | 接受 1–240 字节摘要，追加记录，区满时按 CLOCK 选择淘汰槽位，返回 0 |
| `context_query(index, buf, len)` | 按环形区当前逻辑头的零基索引查询，复制数据并返回实际字节数 |
| `context_rollback(n)` | 从末尾移除最近 n 条记录，n 可为 0，返回 0 |
| `context_clear()` | 重置逻辑路径，返回 0 |

仅通过 `context_query` 和 `read_context` 读回时设置引用位。区满后，从当前逻辑头开始扫描。遇到引用位置位的记录时清位并继续，到未引用槽位时覆盖，并把逻辑头移到下一槽位。用户态直读不会更新引用位。读回和回溯以当前逻辑顺序为准。

回溯和清空更新有效记录范围，保留页用于后续写入。用户态可直接读写记录，内核从 PCB 的可信长度表取得复制长度。记录中的摘要与时间戳可由所属 Agent 修改。用户态负责决定何时把工具请求和结果摘要写入路径。

## 工具协议

`kernel/agent_proto.h` 定义 12 字节请求头和 12 字节响应头。使用 RISC-V 64 小端字节序。请求由头、全部键值长度描述符、按顺序排列的键和值字节组成。键和值不带 NUL，`flags` 须为 0，`payload_len` 须与实际字节数相符。响应数据紧跟头部，解码时复制到按类型对齐的对象。

旧请求直接填写数字 `tool_id`，最多携带两个原有参数。按名称调用时将 `tool_id` 置为 `TOOL_BY_NAME`（0），第一对键值必须为 `tool` 和工具名称，后面接原有参数。`argc` 包含名称键值对，因此范围为 1–3。名称大小写敏感，且是非空、没有 NUL 的字节串。例如，按名称筛选运行中的 Agent 进程时，长度描述符对应 `tool=query_process`、`status=running`、`type=agent`。所有长度描述符仍集中在字节数据之前。保留原有数字 ID 和响应头布局。

缺失、重复或错位的 `tool` 选择器、空名称、名称内含 NUL 或畸形请求返回 `AGENT_E_ARG`。结构合法但名称未注册时返回 `AGENT_E_TOOL`。无论用数字还是名称选定工具，后续参数都按同一套规则验证。

| 编号 | 工具与参数 | 响应数据 |
|---|---|---|
| 1 | `query_process`，可选 `status` 和 `type`。状态为 `used`、`sleeping`、`runnable`、`running` 或 `zombie`，类型为 `ordinary` 或 `agent` | `agent_proc_row` 数组，允许为空 |
| 3 | `read_context`，必填十进制无符号 `index` | 当前 Agent 的一条 `agent_record` |
| 4 | `send_message`，必填正十进制整数 `pid` | 成功时没有响应负载 |
| 5 | `get_system_status`，无参数 | `agent_system_status`，含 uptime 和各状态进程计数 |

`tool_list(0, 0)` 查询工具清单所需长度，随后传入缓冲区可读取按行排列的工具编号、名称和参数说明，返回字节数不含 NUL。`tool_call` 成功返回 0，失败返回协议定义的负错误码。响应头可写时同步输出工具错误状态，失败响应的数据长度为 0。进程信息按条加锁读取，系统状态是巡检期间的采样。

## 复现与验证

环境为 Ubuntu 24.04（WSL2）、RISC-V GCC 13.3.0、QEMU 8.2.2 和 clang-format 20.1.8。

```bash
make kernel/kernel fs.img
./test-xv6.py agenttests
./test-xv6.py usertests
./test-xv6.py crash
```

`agenttests` 核对普通父进程和 Agent 子进程共存、三个工具的六轮调用和上下文直读，并覆盖非法请求、环形回绕、超额淘汰、回溯、清空、地址空间隔离、`fork`、`exec`、`sbrk` 和 2048 次最大配额的创建与回收。它在 shell 中输出轮次和 PASS 或 FAIL，自动化入口据此判定结果。

2026-11-23 的本地验证通过了 clang-format 检查和内核与镜像构建。QEMU 专项测试输出六轮记录和 `agenttests: PASS`，xv6 完整回归输出 `ALL TESTS PASSED`，日志恢复及两项孤儿 inode 恢复均输出 `OK`。最终协议修正后重新运行了 Agent 专项测试。

## GitLab 基线集成

早期内存骨架（GitLab MR !1）与新版基础功能曾各自实现 Agent 进程与 Context。
集成以新版共享 ABI 为准，保留队员移植的每核页缓存和 Context 惰性批量分配。
历史设计及其验收结果保存在 [模块 A 骨架说明](agent-mem-skeleton.md)。
本版可通过 `./test-xv6.py agentdemo` 运行迁移到统一 ABI 的模块 A 演示。退出回收压力测试会主动访问每个预留页，再确认进程退出时全部回收。

合并候选版本已在 WSL2 Ubuntu 24.04、RISC-V GCC 13.3.0、QEMU 8.2.2 上通过构建和 clang-format 检查。QEMU 的 `agenttests` 六轮调用和全配额访问回收、`agentdemo`、完整 `usertests` 及三组崩溃恢复用例均通过。队员的内存移植与注释提交保留原作者和提交，冲突协调与验收由 Codex 辅助完成。

### 巡检通知工具

`tool_list` 公布 `4 send_message pid:uint`。数字模式传一对 `pid`，名称模式依次传 `tool=send_message` 和 `pid`。PID 使用正的十进制 int，缺少、重复、溢出或多余的参数返回 `AGENT_E_ARG`。成功返回 0，响应头的 `data_len` 为 0。用户缓冲区按原协议校验，响应头可写后才投递事件。

接收者必须已订阅巡检事件，且与发送方是不同的兄弟 Agent。两者拥有同一创建者和当前父进程。对自身、普通进程、其他家庭、已退出或已注销的目标均返回 `AGENT_E_ARG`。发送方只能触发固定事件号 2，接收方用 `agent_wait` 消费通知。

## 心跳与事件

`agent_watch(AGENT_EVENT_INSPECT)` 返回订阅号 2，重复订阅返回相同的编号。`agent_unwatch(2)` 注销订阅并清除待处理通知。每类待处理事件至多保留一个。Agent 调用 `agent_wait` 取出事件或进入阻塞，巡检通知和心跳同时待取时先返回巡检通知。已有等待结果由对应唤醒来源锁存。详细边界和测试见 [心跳与事件](agent-heartbeat.md)。

系统调用 36–38（`file_setattr`、`file_getattr`、`file_query`）返回 `AGENT_E_NOSYS`。`query_file` 保留工具编号 2，当前未注册。
