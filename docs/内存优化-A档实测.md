# 内存路径 A 档优化：实测记录

> 分支 `feat/a-mem-opt`（基线 `gh/a-proc` = `1fd1583`）｜环境 WSL2 Ubuntu 24.04 + qemu-system-riscv64 8.2｜2026-11-28

## 1 改了什么

| 编号 | 改动 | 位置 | 为什么快 / 省 |
|---|---|---|---|
| A1 | 删掉 `uvmalloc()` 与 `vmfault()` 里紧跟 `kalloc()` 的 `memset(mem, 0, PGSIZE)` | `kernel/vm.c` | `kalloc()` 就是 `kalloc_clean()`（`kalloc_dirty()` + 清零），每分配一页少一次 4 KiB 写 |
| A2 | `ctx_commit()` 首触只提交 1 页；记录填充到 75% 后一次提交 4 页 | `kernel/agent_ctx.c`（`CTX_COMMIT_WARM 75`、`ctx_commit_pages()`） | 空闲 Agent 不再占着 64 KiB；短命 Agent 的创建成本从 16 页降到 0 页 |
| A3 | push 用 `walkaddr()` 直写物理页，query 直接从物理地址 `copyout` 数据区 | `kernel/agent_ctx.c` | 每次 push 少一次 128 B 的中间缓冲拷贝（`CTX_DATA_OFF = 16`） |
| 前置 | `mcounteren` 放开 CY/TM/IR（`kernel/start.c`），`scounteren` 放开 U 态读计数器（`kernel/main.c`、`kernel/riscv.h`） | 三个文件 | 没有它用户态 `rdtime` 会触发 `scause 2`（非法指令），A4 无从测量 |

**A3 踩过的坑（值得记住）**：`walkaddr()` 返回的是**页基址**，不是 `va` 对应的地址，必须自己加页内偏移 `va & (PGSIZE - 1)`。漏掉偏移时所有 push 都落到 slot 0，`agenttests` 第 1 轮就报 `record->len` 不符（34 被覆盖成 35），症状是"数据都在，但位置全错"。

## 2 验证结果

| 项目 | 结果 |
|---|---|
| `make -j4` | 通过（`kernel/kernel` 342,080 B，仅 RWX LOAD segment 警告） |
| `make fs.img` | 通过（2,048,000 B） |
| `test-xv6.py agenttests` | `agenttests: PASS`（6 轮工具+上下文、心跳、FIFO、隔离、2048 次创建回收） |
| `test-xv6.py usertests` | `ALL TESTS PASSED`（含 lazy_alloc / kernmem / sbrkfail，A1 改动无回归） |
| `mem_bench` | `mem_bench: OK`，五条路径都有 p50/p99 |

## 3 确定性证据：Context 页提交序列

在 `ctx_commit()` 里临时加 `printk`（已回滚，未进提交），跑一次 `mem_bench` 的 1000 次 push：

```
probe-commit added=1 count=0
probe-commit added=1 count=16
...
probe-commit added=1 count=176
probe-commit added=4 count=192     <- 75% 水位（192/256）触发批量
```

12 次单页 + 1 次四页 = **16 页 = 64 KiB**，与 quota 精确吻合。基线在 `forkproc()` 里 eager `uvmalloc(quota)`，创建即占 16 页——**2048 次 create/exit 的用例在基线里要反复分配回收 32,768 页，现在 0 页**。

## 4 计时（`mem_bench`，1 tick = 100 ns）

交替跑 3 轮取最小值（每轮是一次全新 `make qemu`，QEMU TCG 模拟，宿主机为共享的 WSL2）：

| 指标 | 基线 `1fd1583`（min） | A 档（min） | 变化 |
|---|---|---|---|
| push_batch（1000 次平均） | 24.28 µs | 25.52 µs | +5%（噪声内） |
| query_batch（1000 次平均） | 24.75 µs | 22.74 µs | −8%（噪声内） |
| create（单次，100 次 p50） | 137.9 µs | 175.0 µs | 噪声内（见下） |
| fault（触碰新页 p50） | 0.30 µs | 0.40 µs | 噪声内 |

**结论要实话实说**：这组数字测不出 A 档的收益，原因是 QEMU TCG 下**一次系统调用本身约 25 µs**，把 µs 级的省拷贝完全淹没；同一版本连续两次测量能差 40%（24 µs ↔ 59 µs），宿主机负载是主噪声源。A3 省下的一次 128 B 拷贝理论上不到 1%，在这个噪声里没有意义。

能站住的量化证据是第 3 节的**页数**（确定性、可复现），以及代码层面的 A1（每页少一次 4 KiB 清零）。要拿到可信的时间数，需要满足其一：

1. 用 `-icount shift=0` 跑 QEMU（把时间绑到指令数，去掉宿主机抖动）；
2. 真机（比赛要求的实物演示环境）；
3. 把每组样本量提到 10^5 并取最小值，仍只能看趋势。

## 5 复现方式

```sh
cd /home/Ivancoco/dev-check    # 分支 feat/a-mem-opt
make clean && make -j4 && make fs.img
make qemu                      # 进 shell 后：
$ agenttests                   # 期望 agenttests: PASS
$ mem_bench                    # 期望 mem_bench: OK + 5 行 bench
$ usertests                    # 期望 ALL TESTS PASSED（约 4 分钟）
```
