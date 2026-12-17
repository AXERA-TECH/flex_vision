#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
Telnet/SSH 设备调试驱动 —— 可复用 CLI。

功能:
  1) run   执行单条/多行 shell 命令并打印输出
  2) script 上传本地 shell 脚本到设备并执行
  3) cpu   两次采样(默认间隔 5s)计算 user/sys 分布(进程 + 线程)
  4) mem   内存概况(/proc/meminfo 关键项 + free)
  5) ps    进程快照(ps -T, 含线程)
  6) uptime / load
  7) get   从设备拉取文件(core / .ko / 日志 / 图片)
  8) put   上传本地文件到设备
  9) proc  AX650 风格 /proc 一站式采集(vin/ivps/venc/jenc/link_table/pool/mem_cmm_info/npu)
 10) logs  最近一次异常的 syslog(最新日期) + 内核 user.log
 11) platform  打印平台画像摘要(需 --platform 或 FV_PLATFORM；见 data/skills/platforms/)

退出码: 透传远端命令的退出码; 超时为 124, 连接失败为 3。
超时截断时输出尾部带 [TIMEOUT ... output truncated] 标记。

连接参数(优先级: 命令行 > 环境变量 > 默认值):
  --host    TELNET_HOST    无默认 —— 板子 IP 必须由用户提供
  --user    TELNET_USER    默认 root
  --pass    TELNET_PASS    无默认 —— 板端口令必须由用户提供
  --port    TELNET_PORT    默认 23

未传 --host 且未设 TELNET_HOST 时，本脚本不猜 IP：以退出码 2 退出并提示，
由调用方(Claude)用自然语言问用户「板子 IP 是多少？」后带 --host 重试。

连接方式: 优先 telnet(端口 --port, 默认 23); telnet 连接失败(拒绝/超时/无登录提示)
时自动 fallback 到 ssh(端口 22, 依赖 sshpass)。ssh 模式每次执行单独建连, 脚本经
stdin 传给远端 `sh`, 密码经 SSHPASS 环境变量 + sshpass -e 传递, 不进入 argv/文件。

用法示例:
  device.py --host x.x.x.x run "df -h"
  device.py --host x.x.x.x run "cat /proc/cmdline; echo ---; uname -a"
  device.py --host x.x.x.x script /path/to/local.sh [arg1 arg2 ...]
  device.py --host x.x.x.x cpu --interval 5
  device.py --host x.x.x.x mem
  device.py --host x.x.x.x ps "ax_isp"
"""
import time
import socket
import os
import sys
import re
import json
import shlex
import zlib
import base64
import hashlib
import argparse
import subprocess
import shutil
from pathlib import Path

try:
    import telnetlib
except ImportError:  # Python 3.13+ 已移除 telnetlib, 改用下面的内置最小实现
    telnetlib = None

DEFAULT_HOST = None  # 不设默认: 板子 IP 由用户提供, 见 argparse 处的缺失处理
DEFAULT_USER = "root"
DEFAULT_PASS = None
DEFAULT_PORT = 23
# 1 jiffy 的时长由内核 CONFIG_HZ 决定(AX615=100, AX650=250), 不在代码里写死;
# cpu 子命令会在板端用 /proc/uptime + /proc/stat 实测, 见 detect_hz()。
RC_TOKEN = "__DEVDBG_RC__"
RC_RE = re.compile(r"^" + RC_TOKEN + r"(\d+)\s*$", re.MULTILINE)
# telnet 上传时分行的 base64 行宽。板端 tty canonical 模式单行上限约 4096 字符,
# 整份 base64 塞一行会被静默截断(实测截在 4092 字符), 512 留足余量。
PUSH_CHUNK = 512


def find_platform_profile(platform):
    """定位 data/skills/platforms/<platform>/profile.json。

    搜索顺序: FV_PLATFORM_PROFILE(显式文件) -> skill 相对(data/skills/platforms)
    -> 从当前目录向上找 data/skills/platforms -> 从脚本目录向上找。
    找不到返回 None; 平台相关行为自动降级为通用行为, 不阻塞连接。
    """
    if not platform:
        return None
    env_file = os.environ.get("FV_PLATFORM_PROFILE")
    if env_file and Path(env_file).is_file():
        return Path(env_file)

    here = Path(__file__).resolve()
    bases = [here.parent.parent / "platforms"]  # <flex_vision>/data/skills/platforms
    for start in (Path.cwd().resolve(), here.parent):
        d = start
        while d != d.parent:
            bases.append(d / "data" / "skills" / "platforms")
            d = d.parent
    for base in bases:
        candidate = base / platform / "profile.json"
        if candidate.is_file():
            return candidate
    return None


def load_platform(platform):
    """读取平台画像; 失败只告警, 不阻塞通用调试。"""
    path = find_platform_profile(platform)
    if path is None:
        if platform:
            sys.stderr.write(
                "WARN: 未找到平台画像 '%s'(data/skills/platforms/%s/profile.json); "
                "平台相关行为降级为通用行为。\n" % (platform, platform)
            )
        return None
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        sys.stderr.write("WARN: 平台画像读取失败 %s: %s\n" % (path, exc))
        return None
    data["_path"] = str(path)
    return data


class _MiniTelnet:
    """Python 3.13+ 无 telnetlib 时的最小替代实现。

    只实现 device.py 用到的接口: read_until/write/read_some/get_socket/close。
    自动剥离 IAC 协商字节, 并对 WILL/DO 回 WONT/DONT(拒绝所有选项), 避免协商
    数据污染命令输出。不依赖系统 telnet 客户端。
    """

    IAC, DONT, DO, WONT, WILL, SB, SE = 255, 254, 253, 252, 251, 250, 240

    def __init__(self, host, port=DEFAULT_PORT, timeout=10):
        self.sock = socket.create_connection((host, port), timeout=timeout)
        self.sock.settimeout(timeout)
        self._state = 0  # 0=data 1=IAC 2=option 3=subnegotiation
        self._opt = 0

    def write(self, data):
        self.sock.sendall(data)

    def get_socket(self):
        return self.sock

    def close(self):
        try:
            self.sock.close()
        except Exception:
            pass

    def _feed(self, chunk):
        """剥离 telnet 协商字节, 返回净数据; 对选项协商回送拒绝报文。"""
        out = bytearray()
        for b in chunk:
            st = self._state
            if st == 0:
                if b == self.IAC:
                    self._state = 1
                else:
                    out.append(b)
            elif st == 1:
                if b == self.IAC:
                    out.append(b)
                    self._state = 0
                elif b in (self.WILL, self.WONT, self.DO, self.DONT):
                    self._opt = b
                    self._state = 2
                elif b == self.SB:
                    self._state = 3
                else:
                    self._state = 0
            elif st == 2:
                if self._opt == self.DO:
                    self.write(bytes([self.IAC, self.WONT, b]))
                elif self._opt == self.WILL:
                    self.write(bytes([self.IAC, self.DONT, b]))
                self._state = 0
            else:  # subnegotiation: 丢弃直到 SE
                if b == self.SE:
                    self._state = 0
        return bytes(out)

    def _recv(self):
        chunk = self.sock.recv(4096)
        if not chunk:
            raise EOFError("connection closed")
        return self._feed(chunk)

    def read_some(self):
        # 与 telnetlib 一致: 只有协商字节时继续等; 超时由 socket 抛出
        while True:
            data = self._recv()
            if data:
                return data

    def read_until(self, expected, timeout=None):
        if isinstance(expected, str):
            expected = expected.encode()
        if timeout is not None:
            self.sock.settimeout(timeout)
        buf = b""
        try:
            while expected not in buf:
                buf += self._recv()
            return buf
        except (socket.timeout, TimeoutError):
            return b""


Telnet = telnetlib.Telnet if telnetlib else _MiniTelnet


# ---------------------------------------------------------------------------
# 设备端采样脚本(仅依赖 busybox 常见工具: sh/cat/sed/awk/sort/head)
# ---------------------------------------------------------------------------
CPU_SNAP = r'''snap() {
  o=$1
  head -1 /proc/stat > $o
  for p in /proc/[0-9]*; do
    pid=${p##*/}
    [ -r "$p/stat" ] || continue
    line=$(cat "$p/stat")
    comm=$(printf '%s' "$line" | sed 's/.*(//; s/).*//')
    rest=$(printf '%s' "$line" | sed 's/.*) //')
    set -- $rest
    echo "P $pid $comm ${12} ${13}" >> $o
    for t in "$p"/task/[0-9]*; do
      [ -r "$t/stat" ] || continue
      tid=${t##*/}
      tline=$(cat "$t/stat")
      tcomm=$(printf '%s' "$tline" | sed 's/.*(//; s/).*//')
      trest=$(printf '%s' "$tline" | sed 's/.*) //')
      set -- $trest
      echo "T $tid $tcomm ${12} ${13}" >> $o
    done
  done
}
snap /tmp/s1
sleep {INTERVAL}
snap /tmp/s2
echo "=== AGG ==="
head -1 /tmp/s1 > /tmp/c1
head -1 /tmp/s2 > /tmp/c2
awk 'NR==FNR{{for(i=2;i<=9;i++)a[i]=$i;next}}{{printf "AGG user=%d nice=%d sys=%d idle=%d iowait=%d irq=%d softirq=%d steal=%d\n",$2-a[2],$3-a[3],$4-a[4],$5-a[5],$6-a[6],$7-a[7],$8-a[8],$9-a[9]}}' /tmp/c1 /tmp/c2
echo "=== PROC ==="
awk 'NR==FNR{{if($1=="P"){{pu[$2]=$4;ps[$2]=$5}}next}}$1=="P"{{u=$4-pu[$2];s=$5-ps[$2];if(u+s>0)printf "P %s %s %d %d %d\n",$2,$3,u,s,u+s}}' /tmp/s1 /tmp/s2 | sort -k6 -n -r
echo "=== THREAD ==="
awk 'NR==FNR{{if($1=="T"){{tu[$2]=$4;ts[$2]=$5}}next}}$1=="T"{{u=$4-tu[$2];s=$5-ts[$2];if(u+s>0)printf "T %s %s %d %d %d\n",$2,$3,u,s,u+s}}' /tmp/s1 /tmp/s2 | sort -k6 -n -r
echo "=== DONE ==="
'''

# AX650 proc 一站式采集: vin/ivps/venc/jenc/link_table/pool/mem_cmm_info/npu
# 只读; npu 采样统计需先在板端 `echo 1 > /proc/ax_proc/npu/enable`。
PROC_DUMP = r'''for p in vin/statistics vin/attr ivps venc jenc link_table pool mem_cmm_info; do
  echo "=== /proc/ax_proc/$p ==="
  cat "/proc/ax_proc/$p" 2>/dev/null || echo "(not present)"
done
echo "=== /proc/ax_proc/npu/* ==="
for f in /proc/ax_proc/npu/*; do
  [ -f "$f" ] || continue
  echo "--- $f"
  cat "$f" 2>/dev/null
done
'''

# AXSyslog 落盘日志: 取最新日期的 syslog + 内核 user.log
LOGS_DUMP = r'''D=/opt/data/AXSyslog
if [ -d "$D/syslog" ]; then
  f=$(ls -1t "$D/syslog" 2>/dev/null | head -1)
  echo "=== syslog: $D/syslog/$f (last {LINES}) ==="
  [ -n "$f" ] && tail -n {LINES} "$D/syslog/$f" 2>/dev/null || echo "(empty)"
else
  echo "=== syslog: $D/syslog 不存在 ==="
fi
if [ -f "$D/kernel/user.log" ]; then
  echo "=== kernel: $D/kernel/user.log (last {LINES}) ==="
  tail -n {LINES} "$D/kernel/user.log" 2>/dev/null
else
  echo "=== kernel: $D/kernel/user.log 不存在 ==="
fi
'''


class Device:
    def __init__(self, host, user, password, port=DEFAULT_PORT):
        self.host = host
        self.user = user
        self.password = password
        self.port = port
        self.tn = None
        self.transport = None  # 'telnet' | 'ssh', 由 connect() 决定
        self.last_rc = None    # 最近一次 run 的远端退出码; None=尚未执行
        self.last_timed_out = False

    def connect(self):
        if self.transport:
            return
        if self._try_telnet():
            self.transport = "telnet"
            return
        if self._try_ssh():
            self.transport = "ssh"
            return
        raise RuntimeError(
            "无法连接 %s: telnet(端口 %d) 与 ssh(端口 22) 均失败。"
            "请确认板子 IP、telnet/ssh 服务是否就绪, 以及本机是否已装 sshpass。"
            % (self.host, self.port)
        )

    def _try_telnet(self):
        """尝试 telnet 登录, 成功返回 True 并保留 self.tn, 任何异常/提示符缺失返回 False。"""
        try:
            self.tn = Telnet(self.host, self.port, timeout=15)
            if not self.tn.read_until(b"login:", timeout=15):
                raise RuntimeError("无 login 提示")
            self.tn.write(self.user.encode() + b"\n")
            if not self.tn.read_until(b"Password:", timeout=15):
                raise RuntimeError("无 Password 提示")
            self.tn.write(self.password.encode() + b"\n")
            if not self.tn.read_until(b"#", timeout=15):
                raise RuntimeError("无 shell 提示符 #")
            time.sleep(0.3)
            self.tn.write(b"stty -echo\n")
            time.sleep(0.2)
            self.tn.write(b"PS1='' PS2=''\n")
            time.sleep(0.2)
            self.tn.get_socket().settimeout(5)
            # 清空登录残留
            self._drain()
            return True
        except Exception:
            self._close_telnet()
            return False

    def _close_telnet(self):
        if self.tn:
            try:
                self.tn.close()
            except Exception:
                pass
            self.tn = None

    def _ssh_exec(self, script, timeout):
        """用 sshpass + ssh 执行脚本: 脚本经 stdin 传给远端 `sh`, 密码只走 SSHPASS 环境变量。"""
        env = dict(os.environ)
        env["SSHPASS"] = self.password
        cmd = ["sshpass", "-e", "ssh",
               "-o", "StrictHostKeyChecking=no",
               "-o", "UserKnownHostsFile=/dev/null",
               "-o", "ConnectTimeout=10",
               "-o", "PreferredAuthentications=password",
               "-o", "PubkeyAuthentication=no",
               "-o", "LogLevel=ERROR",
               "%s@%s" % (self.user, self.host), "sh"]
        proc = subprocess.run(cmd, input=script.encode("utf-8"),
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                              timeout=timeout, env=env)
        out = proc.stdout.decode("utf-8", errors="replace")
        err = proc.stderr.decode("utf-8", errors="replace")
        if err.strip():
            out += "\n--- stderr ---\n" + err
        return out

    def _try_ssh(self):
        if shutil.which("sshpass") is None:
            return False
        try:
            out = self._ssh_exec("echo __SSH_PROBE__\n", timeout=15)
        except Exception:
            return False
        return "__SSH_PROBE__" in out

    def _drain(self):
        try:
            while True:
                c = self.tn.read_some()
                if not c:
                    break
        except (socket.timeout, TimeoutError, OSError, EOFError):
            pass

    def run(self, script, marker="__CMD_DONE__", timeout=60):
        """执行脚本并返回输出(text)。远端退出码存入 self.last_rc, 超时为 124。

        远端脚本末尾统一追加 `__DEVDBG_RC__<rc>` 哨兵: 既作为结束标志, 也用于
        取回退出码。telnet 走 heredoc 临时文件; ssh 走 stdin 直传远端 sh。
        """
        if self.transport is None:
            self.connect()
        self.last_rc = None
        self.last_timed_out = False
        full = (script.rstrip("\n") + "\n"
                "__DEVDBG_RC=$?\n"
                "echo " + marker + "\n"
                "echo " + RC_TOKEN + "$__DEVDBG_RC\n")
        if self.transport == "ssh":
            out = self._run_ssh(full, timeout)
        else:
            out = self._run_telnet(full, timeout)
        rcs = RC_RE.findall(out)
        if rcs:
            self.last_rc = int(rcs[-1])
            out = RC_RE.sub("", out)
        else:
            self.last_rc = 124 if self.last_timed_out else 255
        return out

    def _run_telnet(self, script, timeout):
        """通过 heredoc 把脚本写入设备临时文件再 `sh` 执行, 避免交互提示符污染输出。"""
        heredoc = "cat > /tmp/_dev_cmd.sh << 'EOFDEV'\n" + script + "\nEOFDEV\nsh /tmp/_dev_cmd.sh\n"
        self.tn.write(heredoc.encode())
        out = b""
        done = re.compile(RC_TOKEN.encode() + rb"\d+")
        t0 = time.time()
        while time.time() - t0 < timeout:
            try:
                c = self.tn.read_some()
            except (EOFError, socket.timeout, TimeoutError, OSError):
                time.sleep(0.3)
                continue
            if not c:
                time.sleep(0.2)
                continue
            out += c
            if done.search(out):
                break
        text = out.decode(errors="replace")
        if not done.search(out):
            self.last_timed_out = True
            text += "\n[TIMEOUT after %ss, output truncated]\n" % timeout
        return text

    def _run_ssh(self, script, timeout):
        try:
            return self._ssh_exec(script, timeout=timeout)
        except subprocess.TimeoutExpired as e:
            self.last_timed_out = True
            out = (e.stdout or b"").decode("utf-8", errors="replace")
            err = (e.stderr or b"").decode("utf-8", errors="replace")
            return (out + ("\n--- stderr ---\n" + err if err.strip() else "")
                    + "\n[TIMEOUT after %ss, output truncated]" % timeout)

    def run_cmd(self, cmd, timeout=20):
        """执行一行命令(可含 && / ; 连接)。"""
        return self.run(cmd + "\n", timeout=timeout)

    def upload_and_run(self, local_path, args=(), timeout=60):
        """把本地 shell 脚本上传到设备并执行。"""
        with open(local_path, "r", encoding="utf-8", errors="replace") as f:
            content = f.read()
        argstr = " ".join(args) if args else ""
        heredoc = "cat > /tmp/_uploaded.sh << 'EOFUPL'\n" + content + "\nEOFUPL\nsh /tmp/_uploaded.sh " + argstr + "\n"
        return self.run(heredoc, timeout=timeout)

    # ------------------------------------------------------------------
    # 文件传输
    # ------------------------------------------------------------------
    def _scp(self, local, remote, timeout, upload):
        """ssh 模式用 sshpass + scp 传文件(密码仍只走 SSHPASS 环境变量)。"""
        if shutil.which("sshpass") is None or shutil.which("scp") is None:
            raise RuntimeError("ssh 模式传文件需要本机同时装有 sshpass 与 scp")
        env = dict(os.environ)
        env["SSHPASS"] = self.password
        cmd = ["sshpass", "-e", "scp",
               "-o", "StrictHostKeyChecking=no",
               "-o", "UserKnownHostsFile=/dev/null",
               "-o", "ConnectTimeout=10",
               "-o", "PreferredAuthentications=password",
               "-o", "PubkeyAuthentication=no",
               "-o", "LogLevel=ERROR"]
        spec = "%s@%s:%s" % (self.user, self.host, remote)
        cmd += [local, spec] if upload else [spec, local]
        proc = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                              timeout=timeout, env=env)
        if proc.returncode != 0:
            err = proc.stderr.decode("utf-8", errors="replace").strip()
            raise RuntimeError(err or ("scp 失败, rc=%d" % proc.returncode))

    def pull_file(self, remote, local, timeout=300):
        """把设备上的文件拉回本机。

        ssh 模式直接 scp; telnet 模式在板端 `gzip | base64` 后经终端回传并解码,
        大文件较慢 —— 大文件(core dump 等)建议板子开 ssh 或改用 HTTP。
        """
        self.connect()
        if self.transport == "ssh":
            self._scp(local, remote, timeout, upload=False)
            return "saved %s (scp)" % local
        last = ""
        for pipeline, gz in (("gzip -c %s | base64", True), ("base64 %s", False)):
            out = self.run(pipeline % shlex.quote(remote), timeout=timeout)
            if self.last_rc != 0:
                last = out
                continue
            payload = "".join(
                line.strip() for line in out.splitlines()
                if line.strip() and re.fullmatch(r"[A-Za-z0-9+/=]+", line.strip()))
            if not payload:
                last = out
                continue
            try:
                raw = base64.b64decode(payload)
                if gz:
                    raw = zlib.decompress(raw, 16 + zlib.MAX_WBITS)
            except Exception as e:  # 解码/解压失败: 换下一种管道重试
                last = "%s\n%s" % (e, out[:800])
                continue
            with open(local, "wb") as f:
                f.write(raw)
            return "saved %d bytes -> %s" % (len(raw), local)
        raise RuntimeError("拉取 %s 失败:\n%s" % (remote, last[:2000]))

    def push_file(self, local, remote, timeout=120):
        """把本机文件上传到设备。ssh 模式 scp; telnet 模式分行 base64 经终端写入。

        telnet 下不能把整份 base64 塞进一行: 板端 tty 处于 canonical 模式，单行上限约
        4096 字符，超长行会被静默截断（表现是上传"成功"但文件只有几 KB、md5 不符）。
        这里按 PUSH_CHUNK 分行写入，并在板端 md5sum 校验，校验不过直接报错。
        """
        self.connect()
        if self.transport == "ssh":
            self._scp(local, remote, timeout, upload=True)
            return "uploaded %s (scp)" % remote
        with open(local, "rb") as f:
            raw = f.read()
        local_md5 = hashlib.md5(raw).hexdigest()
        b64 = base64.b64encode(raw).decode()
        lines = [b64[i:i + PUSH_CHUNK] for i in range(0, len(b64), PUSH_CHUNK)]
        qremote = shlex.quote(remote)
        script = ("cat > /tmp/_devdbg_put.b64 << 'EOFBPUT'\n" + "\n".join(lines) + "\nEOFBPUT\n"
                  "base64 -d /tmp/_devdbg_put.b64 > %s && rm -f /tmp/_devdbg_put.b64\n"
                  "md5sum %s\n" % (qremote, qremote))
        out = self.run(script, timeout=timeout)
        if self.last_rc != 0:
            raise RuntimeError("上传 %s 失败:\n%s" % (remote, out[:2000]))
        m = re.search(r"\b([0-9a-fA-F]{32})\b", out)
        if not m:
            raise RuntimeError("上传 %s 后未取到 md5，无法校验:\n%s" % (remote, out[:2000]))
        remote_md5 = m.group(1).lower()
        if remote_md5 != local_md5:
            raise RuntimeError("上传 %s 校验失败: local=%s remote=%s（telnet 传输被截断？）"
                               % (remote, local_md5, remote_md5))
        return "uploaded %s (telnet, md5 ok, %d bytes)" % (remote, len(raw))

    def close(self):
        if self.transport == "telnet" and self.tn:
            try:
                self.tn.write(b"exit\n")
            except Exception:
                pass
        self._close_telnet()
        self.transport = None


def parse_cpu_output(text):
    agg = None
    procs, threads = [], []
    section = None
    for line in text.splitlines():
        line = line.rstrip()
        if "=== AGG ===" in line:
            section = "agg"; continue
        if "=== PROC ===" in line:
            section = "proc"; continue
        if "=== THREAD ===" in line:
            section = "thread"; continue
        if "=== DONE ===" in line:
            section = None; continue
        if section == "agg" and line.startswith("AGG "):
            agg = {}
            for item in line.split()[1:]:
                k, v = item.split("=")
                agg[k] = int(v)
        elif section == "proc" and line.startswith("P "):
            p = line.split()
            if len(p) >= 6:
                procs.append((p[1], p[2], int(p[3]), int(p[4]), int(p[5])))
        elif section == "thread" and line.startswith("T "):
            p = line.split()
            if len(p) >= 6:
                threads.append((p[1], p[2], int(p[3]), int(p[4]), int(p[5])))
    return agg, procs, threads


def detect_hz(d):
    """在板端实测 CONFIG_HZ: HZ ≈ Δ(/proc/stat 总 jiffies) / Δ(/proc/uptime)。

    不假定具体 SOC(AX615=100, AX650=250, 其他平台可能不同), 结果取整到 10。
    探测失败返回 None —— 百分比不受影响, 只是无法把 jiffies 换算成毫秒。
    """
    script = ("t0=$(awk '{print $1}' /proc/uptime); s0=$(head -1 /proc/stat); "
              "sleep 1; "
              "t1=$(awk '{print $1}' /proc/uptime); s1=$(head -1 /proc/stat); "
              "echo \"HZ0 $t0 $s0\"; echo \"HZ1 $t1 $s1\"")
    out = d.run_cmd(script, timeout=20)
    vals = {}
    for line in out.splitlines():
        p = line.split()
        if len(p) > 2 and p[0] in ("HZ0", "HZ1"):
            try:
                vals[p[0]] = (float(p[1]), sum(int(x) for x in p[2:] if x.isdigit()))
            except ValueError:
                continue
    if len(vals) != 2:
        return None
    dt = vals["HZ1"][0] - vals["HZ0"][0]
    dj = vals["HZ1"][1] - vals["HZ0"][1]
    if dt <= 0 or dj <= 0:
        return None
    return int(round(dj / dt / 10.0) * 10)


def cmd_cpu(d, interval):
    script = CPU_SNAP.replace("{INTERVAL}", str(interval))
    out = d.run(script, marker="=== DONE ===", timeout=interval + 150)
    rc = d.last_rc  # 先存下来, detect_hz 会再执行命令覆盖 last_rc
    agg, procs, threads = parse_cpu_output(out)
    if agg is None:
        print("!! 未取到数据, 原始输出尾部:\n")
        print(out[-1500:])
        return rc
    hz = detect_hz(d)
    total = sum(agg.values()) or 1
    if hz:
        print(f"===== 总体 CPU ({interval}s 窗口, 实测 HZ={hz}, 1 jiffy={1000.0/hz:.2f}ms) =====")
    else:
        print(f"===== 总体 CPU ({interval}s 窗口, 单位为 jiffies; HZ 未探测到) =====")
    order = [("user", "user"), ("nice", "nice"), ("system", "sys"), ("idle", "idle"),
             ("iowait", "iowait"), ("irq", "irq"), ("softirq", "softirq"), ("steal", "steal")]
    for label, key in order:
        v = agg.get(key, 0)
        print(f"  {label:8s} {v:7d}  {100*v/total:6.2f}%")
    print(f"  {'total':8s} {total:7d}\n")
    user_pct = 100*(agg.get('user',0)+agg.get('nice',0))/total
    sys_pct = 100*agg.get('sys',0)/total
    idle_pct = 100*agg.get('idle',0)/total
    print(f"  汇总: user={user_pct:.2f}%  sys={sys_pct:.2f}%  idle={idle_pct:.2f}%\n")

    print(f"===== 进程 user/sys 分布 (窗口内 jiffies) =====")
    print(f"{'PID':>6} {'comm':<18} {'user':>8} {'sys':>8} {'total':>8} {'user%':>7} {'sys%':>7}")
    for pid, comm, u, s, t in procs:
        print(f"{pid:>6} {comm:<18} {u:>8} {s:>8} {t:>8} {100*u/t:>6.1f}% {100*s/t:>6.1f}%")

    print(f"\n===== 线程 user/sys 分布 Top40 (窗口内 jiffies) =====")
    print(f"{'TID':>6} {'comm':<18} {'user':>8} {'sys':>8} {'total':>8} {'user%':>7} {'sys%':>7}")
    for tid, comm, u, s, t in threads[:40]:
        print(f"{tid:>6} {comm:<18} {u:>8} {s:>8} {t:>8} {100*u/t:>6.1f}% {100*s/t:>6.1f}%")
    return rc


def main():
    ap = argparse.ArgumentParser(description="Telnet 设备调试驱动")
    ap.add_argument("sub", choices=["run", "script", "cpu", "mem", "ps", "uptime",
                                    "get", "put", "proc", "logs", "platform"],
                    help="子命令")
    ap.add_argument("arg", nargs="*",
                    help="run=命令字符串; script=脚本路径 [args]; ps=过滤关键字; "
                         "get=<远端路径> <本地路径>; put=<本地路径> <远端路径>")
    ap.add_argument("--host", default=os.environ.get("TELNET_HOST", DEFAULT_HOST),
                    help="板子 IP(必填; 也可用环境变量 TELNET_HOST)")
    ap.add_argument("--user", default=os.environ.get("TELNET_USER", DEFAULT_USER))
    ap.add_argument("--pass", dest="password",
                    default=os.environ.get("TELNET_PASS", DEFAULT_PASS))
    ap.add_argument("--port", type=int, default=int(os.environ.get("TELNET_PORT", DEFAULT_PORT)))
    ap.add_argument("--interval", type=int, default=5, help="cpu 采样间隔(秒)")
    ap.add_argument("--lines", type=int, default=200, help="logs 子命令每个文件输出的行数")
    ap.add_argument("--timeout", type=int, default=None,
                    help="命令超时(秒); 默认 run=40 script=60 get=300 put=120 cpu=interval+150")
    ap.add_argument("--platform", default=os.environ.get("FV_PLATFORM"),
                    help="目标平台 ax615/ax650/ax637(也可用 FV_PLATFORM); "
                         "用于平台画像(proc 采集能力、预期 HZ 等)，不影响连接")
    args = ap.parse_args()

    profile = load_platform(args.platform)

    if args.sub == "platform":
        if profile is None:
            sys.stderr.write(
                "ERROR: 需要 --platform ax615|ax650|ax637 (或 FV_PLATFORM)，"
                "且 data/skills/platforms/<platform>/profile.json 必须存在。\n"
            )
            sys.exit(2)
        build = profile.get("build", {})
        runtime = profile.get("runtime", {})
        caps = profile.get("capabilities", {})
        print("platform      %s (%s)" % (profile.get("platform"), profile.get("display_name")))
        print("profile       %s" % profile.get("_path"))
        print("rules         %s" % (Path(profile["_path"]).parent / "rules.md"))
        print("project       %s" % build.get("default_project"))
        print("binary        %s" % build.get("binary"))
        print("lib_paths     %s" % ":".join(runtime.get("lib_paths", [])))
        print("kernel_hz     %s (device.py 会在板端实测)" % (runtime.get("kernel_hz") or "unknown"))
        print("proc_ax_proc  %s" % caps.get("proc_ax_proc"))
        sys.exit(0)

    if not args.host:
        sys.stderr.write(
            "缺少板子 IP: 未传 --host 且未设置 TELNET_HOST。\n"
            "请先向用户询问板子 IP, 再加 --host <ip> 重试。\n"
        )
        sys.exit(2)

    if not args.password:
        sys.stderr.write(
            "缺少板端口令: 请通过 --pass 或环境变量 TELNET_PASS 提供。\n"
        )
        sys.exit(2)

    d = Device(args.host, args.user, args.password, args.port)
    rc = 0
    try:
        if args.sub == "run":
            cmd = " ".join(args.arg)
            print(d.run_cmd(cmd, timeout=args.timeout or 40))
            rc = d.last_rc
        elif args.sub == "script":
            if not args.arg:
                print("用法: device.py script <local.sh> [args...]")
                sys.exit(1)
            path = args.arg[0]
            rest = args.arg[1:]
            print(d.upload_and_run(path, rest, timeout=args.timeout or 60))
            rc = d.last_rc
        elif args.sub == "cpu":
            rc = cmd_cpu(d, args.interval)
        elif args.sub == "mem":
            print(d.run_cmd(
                "echo ===MEMINFO===; grep -E 'MemTotal|MemFree|MemAvailable|Buffers|Cached|SwapTotal|SwapFree' /proc/meminfo; "
                "echo ===FREE===; free; "
                "echo ===SLAB===; grep -E '^slab|^SReclaimable|^SUnreclaim' /proc/meminfo",
                timeout=args.timeout or 20))
            rc = d.last_rc
        elif args.sub == "ps":
            filt = args.arg[0] if args.arg else ""
            cmd = "ps -T -o pid,ppid,user,stat,vsz,rss,time,args"
            if filt:
                cmd += " | grep -i " + filt
            print(d.run_cmd(cmd, timeout=args.timeout or 20))
            rc = d.last_rc
        elif args.sub == "uptime":
            print(d.run_cmd(
                "echo ===UPTIME===; cat /proc/uptime; "
                "echo ===LOAD===; cat /proc/loadavg; "
                "echo ===PROCS===; ls /proc | grep -c '^[0-9]'",
                timeout=args.timeout or 15))
            rc = d.last_rc
        elif args.sub == "proc":
            supported = None
            if profile is not None:
                supported = profile.get("capabilities", {}).get("proc_ax_proc")
            if supported is False:
                sys.stderr.write(
                    "ERROR: 平台 %s 的画像声明 proc_ax_proc=false，/proc 采集项不适用。\n"
                    "改用 run \"cat /proc/...\" 逐项确认，或先更新 platforms/%s/profile.json。\n"
                    % (args.platform, args.platform)
                )
                sys.exit(2)
            if supported is None and profile is not None:
                sys.stderr.write(
                    "WARN: 平台画像未声明 proc_ax_proc（%s），按 AX650 布局探测；"
                    "缺失项会打印 (not present)。\n" % args.platform
                )
            print(d.run_cmd(PROC_DUMP, timeout=args.timeout or 60))
            rc = d.last_rc
        elif args.sub == "logs":
            print(d.run_cmd(LOGS_DUMP.replace("{LINES}", str(args.lines)),
                            timeout=args.timeout or 60))
            rc = d.last_rc
        elif args.sub == "get":
            if len(args.arg) < 2:
                print("用法: device.py get <远端路径> <本地路径>")
                sys.exit(1)
            print(d.pull_file(args.arg[0], args.arg[1], timeout=args.timeout or 300))
        elif args.sub == "put":
            if len(args.arg) < 2:
                print("用法: device.py put <本地路径> <远端路径>")
                sys.exit(1)
            print(d.push_file(args.arg[0], args.arg[1], timeout=args.timeout or 120))
    except RuntimeError as e:
        sys.stderr.write("ERROR: %s\n" % e)
        rc = 3
    finally:
        d.close()
    sys.exit(rc if isinstance(rc, int) else 0)



if __name__ == "__main__":
    main()
