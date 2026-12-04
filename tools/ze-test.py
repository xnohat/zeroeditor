#!/usr/bin/env python3
"""Drive zeroeditor in a pseudo-terminal and read its screen with pyte.

    t = ZE(["file.txt"]); t.send("hello"); t.send(CTRL_S); print(t.text()); t.close()
"""
import os, pty, select, struct, fcntl, termios, time, signal
import pyte

EXE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "zeroeditor")
UP, DOWN, RIGHT, LEFT = "\033[A", "\033[B", "\033[C", "\033[D"
HOME, END, PGUP, PGDN, DEL = "\033[H", "\033[F", "\033[5~", "\033[6~", "\033[3~"
S_RIGHT, S_LEFT, S_DOWN, S_UP = "\033[1;2C", "\033[1;2D", "\033[1;2B", "\033[1;2A"
C_UP, C_DOWN, C_RIGHT, C_LEFT = "\033[1;5A", "\033[1;5B", "\033[1;5C", "\033[1;5D"
C_HOME, C_END = "\033[1;5H", "\033[1;5F"
F1, F3, S_F3, F5 = "\033OP", "\033OR", "\033[1;2R", "\033[15~"
ESC, ENTER, BS, TAB, S_TAB = "\033", "\r", "\x7f", "\t", "\033[Z"


def ctrl(c): return chr(ord(c.lower()) & 0x1f)
def alt(c): return "\033" + c
def paste(s): return "\033[200~" + s + "\033[201~"


class ZE:
    def __init__(self, args=(), cols=53, rows=14, env=None, cwd=None):
        self.cols, self.rows = cols, rows
        self.scr = pyte.Screen(cols, rows)
        self.st = pyte.ByteStream(self.scr)
        pid, fd = pty.fork()
        if pid == 0:
            e = dict(os.environ, TERM="xterm-256color")
            e.update(env or {})
            if cwd: os.chdir(cwd)
            os.execve(EXE, [EXE, *args], e)
        self.pid, self.fd = pid, fd
        self.resize(cols, rows)
        self.wait()

    def resize(self, cols, rows):
        self.cols, self.rows = cols, rows
        self.scr.resize(rows, cols)
        fcntl.ioctl(self.fd, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))
        os.kill(self.pid, signal.SIGWINCH)

    def pump(self, t=0.05):
        end = time.time() + t
        while True:
            r, _, _ = select.select([self.fd], [], [], max(0, end - time.time()))
            if not r: break
            try: d = os.read(self.fd, 65536)
            except OSError: break
            if not d: break
            self.st.feed(d)
            end = time.time() + t

    def wait(self, t=0.25): self.pump(t)

    def send(self, s, t=0.08):
        os.write(self.fd, s.encode())
        self.pump(t)

    def type(self, s, t=0.08):
        for ch in s:
            os.write(self.fd, ch.encode())
            time.sleep(0.002)
        self.pump(t)

    def lines(self): return [l.rstrip() for l in self.scr.display]
    def text(self): return "\n".join(self.lines())
    def status(self): return self.scr.display[self.rows - 1]
    def cursor(self): return (self.scr.cursor.y, self.scr.cursor.x)

    def alive(self):
        try: return os.waitpid(self.pid, os.WNOHANG) == (0, 0)
        except ChildProcessError: return False

    def close(self):
        try: os.kill(self.pid, signal.SIGKILL); os.waitpid(self.pid, 0)
        except Exception: pass
        os.close(self.fd)
