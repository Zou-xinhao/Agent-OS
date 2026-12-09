struct tool_arg {
  const char *key;
  const char *value;
};

static struct {
  struct agent_resp header;
  char data[NPROC * sizeof(struct agent_proc_row)];
} reply;

// 请求头后先排列所有长度头，再放入各键和值的字节。
static int
call_tool(uint16 id, const struct tool_arg *args, uint16 argc)
{
  struct {
    struct agent_req header;
    char payload[128];
  } request = {.header = {.magic = AGENT_MAGIC, .tool_id = id, .argc = argc}};
  uint offset = argc * sizeof(struct agent_kv);

  if (offset > sizeof(request.payload))
    return -1;
  for (uint i = 0; i < argc; i++) {
    uint key_len = strlen(args[i].key);
    uint value_len = strlen(args[i].value);
    if (key_len + value_len > sizeof(request.payload) - offset)
      return -1;
    struct agent_kv len = {.klen = key_len, .vlen = value_len};
    memmove(request.payload + i * sizeof(len), &len, sizeof(len));
    memmove(request.payload + offset, args[i].key, key_len);
    offset += key_len;
    memmove(request.payload + offset, args[i].value, value_len);
    offset += value_len;
  }
  request.header.payload_len = offset;
  int rc =
    tool_call(&request, sizeof(request.header) + offset, &reply, sizeof(reply));
  if (reply.header.magic != AGENT_MAGIC || reply.header.reserved ||
      reply.header.status != rc || reply.header.data_len > sizeof(reply.data))
    return AGENT_E_FAULT;
  if (rc < 0)
    return rc;
  return reply.header.data_len;
}

static int
notify_pid(int pid, int named)
{
  char number[12];
  char *end = number + sizeof(number);
  *--end = 0;
  do {
    *--end = '0' + pid % 10;
    pid /= 10;
  } while (pid > 0);
  struct tool_arg args[] = {{"tool", "send_message"}, {"pid", end}};
  return named ? call_tool(TOOL_BY_NAME, args, 2)
               : call_tool(TOOL_SEND_MESSAGE, args + 1, 1);
}
