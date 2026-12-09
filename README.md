# Agent-OS：面向 AI 智能体的操作系统内核

2026 全国大学生计算机系统能力大赛 · 操作系统设计赛 · 华北区域赛 · 功能挑战赛道 · 赛题 proj61

在 xv6-riscv（rev5）上实现 Agent 进程、结构化工具调用与上下文路径，并提供心跳与事件驱动的 Agent Loop；「Agent 系统管理员」场景以事件驱动巡检落地。文件属性扩展（任务四）仍是桩，作为加分项留待后续。

> 一句话：让内核不仅能跑进程，还能"知道有个 Agent 在用工具、并且记得它刚才用过什么"。

---

## 团队

| 角色 | 姓名 | 负责 | 主要文件 |
|---|---|---|---|
| A 内核进程主线（组长） | | 任务一 / 任务三 / 任务五 | `kernel/proc.c` `kernel/vm.c` `kernel/trap.c` `kernel/sysproc.c` `kernel/agent_ctx.c` |
| B 内核接口与文件系统 | | 任务二 / 任务四（加分） | `kernel/syscall.c` `kernel/sysfile.c` `kernel/fs.c` `kernel/file.c` `kernel/agent_proto.h` `kernel/agent_tool.c` |
| C 验证与交付 | | 测试 / 用户态 Agent / 任务六场景B / 文档视频 | `user/` `scripts/` `docs/` `README.md` |

---

## 环境（三人必须一致）

| 组件 | 版本 | 说明 |
|---|---|---|
| 宿主 | Windows 11 + WSL2 | 代码放 `~/agent-os`，不要放 `/mnt/d` |
| 发行版 | Ubuntu 24.04 | |
| gcc | riscv64-linux-gnu-gcc 13.3.0 | |
| QEMU | qemu-system-riscv64 8.2.x | 包名 `qemu-system-misc` |
| GDB | gdb-multiarch 15.x | |

```bash
sudo apt update && sudo apt install -y build-essential git gdb-multiarch \
    qemu-system-misc gcc-riscv64-linux-gnu binutils-riscv64-linux-gnu bear
bash scripts/check-env.sh          # 版本自检，三人输出必须一致
```

环境不一致的兜底：`docker build -t agent-os . && docker run -it -v $PWD:/work agent-os`
（VS Code 里也可直接用 `.devcontainer/` 的 Reopen in Container）。

---

## 快速开始

```bash
# 从含有基础任务实现的检出目录运行
make qemu          # 看到 "xv6 kernel is booting" 和 $ 提示符即成功
```

调试：

```bash
make qemu-gdb        # 另开一个终端
gdb-multiarch -x .gdbinit
(gdb) b sys_tool_call
(gdb) c
```

基础任务的 QEMU 验收命令：

```bash
make kernel/kernel fs.img
./test-xv6.py agenttests      # 六轮结构化调用、上下文和进程生命周期
./test-xv6.py agentnamed      # 按工具名称调用（名称协议）
./test-xv6.py agentdemo       # Context 区自检
./test-xv6.py agentevents     # 心跳、订阅与定向唤醒
./test-xv6.py agentsysadmin   # 场景B：事件驱动巡检与处置
./test-xv6.py memselftest     # Context 配额、回滚、隔离与回收
./test-xv6.py ctxclock        # CLOCK 二次机会淘汰
./test-xv6.py mem_bench       # 内存分配基准（A 档优化对比）
./test-xv6.py contextbench    # Context 直读与系统调用配对测量
./test-xv6.py usertests       # xv6 用户态回归测试
./test-xv6.py crash           # 文件系统崩溃恢复测试
```

也可运行 `make qemu`，在 xv6 shell 中输入 `agenttests`，看到六轮记录和 `agenttests: PASS`。从串行控制台退出 QEMU 用 Ctrl+A，再按 X。

---

## 目录结构

```
kernel/       内核：proc/vm/trap/syscall/fs + 新增 agent_ctx.c agent_tool.c
user/         用户态：shell、Agent 示例程序、巡检与测试程序
docs/         设计文档、测试报告、场景说明、提交计划
scripts/      环境检查脚本
mkfs/         文件系统镜像工具
Makefile
```

---

## 文档

| 文档 | 内容 |
|---|---|
| [设计文档](docs/设计文档.md) | 基座与增量、内核机制、量化与 AI 使用声明 |
| [设计说明](docs/design.md) | 基础任务的接口语义与验收口径 |
| [测试报告](docs/test-report.md) | 用例矩阵、环境与回归结果 |
| [场景B 说明](docs/agent-sysadmin.md) | 巡检流程、决策表与限额 |
| [心跳与事件](docs/agent-heartbeat.md) | 订阅、合并与定向唤醒 |
| [名称协议验收](docs/agent-named-acceptance.md) | 按名称调用工具的用例 |
| [提交计划](docs/提交计划.md) | 分批次提交与截止时间安排 |
| [协作规范](docs/协作规范.md) | 分支模型、提交与 MR 规范 |
| [性能原始数据](docs/evidence/) | 第四轮 Context 配对测量的单核/三核输出 |

---

## 任务与模块对应

| 赛题任务 | 权重 | 实现位置 | 负责人 |
|---|---|---|---|
| 任务一 Agent 进程与地址空间 | 基础 40% | `proc.h/ proc.c/ sysproc.c/ vm.c` | A |
| 任务二 结构化交互接口 | 基础 40% | `agent_proto.h/ agent_tool.c/ syscall.c` | B |
| 任务三 上下文路径管理 | 基础 40% | `agent_ctx.c/ proc.c` | A |
| 任务四 文件系统扩展（属性） | 进阶 35% | `fs.c/ sysfile.c`（桩，加分项） | B |
| 任务五 Agent Loop 机制 | 进阶 35% | `proc.c/ agent_ctx.c`（心跳 + 事件） | A |
| 任务六 场景B Agent 系统管理员 | 综合 25% | `user/agentsysadmin.c` `user/agentevents.c`（事件驱动巡检） | C |

原有 `sync` 使用系统调用编号 22，Agent 扩展使用 23–38。基础任务的用户态接口及数据布局见 [设计文档](docs/design.md)。调整共享接口前请按团队的协作规范协调。

---

## 参考与借鉴声明

本项目基于 MIT PDOS 的 xv6-riscv（rev5，commit `fa2ddcb`），其许可证与版权声明保留在
`LICENSE` 与源码头注释中。在此基础上新增的 Agent 相关模块、系统调用与文档均为本队原创；
如有引用第三方代码或思路，会在对应文件头部与本表登记。

| 来源 | 用途 | 增量 |
|---|---|---|
| xv6-riscv rev5 (MIT) | 教学内核基底 | 全部 Agent 扩展为新写 |
| | | |
