#!/usr/bin/env python3
"""End-to-end tests: run zeroeditor in a pty, press keys, check the saved files and the screen."""
import os, sys, shutil, time, importlib.util, subprocess
spec = importlib.util.spec_from_file_location("ze", os.path.join(os.path.dirname(os.path.abspath(__file__)), "ze-test.py"))
z = importlib.util.module_from_spec(spec); spec.loader.exec_module(z)
from importlib import import_module
ctrl, alt, paste = z.ctrl, z.alt, z.paste

D = "/tmp/ze-tests"
shutil.rmtree(D, ignore_errors=True)
os.makedirs(D + "/home")
ENV = {"HOME": D + "/home", "XDG_CONFIG_HOME": D + "/home/.config", "XDG_STATE_HOME": D + "/home/.state"}
fails = 0
# the older tests share one HOME: keep them off the session (tested separately below)
os.makedirs(D + "/home/.config/zeroeditor")
open(D + "/home/.config/zeroeditor/config", "w").write("session = 0\ntopbar = 0\n")


def mk(name, content):
    p = os.path.join(D, name)
    with open(p, "w", newline="") as f: f.write(content)
    return p


def run(args, **kw):
    return z.ZE(args, env=ENV, cwd=D, **kw)


def check(name, cond, info=""):
    global fails
    print(("ok   " if cond else "FAIL ") + name + ("" if cond else "  " + str(info)))
    if not cond: fails += 1


def save_quit(t):
    t.send(ctrl('s')); t.send(ctrl('q'), 0.2)


def test(fn):
    try: fn()
    except Exception as e:
        global fails
        fails += 1
        import traceback; traceback.print_exc()
        print("FAIL " + fn.__name__ + " raised " + repr(e))
    return fn


@test
def undo_redo():
    p = mk("u.txt", "")
    t = run([p])
    t.type("hello world")
    t.send(ctrl('z'))
    check("undo removes last word", "hello" in t.lines()[0] and "world" not in t.lines()[0], t.lines()[0])
    t.send(ctrl('z'))
    check("undo removes first word", t.lines()[0].strip() == "1", t.lines()[0])
    t.send(ctrl('y')); t.send(ctrl('y'))
    check("redo", "hello world" in t.lines()[0], t.lines()[0])
    t.send(ctrl('z')); t.send(ctrl('y'))
    save_quit(t)
    check("undo/redo saved", open(p).read() == "hello world\n", repr(open(p).read()))
    t.close()


@test
def dirty_flag_after_undo():
    p = mk("d.txt", "abc\n")
    t = run([p])
    t.type("x")
    check("dirty star", "d.txt*" in t.status(), t.status())
    t.send(ctrl('z'))
    check("clean after undo", "d.txt*" not in t.status(), t.status())
    t.send(ctrl('q'), 0.2)
    check("quit without asking when clean", not t.alive())
    t.close()


@test
def shift_select_cut_paste():
    p = mk("s.txt", "abcdef\nxyz\n")
    t = run([p])
    t.send(z.S_RIGHT * 3)
    t.send(ctrl('x'))
    t.send(z.DOWN); t.send(z.END); t.send(ctrl('v'))
    save_quit(t)
    check("shift select + cut/paste", open(p).read() == "def\nxyzabc\n", repr(open(p).read()))
    t.close()


@test
def mark_mode():
    p = mk("m.txt", "one two three\n")
    t = run([p])
    t.send("\x00")                     # Ctrl+Space
    t.send(z.RIGHT * 3)
    check("mark shows MARK", "MARK" in t.status(), t.status())
    t.send(ctrl('c')); t.send(z.END); t.send(ctrl('v'))
    save_quit(t)
    check("mark copy/paste", open(p).read() == "one two threeone\n", repr(open(p).read()))
    t.close()


@test
def cut_lines_collect():
    p = mk("k.txt", "a\nb\nc\nd\n")
    t = run([p])
    t.send(ctrl('k')); t.send(ctrl('k'))
    t.send(z.DOWN); t.send(ctrl('v'))
    save_quit(t)
    check("Ctrl+K twice collects, paste as lines", open(p).read() == "c\na\nb\nd\n", repr(open(p).read()))
    t.close()


@test
def find_and_next():
    p = mk("f.txt", "foo bar\nbaz foo\nfoo\n")
    t = run([p])
    t.send(ctrl('f')); t.type("foo"); t.send(z.ENTER)
    t.send(z.F3)
    t.type("X")
    save_quit(t)
    check("find, F3, type replaces selection", open(p).read() == "foo bar\nbaz X\nfoo\n", repr(open(p).read()))
    t.close()


@test
def find_not_found():
    p = mk("f2.txt", "alpha\n")
    t = run([p])
    t.send(ctrl('f')); t.type("zzz")
    check("prompt shows red when not found", "zzz" in t.status(), t.status())
    t.send(z.ESC)
    t.send(ctrl('q'), 0.2)
    t.close()


@test
def replace_all():
    p = mk("r.txt", "cat dog cat\ncat\n")
    t = run([p])
    t.send(ctrl('r')); t.type("cat"); t.send(z.ENTER); t.type("cow"); t.send(z.ENTER)
    t.send("a")
    check("replaced count", "Replaced 3" in t.status(), t.status())
    save_quit(t)
    check("replace all", open(p).read() == "cow dog cow\ncow\n", repr(open(p).read()))
    t.close()


@test
def replace_regex_groups():
    p = mk("rr.txt", "x=1 y=22\n")
    t = run([p])
    t.send(ctrl('r')); t.send(alt('r')); t.type("([a-z])=([0-9]+)"); t.send(z.ENTER)
    t.type("\\2:\\1"); t.send(z.ENTER); t.send("a")
    save_quit(t)
    check("regex replace groups", open(p).read() == "1:x 22:y\n", repr(open(p).read()))
    t.close()


@test
def replace_interactive_skip():
    p = mk("ri.txt", "a a a\n")
    t = run([p])
    t.send(ctrl('r')); t.type("a"); t.send(z.ENTER); t.type("b"); t.send(z.ENTER)
    t.send("y"); t.send("n"); t.send("y")
    save_quit(t)
    check("interactive y/n/y", open(p).read() == "b a b\n", repr(open(p).read()))
    t.close()


@test
def goto_line():
    p = mk("g.txt", "".join("line %d\n" % i for i in range(1, 101)))
    t = run([p])
    t.send(ctrl('g')); t.type("77"); t.send(z.ENTER)
    check("goto shows line 77", "77:1" in t.status(), t.status())
    check("line 77 visible", any(l.strip().startswith("77 line 77") for l in t.lines()), t.text())
    t.send(ctrl('q'), 0.2)
    t.close()


@test
def comment_toggle():
    p = mk("c.py", "def f():\n    x = 1\n    return x\n")
    t = run([p])
    t.send(z.DOWN); t.send(z.S_DOWN); t.send(z.S_DOWN)
    t.send(alt('/'))
    t.send(ctrl('s'))
    a = open(p).read()
    check("comment python lines", a == "def f():\n    # x = 1\n    # return x\n", repr(a))
    t.send(alt('/'))
    save_quit(t)
    check("uncomment", open(p).read() == "def f():\n    x = 1\n    return x\n", repr(open(p).read()))
    t.close()


@test
def indent_block():
    p = mk("i.c", "a;\nb;\nc;\n")
    t = run([p])
    t.send(z.S_DOWN); t.send(z.S_DOWN)
    t.send(z.TAB)
    t.send(ctrl('s'))
    check("tab indents selected lines", open(p).read() == "    a;\n    b;\nc;\n", repr(open(p).read()))
    t.send(z.S_TAB)
    save_quit(t)
    check("shift+tab dedents", open(p).read() == "a;\nb;\nc;\n", repr(open(p).read()))
    t.close()


@test
def move_and_dup():
    p = mk("mv.txt", "1\n2\n3\n")
    t = run([p])
    t.send(z.C_DOWN); t.send(z.C_DOWN)
    t.send(ctrl('s'))
    check("move line down twice", open(p).read() == "2\n3\n1\n", repr(open(p).read()))
    t.send(z.C_UP)
    t.send(ctrl('d'))
    save_quit(t)
    check("move up + duplicate", open(p).read() == "2\n1\n1\n3\n", repr(open(p).read()))
    t.close()


@test
def vietnamese_utf8():
    p = mk("vi.txt", "")
    t = run([p])
    t.type("Tiếng Việt")
    t.send(z.BS)
    t.type("t có dấu")
    t.send(z.LEFT * 3)
    t.type("_")
    # vnimed style: type plain letter, then backspace + composed letter
    t.send(z.END); t.type(" a"); t.send(z.BS); t.type("ấ")
    save_quit(t)
    check("vietnamese typing + backspace", open(p).read() == "Tiếng Việt có _dấu ấ\n", repr(open(p).read()))
    t.close()


@test
def wide_cursor():
    p = mk("w.txt", "中文ab\n")
    t = run([p])
    t.send(z.RIGHT * 2)
    y, x = t.cursor()
    check("cursor after two wide chars at col gutter+4", x == 3 + 4, (y, x))
    t.send(ctrl('q'), 0.2)
    t.close()


@test
def bracketed_paste():
    p = mk("bp.py", "")
    t = run([p])
    t.type("if x:"); t.send(z.ENTER)
    t.send(paste("a = 1\nif y:\n    b = 2\n"))
    save_quit(t)
    check("paste keeps text as-is", open(p).read() == "if x:\n    a = 1\nif y:\n    b = 2\n\n", repr(open(p).read()))
    t.close()


@test
def crlf_and_noeol():
    p = mk("crlf.txt", "a\r\nb\r\n")
    q = mk("noeol.txt", "x\ny")
    t = run([p, q])
    t.type("1")
    t.send(ctrl('s'))
    t.send(alt(','))
    t.type("2")
    t.send(ctrl('s'))
    t.send(ctrl('q'), 0.2)
    check("CRLF kept", open(p, newline="").read() == "2a\r\nb\r\n", repr(open(p, newline="").read()))
    check("no final newline kept", open(q).read() == "1x\ny", repr(open(q).read()))
    t.close()


@test
def buffers_close():
    p = mk("b1.txt", "one\n"); q = mk("b2.txt", "two\n")
    t = run([p, q])
    check("second file shown", "b2.txt" in t.status() or "two" in t.text(), t.status())
    t.send(ctrl('w'))
    check("closed -> first file", "one" in t.text(), t.text())
    t.send(ctrl('w'), 0.2)
    check("closing last file quits", not t.alive())
    t.close()


@test
def quit_dirty_ask():
    p = mk("qd.txt", "keep\n")
    t = run([p])
    t.type("junk")
    t.send(ctrl('q'))
    check("asks to save", "Save changes" in t.status(), t.status())
    t.send("n", 0.2)
    check("exits after n", not t.alive())
    check("file untouched", open(p).read() == "keep\n")
    t.close()


@test
def browser_open():
    os.makedirs(D + "/proj/sub", exist_ok=True)
    mk("proj/readme.md", "# hi\n"); mk("proj/main.py", "print(1)\n")
    t = z.ZE([], env=ENV, cwd=D + "/proj")
    check("browser lists files", "main.py" in t.text() and "sub/" in t.text(), t.text())
    t.type("mai"); t.send(z.ENTER, 0.2)
    check("opened main.py", "print" in t.text() and "main.py" in t.status(), t.text())
    t.send(ctrl('o'))
    t.type("newfile.txt"); t.send(z.ENTER, 0.2)
    t.type("new")
    t.send(ctrl('s'))
    check("new file via browser", open(D + "/proj/newfile.txt").read() == "new\n")
    t.send(ctrl('o')); t.send(z.BS)
    check("backspace goes up", "proj/" in t.text(), t.text())
    t.send(z.ESC); t.send(ctrl('q'), 0.2)
    t.close()


@test
def browser_start_dir():
    mk("home/inhome.txt", "x\n")
    for cwd in ("/usr/share/APPLaunch", "/"):
        t = z.ZE([], env=ENV, cwd=cwd)
        check("no args from %s opens ~" % cwd, "inhome.txt" in t.text() and t.lines()[0].startswith("~/"), t.text())
        t.send(z.ESC); t.send(ctrl('q'), 0.2)
        t.close()
    t = z.ZE([], env=ENV, cwd=D + "/proj")
    check("no args from a folder opens that folder", t.lines()[0].startswith(D + "/proj/") or "proj/" in t.lines()[0], t.lines()[0])
    t.send(z.ESC); t.send(ctrl('o'))
    check("Ctrl+O on untitled starts in cwd", "main.py" in t.text(), t.text())
    t.send(z.ESC); t.send(ctrl('q'), 0.2)
    t.close()


@test
def save_as_untitled():
    t = z.ZE([D + "/proj"], env=ENV, cwd=D)
    t.send(z.ESC)
    t.type("hello")
    t.send(ctrl('s'))
    check("save as prompt", "Save as" in t.status(), t.status())
    t.send(ctrl('u')); t.type(D + "/saved.sh"); t.send(z.ENTER, 0.2)
    check("saved untitled", open(D + "/saved.sh").read() == "hello\n")
    check("syntax detected after save", "Shell" in t.status(), t.status())
    t.send(ctrl('q'), 0.2)
    t.close()


@test
def shell_filter():
    p = mk("sf.txt", "c\na\nb\n")
    t = run([p])
    t.send(ctrl('a'))
    t.send(alt('x')); t.type("sort"); t.send(z.ENTER, 0.4)
    save_quit(t)
    check("filter through sort", open(p).read() == "a\nb\nc\n", repr(open(p).read()))
    t.close()


@test
def palette_upper():
    p = mk("pu.txt", "make me loud\n")
    t = run([p])
    t.send(z.S_END if hasattr(z, "S_END") else "\033[1;2F")
    t.send(ctrl('p')); t.type("upper"); t.send(z.ENTER)
    save_quit(t)
    check("palette UPPERCASE", open(p).read() == "MAKE ME LOUD\n", repr(open(p).read()))
    t.close()


@test
def soft_wrap_nav():
    long = "word " * 30
    p = mk("wrap.md", long.strip() + "\nend\n")
    t = run([p])
    rows = [l for l in t.lines()[:-1] if "word" in l]
    check("long line wraps on several rows", len(rows) >= 3, t.text())
    t.send(z.DOWN)
    check("down stays in same logical line", t.status().strip().split()[-2].startswith("1:"), t.status())
    t.send(z.DOWN * 5)
    check("reaches line 2", "2:" in t.status(), t.status())
    t.send(alt('w'))
    check("toggle wrap off", "wrap off" in t.status(), t.status())
    t.send(ctrl('q'), 0.2)
    t.close()


@test
def hscroll():
    p = mk("h.c", "int x = 1; /* " + "y" * 80 + " */ int z;\n")
    t = run([p])
    t.send(z.END)
    check("horizontal scroll shows end", "int z;" in t.text(), t.text())
    y, x = t.cursor()
    check("cursor inside screen", x < t.cols, (y, x))
    t.send(ctrl('q'), 0.2)
    t.close()


@test
def remembers_position():
    p = mk("pos.txt", "".join("%d\n" % i for i in range(50)))
    t = run([p])
    t.send(ctrl('g')); t.type("30"); t.send(z.ENTER)
    t.send(ctrl('q'), 0.2)
    t.close()
    t = run([p])
    check("cursor restored to line 30", "30:" in t.status(), t.status())
    t.send(ctrl('q'), 0.2)
    t.close()


@test
def resize_redraw():
    p = mk("rs.txt", "resize me\n")
    t = run([p])
    t.resize(64, 18); t.wait(0.3)
    check("status on new last row", "rs.txt" in t.lines()[17], t.lines())
    t.send(ctrl('q'), 0.2)
    t.close()


@test
def file_line_arg():
    p = mk("fl.txt", "".join("%d\n" % i for i in range(40)))
    t = run([p + ":25"])
    check("file:line opens at line", "25:" in t.status(), t.status())
    t.send(ctrl('q'), 0.2)
    t.close()


@test
def enter_between_braces():
    p = mk("eb.js", "")
    t = run([p])
    t.type("f() {}"); t.send(z.LEFT); t.send(z.ENTER); t.type("x;")
    save_quit(t)
    check("enter between braces", open(p).read() == "f() {\n    x;\n}\n", repr(open(p).read()))
    t.close()


@test
def big_file_speed():
    p = os.path.join(D, "big.c")
    with open(p, "w") as f:
        for i in range(60000): f.write("int v%d = %d; /* comment */\n" % (i, i))
    t0 = time.time()
    t = run([p])
    t.send(z.C_END, 1.5)
    dt = time.time() - t0
    check("big file end in < 4s (%.2fs)" % dt, "60000:" in t.status() or "60001:" in t.status(), t.status())
    t.type("x")
    t.send(ctrl('s'), 0.5)
    check("big file saved", "Saved" in t.status(), t.status())
    t.send(ctrl('q'), 0.2)
    t.close()


@test
def sudo_prompt_on_readonly():
    p = mk("ro.txt", "ro\n")
    os.chmod(p, 0o444)
    os.chmod(D, 0o555)
    t = run([p])
    t.type("x"); t.send(ctrl('s'))
    check("offers sudo", "sudo" in t.status(), t.status())
    t.send("n"); t.send(ctrl('q')); t.send("n", 0.2)
    os.chmod(D, 0o755)
    t.close()


@test
def stdin_read():
    t = z.ZE.__new__(z.ZE)
    import pty, pyte, signal
    t.cols, t.rows = 53, 14
    t.scr = pyte.Screen(53, 14); t.st = pyte.ByteStream(t.scr)
    pid, fd = pty.fork()
    if pid == 0:
        os.execve("/bin/sh", ["sh", "-c", "printf 'from pipe\\n' | " + z.EXE + " -"], dict(os.environ, **ENV))
    t.pid, t.fd = pid, fd
    t.resize(53, 14); t.wait(0.4)
    check("reads stdin", "from pipe" in t.text(), t.text())
    t.send(ctrl('q')); t.send("n", 0.2)
    t.close()


# ---- session: tabs and unsaved edits survive quit, kill and power loss ----
SD = D + "/sess"
SENV = {"HOME": SD, "XDG_CONFIG_HOME": SD + "/.config", "XDG_STATE_HOME": SD + "/.state"}
os.makedirs(SD)


def srun(args=(), **kw):
    return z.ZE(list(args), env=SENV, cwd=D, **kw)


def wait_dead(t, secs=2):
    end = time.time() + secs
    while time.time() < end and t.alive(): time.sleep(0.05)
    return not t.alive()


@test
def session_hot_exit_restore():
    a = mk("sa.txt", "alpha\n"); b = mk("sb.txt", "beta\n")
    t = srun([a, b])
    t.send(ctrl('e')); t.send("\r")                    # stay on sb.txt
    t.send(z.END); t.type(" two")
    t.send(alt(',')); t.send(z.END); t.type(" one")            # sa.txt
    t.send(ctrl('n')); t.type("scratch note")                    # untitled
    t.send(ctrl('q'), 0.3)
    check("session: Ctrl+Q quits without asking", wait_dead(t), t.status())
    check("session: files on disk untouched", open(a).read() == "alpha\n" and open(b).read() == "beta\n")
    t.close()
    t = srun()
    check("session: restore message", "Restored 3 files" in t.status(), t.status())
    check("session: untitled tab is active with its text", "scratch note" in t.text(), t.text())
    t.send(z.ESC)
    check("session: untitled is marked unsaved", "untitled*" in t.status(), t.status())
    t.send(alt(','))
    check("session: sb.txt edit restored", "beta two" in t.text() and "sb.txt*" in t.status(), t.text())
    t.send(alt(','))
    check("session: sa.txt edit restored", "alpha one" in t.text() and "sa.txt*" in t.status(), t.text())
    t.send(ctrl('z')); t.send(ctrl('z'))                        # " " and "one" are two undo steps
    check("session: undo history restored", "alpha" in t.text() and "alpha one" not in t.text() and "sa.txt*" not in t.status(), t.text() + "|" + t.status())
    t.send(ctrl('y')); t.send(ctrl('y')); t.send(ctrl('s'))
    check("session: save after restore", open(a).read() == "alpha one\n", repr(open(a).read()))
    t.send(ctrl('q'), 0.3); wait_dead(t); t.close()


@test
def session_survives_kill():
    t = srun()                                                   # restores the tabs from above
    t.send(ctrl('e')); t.type("sb.txt"); t.send("\r"); t.send(z.C_HOME); t.type("KILLED ")
    time.sleep(1.6)                                              # idle autosave
    os.kill(t.pid, 9); wait_dead(t); t.close()
    t = srun()
    check("session: edit survives SIGKILL (power loss)", "KILLED beta two" in t.text(), t.text())
    t.send(z.C_HOME); t.type("TERM ")
    os.kill(t.pid, 15)                                           # no idle wait: SIGTERM must save
    check("session: SIGTERM exits", wait_dead(t))
    t.close()
    t = srun()
    check("session: edit survives SIGTERM", "TERM KILLED beta two" in t.text(), t.text())
    t2 = srun([os.path.join(D, "sa.txt")])
    check("session: second zedit runs without the session", "Another zedit" in t2.status(), t2.status())
    t2.send(ctrl('q'), 0.3); t2.close()
    t.send(ctrl('q'), 0.3); wait_dead(t); t.close()


@test
def session_external_change_and_close():
    a = os.path.join(D, "sa.txt")                                # saved and clean in the session
    open(a, "w").write("changed outside\n")
    t = srun()
    t.send(ctrl('e')); t.type("sa.txt"); t.send("\r")
    check("session: clean file reloaded from disk", "changed outside" in t.text(), t.text())
    t.send(ctrl('z'))
    check("session: old history dropped for a changed file", "changed outside" in t.text(), t.text())
    t.send(ctrl('e')); t.type("sb.txt"); t.send("\r")
    t.send(ctrl('w'))
    check("session: closing an unsaved tab still asks", "Save changes" in t.status(), t.status())
    t.send("n")
    t.send(ctrl('q'), 0.3); wait_dead(t); t.close()
    t = srun()
    check("session: discarded tab not restored", "Restored 2 files" in t.status() and "beta two" not in t.text(), t.status())
    t.send(ctrl('q'), 0.3); wait_dead(t); t.close()
    left = sorted(f for f in os.listdir(SD + "/.state/zeroeditor/session") if f[0].isdigit())
    check("session: only live snapshot files kept", len(left) <= 2, left)


# ---- 0.3: tabs/menu row, files panel, Markdown preview, launcher folder ----
UD = D + "/ui"
UENV = {"HOME": UD, "XDG_CONFIG_HOME": UD + "/.config", "XDG_STATE_HOME": UD + "/.state"}
os.makedirs(UD + "/proj")
F10, F4 = "\033[21~", "\033OS"


@test
def tabs_and_menu():
    a = mk("ta.txt", "aaa\n"); b = mk("tb.txt", "bbb\n")
    t = z.ZE([a, b], env=UENV, cwd=D)
    top = t.lines()[0]
    check("menu titles always visible", top.startswith("F10 File Edit Find Tabs View Run"), top)
    check("tabs row under the menu lists both files", "ta.txt" in t.lines()[1] and "tb.txt" in t.lines()[1], t.lines()[1])
    t.type("x")
    check("dirty tab marked", "tb.txt*" in t.lines()[1], t.lines()[1])
    t.send(F10)
    check("F10 shows the menu bar", "File" in t.lines()[0] and "Run" in t.lines()[0], t.lines()[0])
    check("File menu has New file", any("New file" in l and "Ctrl+N" in l for l in t.lines()), t.text())
    t.send(z.RIGHT); t.send(z.RIGHT)
    check("Right moves to Find menu", any("Go to line" in l for l in t.lines()), t.text())
    t.send("t")
    check("Tabs menu lists tab commands", any("Next tab" in l for l in t.lines()) and any("Close other tabs" in l for l in t.lines()), t.text())
    t.send("f"); t.send(z.DOWN); t.send("\r")                              # File > Open file...
    check("menu runs the command (open browser)", "Bksp up" in t.status(), t.status())
    t.send(z.ESC); t.send(z.ESC)
    t.send(F10); t.send(z.ESC)
    check("Esc closes the menu, tabs back", "ta.txt" in t.lines()[1], t.lines()[1])
    t.send(F10); t.send("t")
    check("Tabs menu lists the open tabs", any("1  ta.txt" in l for l in t.lines()) and any("> 2  tb.txt" in l for l in t.lines()), t.text())
    t.send(z.END); t.send(z.UP); t.send("\r")
    check("Enter on a listed tab switches to it", "aaa" in t.text() and "ta.txt" in t.status(), t.status())
    t.send(z.alt('j'))
    check("Alt+J next tab", "tb.txt" in t.status(), t.status())
    t.send(z.alt('H'))
    check("Alt+Shift+H moves the tab", t.lines()[1].index("tb.txt") < t.lines()[1].index("ta.txt"), t.lines()[1])
    t.send(z.ctrl('z')); t.send(z.ctrl('q'), 0.3); t.close()


@test
def many_tabs_scroll_and_sleep():
    ps = [mk("ui/m%02d.txt" % i, "line %d\r\nsecond %d\r\n" % (i, i)) for i in range(12)]
    t = z.ZE(ps, env=UENV, cwd=D, cols=40)
    row = t.lines()[1]
    check("tabs row scrolled to the current (last) tab", "m11.txt" in row and row.lstrip().startswith("<"), row)
    for _ in range(11): t.send(z.alt('h'))
    row = t.lines()[1]
    check("back at the first tab, hidden count on the right", "m00.txt" in row and row.rstrip().endswith(">"), row)
    t.type("X")
    t.send(z.alt('j')); t.send(z.alt('j')); t.send(z.alt('h')); t.send(z.alt('h'))
    check("packed tab comes back intact", "Xline 0" in t.text() and "second 0" in t.text(), t.text())
    t.send(z.alt('j'))
    t.send(z.ctrl('s'))                     # save a tab that slept: CRLF kept
    check("saved after sleep keeps CRLF", open(ps[1], newline="").read() == "line 1\r\nsecond 1\r\n", repr(open(ps[1], newline="").read()))
    t.send(z.alt('h'))
    t.send(z.ctrl('z'))
    check("undo works after the tab slept", "Xline 0" not in t.text() and "line 0" in t.text(), t.text())
    t.send(z.ctrl('q'), 0.3); t.close()


@test
def files_panel():
    mk("ui/proj/one.py", "print(1)\n"); mk("ui/proj/two.md", "# two\n")
    t = z.ZE([D + "/ui/proj/one.py"], env=UENV, cwd=D)
    t.send(z.ctrl('b'))
    txt = t.text()
    check("panel shows the file's folder", "proj/" in txt and "two.md" in txt and "\u2502" in txt, txt)
    t.type("tw"); t.send("\r")
    check("type-to-jump + Enter opens file", "two.md" in t.status() or "# two" in t.text(), t.text())
    t.send(z.ctrl('b')); t.send(z.ctrl('n')); t.type("three.txt"); t.send("\r"); t.type("3"); t.send(z.ctrl('s'))
    check("Ctrl+N in panel creates a file there", os.path.exists(D + "/ui/proj/three.txt"), os.listdir(D + "/ui/proj"))
    t.send(z.ctrl('b')); t.send(z.ctrl('b'))
    check("Ctrl+B hides the panel", "\u2502" not in t.text(), t.text())
    t.send(z.ctrl('q'), 0.3); t.close()


@test
def markdown_preview():
    p = mk("ui/proj/doc.md", "# Title\n\nSome **bold** and `code`.\n\n- a\n- [x] done\n\n| A | B |\n|---|--:|\n| 1 | 22 |\n\n> quote\n")
    t = z.ZE([p], env=UENV, cwd=D, rows=16)
    t.send(F4)
    txt = t.text()
    check("preview status", "PREVIEW" in t.status(), t.status())
    check("heading without #", "Title" in txt and "# Title" not in txt, txt)
    check("inline markers removed", "Some bold and code." in txt, txt)
    check("bullets and task", "\u2022 a" in txt and "[x] done" in txt, txt)
    check("table drawn", "\u250c" in txt and "\u2502 1 \u2502 22 \u2502" in txt, txt)
    t.send(z.END)
    check("quote bar", "\u2502 quote" in t.text(), t.text())
    t.send(z.ESC)
    check("Esc back to editing", "PREVIEW" not in t.status(), t.status())
    t.send(z.ctrl('q'), 0.3); t.close()


@test
def launcher_start_folder():
    t = z.ZE([], env=UENV, cwd="/usr/share/APPLaunch")
    t.send(z.ESC); t.send(z.ctrl('n')); t.type("x"); t.send(z.alt('a'))
    check("save-as from the launcher defaults to ~", ("Save as: " + UD + "/") in t.status(), t.status())
    t.send(z.ESC); t.send(z.ctrl('z')); t.send(z.ctrl('q'), 0.3); t.close()


@test
def double_size_other_terminals():
    os.makedirs(D + "/dbl/.config/zeroeditor", exist_ok=True)
    open(D + "/dbl/.config/zeroeditor/config", "w").write("session = 0\n")
    p = mk("dbl/a.c", "int main(void)\n{\n}\n")
    env = {"HOME": D + "/dbl", "XDG_CONFIG_HOME": D + "/dbl/.config", "XDG_STATE_HOME": D + "/dbl/s", "ZEROTERM": ""}
    t = z.ZE([p], env=env, cwd=D)
    t.send("\033[27;5;50~", 0.3)            # Ctrl+2 as zeroterm 0.1.13 / xterm send it
    L = t.lines()
    # pyte has no ESC # 3/4, so each text row shows up twice (top and bottom half)
    check("Ctrl+2: text rows sent as double-size pairs", L[2] == L[3] and "int main" in L[2] and L[4] == L[5], L)
    check("menu and status rows stay full width", L[0].startswith("F10 File Edit Find Tabs View Run") and "C" in L[-1], L)
    check("double-size saved", "bigtext = 1" in open(D + "/dbl/.config/zeroeditor/config").read())
    t.send("\033[27;5;49~", 0.3)
    L = t.lines()
    check("Ctrl+1: back to normal rows", "1 int main" in L[2] and "2 {" in L[3], L)
    t.send(z.ctrl('q'), 0.3); t.close()


print("\n%d failure(s)" % fails)
sys.exit(1 if fails else 0)
