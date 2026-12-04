#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "defs.h"

void main();
void timerinit();

// entry.S 需要每个 CPU 一个栈。
__attribute__((aligned(16))) char stack0[4096 * NCPU];

// entry.S 在 M 模式下跳到这里，使用 stack0。
void
start()
{
  // 把 M 模式的前一特权级设为 S 模式，供 mret 使用。
  unsigned long x = r_mstatus();
  x &= ~MSTATUS_MPP_MASK;
  x |= MSTATUS_MPP_S;
  w_mstatus(x);

  // 把 M 异常程序计数器设为 main，供 mret 使用。
  // 需要 gcc -mcmodel=medany
  w_mepc((uint64)main);

  // 暂时关闭分页。
  w_satp(0);

  // 把所有中断与异常都委托给 S 模式。
  w_medeleg(0xffff);
  w_mideleg(0xffff);
  w_sie(r_sie() | SIE_SEIE | SIE_STIE);

  // 配置物理内存保护(Physical Memory Protection)，让 S 模式
  // 可以访问全部物理内存。
  w_pmpaddr0(0x3fffffffffffffull);
  w_pmpcfg0(0xf);

  // 启用页表 A 位与 D 位的硬件更新
  w_menvcfg(r_menvcfg() | MENVCFG_ADUE);

  // 请求时钟中断。
  timerinit();

  // 把每个 CPU 的 hartid 保存在它的 tp 寄存器里，供 cpuid() 使用。
  int id = r_mhartid();
  w_tp(id);

  // 切换到 S 模式并跳转到 main()。
  asm volatile("mret");
}

// 让每个 hart 产生定时器中断。
void
timerinit()
{
  // 启用 sstc 扩展（即 stimecmp）。
  w_menvcfg(r_menvcfg() | MENVCFG_STCE);

  // 允许 S 模式与 U 模式读 time/cycle/instret（性能计时用；U 模式另见 main.c 的 scounteren）。
  w_mcounteren(r_mcounteren() | 7);

  // 请求第一个定时器中断。
  w_stimecmp(r_time() + 1000000);
}
