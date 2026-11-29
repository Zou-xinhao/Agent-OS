# B2：Context 淘汰从 FIFO 升级为 CLOCK（二次机会）

> 分支 `feat/a-mem-opt`｜2026-11-28｜改动 3 个内核文件 + 1 个自检程序

## 1 为什么要改

原实现是纯 FIFO：区满就把 `head` 那格覆盖掉，`head` 前移一格。问题在于**"最老"不等于"最没用"**——一个 Agent 刚读过的第一条记录（比如它自己的任务目标）恰恰最该留下，却排在队首第一个被覆盖。

## 2 算法

每个格子一个**引用位**（`struct proc.agent_ref[256]`，每进程 256 B）：

- `context_query()` / `agent_read_record()` 读到某一格 → 置该格引用位为 1；
- `context_push()` 区满时，从 `head` 开始扫：
  - 引用位是 0 → **淘汰它**，把新记录写进去，`head` 前移一格；
  - 引用位是 1 → 清成 0，`head` 前移一格，继续看下一格（**第二次机会**）；
- 一整圈都被引用过时，扫满 `capacity` 次后所有位已清零，仍淘汰当前 `head` 那一格，**不会空转**、不会死循环。

选择"从 head 顺序扫"而不是随机/最少使用，是因为 Context 区本身就是环形缓冲：环形顺序既是索引顺序（`index → (head+index)%capacity`），也天然是近似 LRU 的次序。区满时窗口覆盖整圈，因此两件事仍然成立：

- **每格恰好对应一个 index**：`head` 怎么移，256 个格子都还在窗口内，不会出现"记录还在但查不到"；
- **代价恒定**：一次淘汰最多扫 `capacity` 次，且只在真正发生淘汰时扫，push 的均摊成本不变。

新记录写入后引用位复位为 0——刚写的记录还没人读过，下次满时它就是普通候选，不会出现"新记录被误认为热门"。

## 3 数据结构与开销

| 项 | 变化 |
|---|---|
| `kernel/proc.h` | `uint8 agent_ref[AGENT_CONTEXT_SLOTS];`（256 B/进程；`NPROC=64` 合计 16 KiB 静态内存） |
| `kernel/proc.c` | `proc_drop_agent()` 里一并清零 `agent_ref`，Agent 退出不留脏位 |
| `kernel/agent_ctx.c` | 新增 `ctx_clock_victim()`；`sys_context_push()` 满时改走它；`sys_context_query()` 与 `agent_read_record()` 置位 |

## 4 怎么证明它真的和 FIFO 不一样

新增 `user/ctxclock.c` 自检（`test-xv6.py ctxclock`），构造一个 FIFO 与 CLOCK 结论相反的场景：

1. 填满 256 条（值 0..255），全部引用位为 0；
2. **只读第 0 条**（值 0）→ 该格引用位 = 1；
3. 再 push 一条（值 9999）：
   - FIFO 会淘汰队首，也就是刚读过的值 0；
   - CLOCK 跳过它、淘汰值 1；
4. 断言：值 0 **仍在**、值 1 **已被覆盖**、新记录落在扫描后的 head 位置；
5. 再连推 256 条，断言老记录最终也会被淘汰（引用位只保一轮，不是"永不淘汰"）。

反向验证（把置引用位那两行注释掉，其余不动）：

```
ctxclock: FAIL clock 淘汰了被读过的记录（退化成 FIFO）
```

恢复后：

```
ctxclock: OK
```

即用例确实能分辨两种策略，不是"怎么改都 OK"。

## 5 回归

| 项目 | 结果 |
|---|---|
| `make` / `make fs.img` | 通过（kernel 342,096 B） |
| `test-xv6.py ctxclock` | `ctxclock: OK` |
| `test-xv6.py agenttests` | `agenttests: PASS`（含 FIFO 用例：连续 push 时无人读 → 行为与 FIFO 完全一致，`head` 每次前移 1） |
| `test-xv6.py mem_bench` | `mem_bench: OK`（push/query 计时未退化） |
| `test-xv6.py usertests` | `ALL TESTS PASSED` |

`agenttests` 的 FIFO 断言之所以仍然成立，是因为它那一段是"连推 `slots*3+5` 条、中间不读"：所有引用位始终为 0，CLOCK 退化成 FIFO，`head` 推进量与原来完全一致（`2*slots+5`，取模后 = 5）。

## 6 复现

```sh
cd /home/Ivancoco/dev-check     # feat/a-mem-opt
make clean && make -j4 && make fs.img
make qemu                       # 进 shell：
$ ctxclock                      # ctxclock: OK
$ agenttests                    # agenttests: PASS
```
