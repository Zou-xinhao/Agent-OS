# 按工具名称调用的验收

C 分支的测试在 B 分支的名称协议实现合入后运行。原数字工具 ID 的验收可独立运行。

```bash
make kernel/kernel fs.img
./test-xv6.py agenttests
./test-xv6.py agentnamed
```

名称验收启动一个 Agent 子进程，按名称各调用两次 `query_process`、`get_system_status` 和 `read_context`。每轮把摘要追加到 Context，同时用查询系统调用和映射区直读核对记录。也会用 `read_context` 检查首轮巡检的历史摘要。六轮结束后，覆盖名称遗漏、空值、位置错误、重复、未知名称、缺少工具参数、报文截断和未知工具附带含 NUL 的参数。预期以 `agentnamed: PASS` 结束。
