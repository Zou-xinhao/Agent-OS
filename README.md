# Agent-OS

2026 年全国大学生计算机系统能力大赛操作系统设计赛 · 华北区域赛功能挑战赛道 · proj61

我们在 xv6-riscv 上增加了一类 Agent 进程。每个 Agent 有独立的上下文区，可以通过结构化接口查询进程、获取系统状态、读回历史或给同组 Agent 发巡检通知。内核负责隔离、配额和唤醒，巡检程序自己决定何时检查、怎样处置以及记录什么。

| 赛题部分 | 交付状态 |
|---|---|
| 基础任务一至三 | Agent 进程、结构化工具接口、上下文追加与读回、回溯、清空和配额淘汰 |
| 任务四 | 文件属性和文件查询留有接口，当前版本未实现 |
| 任务五 | 心跳与事件订阅、阻塞等待、超时和定向唤醒 |
| 任务六 | 三轮事件驱动巡检、处置复核、上下文回放和两种读取路径的配对测量 |

## 构建

本项目在 Ubuntu 24.04（WSL2）、RISC-V GCC 13.3.0 和 QEMU 8.2.2 上验收。格式检查使用 clang-format 20.1.8。

```sh
sudo apt update
sudo apt install build-essential git gcc-riscv64-linux-gnu qemu-system-misc bc python3 python3-pip
python3 -m pip install --user --break-system-packages clang-format==20.1.8
export PATH="$HOME/.local/bin:$PATH"
make -j4 kernel/kernel fs.img
```

## 演示

在仓库根目录运行 `make qemu`。等 xv6 打印 `$ `，依次在 **xv6 控制台**输入下列命令。

```text
agenttests --named
agentsysadmin
memselftest
mem_bench paired
```

第一条验证三个工具共六轮调用，每轮写入 Context 并读回核对。巡检由心跳、兄弟 Agent 通知、心跳依次唤醒，回收超预算的演示子进程，并检查它已从进程表消失。`memselftest` 覆盖配额、隔离、回收和保护页。最后一条输出同一批记录两种读法的七组计时。退出 QEMU 按 Ctrl+A 再按 X。

[演示视频与录制说明](demo/README.md) · [巡检决策与复现细节](docs/agent-sysadmin.md)

## 复测

```sh
sh tools/demo.sh all
```

脚本从干净构建开始，串行运行 Agent 专项、两种核数的性能对比、完整 xv6 用户态测试和崩溃恢复。每次运行在 `demo/logs/` 下建立日志目录，`results.tsv` 记录各步状态。测试可单独执行，例如 `CPUS=1 ./test-xv6.py agentevents` 或 `./test-xv6.py contextbench`。

[测试报告、原始数据与历史结果](docs/test-report.md)

## 设计与分工

| 角色 | 实际分工 |
|---|---|
| A | Agent 进程、地址空间和 Context、内存优化、Agent Loop |
| B | 工具协议、名称调用、受限巡检通知 |
| C | 用户态巡检、自动化验收、性能测量和交付材料 |

Agent 系统调用占用 23–38，原 xv6 的 `sync` 为 22。内核实现集中在 `kernel/`，测试和巡检程序在 `user/`，构建和复测入口为 `Makefile` 与 `tools/demo.sh`。

本项目基于 MIT PDOS 的 xv6-riscv rev5，上游提交为 [fa2ddcb](https://github.com/mit-pdos/xv6-riscv/commit/fa2ddcb)，项目导入提交为 `4b4d6b2`。保留上游 [LICENSE](LICENSE)。各阶段改动与 AI 使用记录见设计文档。

[设计与来源说明](docs/设计文档.md) · [系统调用与协议](docs/design.md) · [协作规范](docs/协作规范.md)
