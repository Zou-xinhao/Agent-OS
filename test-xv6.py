#!/usr/bin/env python3

#
# python script that tests xv6 without having to boot it and type to its shell
#
# ./test-xv6.py usertests  (runs usertests)
# ./test-xv6.py -q usertests (runs the quick tests of usertests)
# ./test-xv6.py agenttests (runs the proj61 required-task tests)
# ./test-xv6.py agentnamed (runs the named tool/Context tests)
# ./test-xv6.py agentdemo (runs the Agent Context demonstration)
# ./test-xv6.py agentsysadmin (runs the event-driven Agent inspection demo)
# ./test-xv6.py agentevents (checks targeted notification delivery)
# ./test-xv6.py crash  (runs the crash tests)
# ./test-xv6.py log (runs the log crash test)

import argparse, os, inspect, re, signal, subprocess, sys, time
from subprocess import run

sys.stdout.reconfigure(line_buffering=True)

parser = argparse.ArgumentParser()
parser.add_argument('testrex', help="test name or regular expression")
parser.add_argument("-q", action='store_true', help="usertests quick")
args = parser.parse_args()

class QEMU(object):

    def __init__(self, reset=False):
        if reset:
            self.build_xv6()
            self.reset_fs()
        q = ["make", os.environ.get("XV6_QEMU_TARGET", "qemu")]
        self.proc = subprocess.Popen(q, stdin=subprocess.PIPE,
                                      stdout=subprocess.PIPE,
                                      stderr=subprocess.STDOUT)
        os.set_blocking(self.proc.stdout.fileno(), False)
        self.output = ""
        self.outbytes = bytearray()
        self.reported = 0
        time.sleep(1)

    def reset_fs(self):
        try:
            run(["rm", "-f", "fs.img"], check=True)
            run(["make", "fs.img"], check=True)
        except subprocess.CalledProcessError as e:
            print(f"Command failed with exit code {e.returncode}")

    def build_xv6(self):
        try:
            run(["make", "kernel/kernel"], check=True)
        except subprocess.CalledProcessError as e:
            print(f"Command failed with exit code {e.returncode}")

    def save_output(self):
      try:
        with open("test-xv6.out", "w") as f:
            f.write(self.output)
            f.close()
      except OSError as e:
        print("Provided a bad results path. Error:", e)     
        
    def cmd(self, c):
        if isinstance(c, str):
            c = c.encode('utf-8')
        self.proc.stdin.write(c)
        self.proc.stdin.flush()
        
    def crash(self):
        ps = run(['ps', '-opid', '--no-headers', '--ppid', str(self.proc.pid)], stdout=subprocess.PIPE, encoding='utf8')
        kids = [int(line) for line in ps.stdout.splitlines()]
        if len(kids) == 0:
            print("no qemu")
            sys.exit(1)
        print("kill", kids[0])
        os.kill(kids[0], signal.SIGKILL)

    def stop(self):
        self.proc.terminate()

    def read(self):
        while True:
            try:
                buf = os.read(self.proc.stdout.fileno(), 4096)
            except BlockingIOError:
                break
            if len(buf) == 0:  # qemu exited
                break
            self.outbytes.extend(buf)
        self.output = self.outbytes.decode("utf-8", "replace")

    def lines(self):
        return self.output.splitlines()

    def error(self, *regexps):
        print("FAIL: match failed", regexps)
        self.save_output()
        self.stop()
        sys.exit(1)

    def match(self, *regexps, exit=True):
        found = False
        for line in self.lines():
            if any(re.match(r, line) for r in regexps):
                print(line)
                found = True
        if not found and exit:
            self.error(*regexps)
        return found

    # Print the lines matching regexp that have arrived since the last
    # call.  A trailing partial line is left for the next call, so that
    # each line is printed once, after all of it has been read.
    def progress(self, regexp):
        end = self.output.rfind("\n") + 1
        if end <= self.reported:
            return
        for line in self.output[self.reported:end].splitlines():
            if re.match(regexp, line):
                print(line)
        self.reported = end

    def monitor(self, *regexps, progress="", timeout):
        deadline = time.time() + timeout
        while True:
            time.sleep(1)
            timeleft = deadline - time.time()
            if timeleft < 0:
                self.error(*regexps)
            self.read()
            if progress:
                self.progress(progress)
            if self.match(*regexps, exit=False):
                return

def crash_log():
    q = QEMU(True)
    q.cmd("logstress f0 f1 f2 f3 f4 f5\n")
    time.sleep(2)
    q.crash()
    q.stop()

def recover_log():
    q = QEMU()
    time.sleep(2)
    q.read()
    ok = q.match('^recovering', exit=False)
    if ok:
        q.cmd("ls\n")
        q.monitor('f5', timeout=30)
    q.stop()
    return ok

def forphan():
    q = QEMU(True)
    q.cmd("forphan\n")
    q.monitor('wait', timeout=30)
    q.crash()
    q.stop()

def dorphan():
    q = QEMU(True)
    q.cmd("dorphan\n")
    q.monitor('wait', timeout=30)
    q.crash()
    q.stop()

def recover_orphan():
    q = QEMU()
    q.monitor('^ireclaim', timeout=30)
    q.stop()

def test_log():
    print("Test recovery of log")
    for i in range(20):
        crash_log()
        ok = recover_log()
        if ok:
            print("OK")
            return
        print("log attempt ", i+1)
    print("FAIL")
    sys.exit(1)
    
def test_forphan():
    print("Test recovery of an orphaned file")
    forphan()
    recover_orphan()
    print("OK")

def test_dorphan():
    print("Test recovery of an orphaned file")
    dorphan()
    recover_orphan()
    print("OK")

def test_crash():
    test_log()
    test_forphan()
    test_dorphan()

def test_agenttests():
    q = QEMU()
    try:
        q.cmd("agenttests\n")
        q.monitor(r"^agenttests: (PASS|FAIL)", progress=r"^agenttests: round",
                  timeout=90)
        if not any(line.rstrip() == "agenttests: PASS" for line in q.lines()):
            q.error(r"^agenttests: PASS$")
    finally:
        q.stop()

def test_agentnamed():
    q = QEMU()
    try:
        q.cmd("agenttests --named\n")
        q.monitor(r"^agentnamed: PASS$", r"^agenttests: FAIL",
                  progress=r"^agentnamed: round ", timeout=30)
        if not any(line.rstrip() == "agentnamed: PASS" for line in q.lines()):
            q.error(r"^agentnamed: PASS$")
    finally:
        q.stop()

def test_agentdemo():
    q = QEMU()
    try:
        q.cmd("agent_demo\n")
        q.monitor(r"^agent_demo: (PASS|FAIL)", timeout=30)
        if not any(line.rstrip() == "agent_demo: PASS" for line in q.lines()):
            q.error(r"^agent_demo: PASS$")
    finally:
        q.stop()

def test_mem_bench():
    q = QEMU()
    try:
        q.cmd("mem_bench\n")
        q.monitor(r"^mem_bench: (OK|FAIL)", progress=r"^bench ", timeout=180)
        if not any(line.rstrip() == "mem_bench: OK" for line in q.lines()):
            q.error(r"^mem_bench: OK$")
    finally:
        q.stop()

def test_contextbench():
    q = QEMU()
    try:
        q.cmd("mem_bench paired\n")
        q.monitor(r"^contextbench: (PASS|FAIL)", progress=r"^contextbench: ",
                  timeout=90)
        samples = [m.groups() for line in q.lines() if (m := re.fullmatch(
            r"contextbench: trial=(\d+) first=(direct|syscall) direct=([1-9]\d*) syscall=([1-9]\d*)",
            line))]
        expected_order = [(str(i), "direct" if i % 2 else "syscall")
                          for i in range(1, 8)]
        if ([row[:2] for row in samples] != expected_order or
                "contextbench: PASS" not in q.lines()):
            q.error("contextbench: seven paired samples and PASS")
    finally:
        q.stop()

def test_ctxclock():
    q = QEMU()
    try:
        q.cmd("ctxclock\n")
        q.monitor(r"^ctxclock: (OK|FAIL)", timeout=180)
        if not any(line.rstrip() == "ctxclock: OK" for line in q.lines()):
            q.error(r"^ctxclock: OK$")
    finally:
        q.stop()

def test_memselftest():
    q = QEMU()
    try:
        q.cmd("memselftest\n")
        q.monitor(r"^memselftest: (OK|FAIL)", progress=r"^memselftest: ",
                  timeout=180)
        if not any(line.rstrip() == "memselftest: OK" for line in q.lines()):
            q.error(r"^memselftest: OK$")
    finally:
        q.stop()

def test_memstress():
    q = QEMU()
    try:
        q.cmd("memstress\n")
        q.monitor(r"^memstress: (OK|FAIL)", progress=r"^memstress: ",
                  timeout=300)
        if not any(line.rstrip() == "memstress: OK" for line in q.lines()):
            q.error(r"^memstress: OK$")
    finally:
        q.stop()

def test_agentevents():
    q = QEMU()
    try:
        q.cmd("agentevents\n")
        q.monitor(r"^agentevents: (PASS|FAIL)", timeout=60)
        if "agentevents: PASS" not in q.lines():
            q.error(r"^agentevents: PASS$")
    finally:
        q.stop()

def test_agentsysadmin():
    q = QEMU()
    try:
        q.cmd("agentsysadmin\n")
        q.monitor(r"^agentsysadmin: (PASS|FAIL)",
                  progress=r"^agentsysadmin: (round|history|quota|summary)",
                  timeout=60)
        time.sleep(1)
        q.read()
        lines = q.lines()
        wakes = [line for line in lines if re.match(r"^agentsysadmin: round [0-9]+ wake=", line)]
        if wakes != ["agentsysadmin: round 1 wake=heartbeat",
                     "agentsysadmin: round 2 wake=notification",
                     "agentsysadmin: round 3 wake=heartbeat"]:
            q.error("expected heartbeat, notification, heartbeat in order")
        for expected in (
            r"agentsysadmin: round 1 status runnable=[0-9]+ sleeping=[0-9]+",
            r"agentsysadmin: round [0-9]+ action=kill pid=[0-9]+ reason=budget",
            r"agentsysadmin: round [0-9]+ kill-verify pid=[0-9]+ result=gone",
            r"agentsysadmin: round [0-9]+ action=keep pid=[0-9]+ reason=expected-idle",
            r"agentsysadmin: history records=[1-9][0-9]* verified=[1-9][0-9]*",
            r"agentsysadmin: quota count=16 evicted=oldest",
            r"agentsysadmin: summary rounds=3 kills=1 keeps=[0-9]+ records=16",
            r"agentsysadmin: PASS",
        ):
            if not any(re.fullmatch(expected, line) for line in lines):
                q.error(expected)
        history = [line for line in lines if line.startswith("agentsysadmin: history")]
        if history:
            m = re.fullmatch(
                r"agentsysadmin: history records=([0-9]+) verified=([0-9]+)",
                history[0])
            if not m or m.group(1) != m.group(2):
                q.error(r"agentsysadmin: history records=N verified=N")
        summary = [line for line in lines if line.startswith("agentsysadmin: summary")]
        if summary:
            m = re.fullmatch(
                r"agentsysadmin: summary rounds=3 kills=1 keeps=([0-9]+) records=16",
                summary[0])
            if not m or int(m.group(1)) < 2:
                q.error(r"agentsysadmin: summary keeps>=2")
    finally:
        q.stop()

def test_usertests(test=""):
    timeout = 600
    opt = ""
    if args.q:
        opt = " -q"
        timeout = 300
    elif test != "":
        opt += " " + test
    q = QEMU(True)
    q.cmd("usertests" + opt + "\n")
    q.monitor('^ALL TESTS PASSED', progress='test', timeout=timeout)
    q.stop()

def main():
    print(args)
    rex = r'%s' % args.testrex
    funcs = [(obj,name) for name,obj in inspect.getmembers(sys.modules[__name__]) 
                     if (inspect.isfunction(obj) and 
                         name.startswith('test'))]
    none = True
    for (f,n) in funcs:
        if re.search(rex, n):
            none = False
            f()
    if none:
        test_usertests(test=args.testrex)

main()
