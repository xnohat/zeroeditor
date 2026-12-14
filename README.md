# zeroeditor

A small text editor for the **M5Stack CardputerZero** (320×170 screen, 46-key keyboard). It runs in a terminal, and is made to feel at home inside [zeroterm](https://github.com/xnohat/zeroterm). It also works over SSH in any xterm-compatible terminal.

- Written in C with no libraries (no ncurses). The binary is about **135 KB** and uses about **1 MB** of RAM.
- Syntax highlighting for C/C++, Python, JavaScript/TypeScript, Shell, Go, Rust, Java/Kotlin, Lua, CSS, JSON, Makefile, Markdown, Diff, config files (INI/TOML/YAML/systemd/.desktop) and HTML/XML.
- Soft wrap (on by default for Markdown and plain text), line numbers, matching-bracket highlight.
- Undo/redo (one word at a time), find with live highlighting (plain, case or regex), replace with `\1` groups, go to line.
- Menu bar always on the top row, labelled with its key: `F10 File Edit Find Tabs View Run` (F10 or Alt+E opens it).
- Tabs row under it: the open files (current one highlighted, `*` = unsaved). With more tabs than fit it scrolls to keep the current one in view; `<3` / `2>` count the tabs hidden on each side. The Tabs menu lists every tab to jump to.
- Light on RAM with many tabs: a tab that is not on screen is packed into one block (about the file's size, instead of ~2.5x as separate lines) and unpacked when you switch back. 20 tabs of an 80 KB file: 2.0 MB heap instead of 4.0 MB.
- Files panel on the left (Ctrl+B): browse folders, open files, create new files, while you edit.
- Markdown preview (F4): headings, bold/italic/strike, inline code, links, nested and task lists, quotes and GitHub alerts, fenced code with syntax colours, GFM tables (aligned, cells wrap to fit), rules, HTML entities.
- A file browser and a command palette that doubles as help.
- Auto-indent, Tab/Shift+Tab on a selection, comment toggle, move/duplicate lines.
- Clipboard shared with zeroterm (`ztcopy`/`ztpaste`). Over SSH it uses OSC 52.
- Vietnamese input through zeroterm's vnimed (Alt+Z). CJK and emoji widths match zeroterm.
- Run the current file (F5). Pipe the selection through a shell command (Alt+X).
- Safe saves (temp file + rename, keeps permissions). Offers `sudo` when a file is read-only. Remembers the cursor position per file.
- Session restore: open tabs, unsaved edits (even in files never saved), undo/redo history and cursors are autosaved (after 1 s idle, at least every 5 s while typing, and on SIGHUP/SIGTERM) and come back on the next start, even after a power cut.

> Tiếng Việt: [xem bên dưới](#tiếng-việt)

## Install

```bash
sudo apt install ./zeroeditor_0.5.2_arm64.deb
```

Or from source (needs only `gcc` and `make`):

```bash
make && sudo make install
```

This installs the command **`zedit`** (`/usr/bin/zedit`) and a **ZeroEditor** launcher icon. The icon runs `zeroterm -e zedit`. The launcher reads its app list only at startup, so run `systemctl --user restart APPLaunch` (or reboot) to see the icon.

## Usage

```bash
zedit                  # file browser in the current folder
zedit notes.md app.py  # open several files (Alt+H / Alt+J to switch)
zedit main.c:120       # open at line 120 (also file:line:col and +LINE file)
zedit ~/project        # browse a folder
dmesg | zedit -        # edit text from a pipe
```

With no file, the browser opens in the current folder. From the launcher icon (or when the current folder is `/` or can't be read) it opens in your home folder `~`, and new files are saved there too.

Set it as your editor: `export EDITOR=zedit` (git, crontab -e, ...).

## Keys

The CardputerZero has no arrow keys. In zeroterm: **Fn+F/X/Z/C** = ↑ ↓ ← →, **Fn+K/N** = Home/End, **Fn+L/M** = PgUp/PgDn, **Fn+1…0** = F1…F10. Ctrl/Alt/Shift are sticky: tap once for the next key, tap twice to lock.

zeroterm keeps Alt+Q S U F O V T N P Z K 1 2 for itself, so the editor uses Ctrl keys.

| Key | Action |
|---|---|
| **Ctrl+P** | Command palette: every command with its key. Type to filter. |
| **F10** (Fn+0) / Alt+E | Open the menu bar (no mouse on the CardputerZero). ←/→ menus, ↑/↓ items, Enter runs, Esc closes. While it is open the orange letter jumps to a menu: F File, E Edit, I Find, T Tabs, V View, R Run. |
| **F1** | Help: every command with its key, then the CardputerZero key tips |
| **Ctrl+B** | Files panel: show it, focus it, hide it. In the panel: Enter/→ open, ←/Bksp up, type to jump, Ctrl+N new file in that folder, Alt+D dotfiles, Esc/Tab back to the text. |
| **F4** | Markdown preview. ↑/↓, PgUp/PgDn (Space/b), Home/End to scroll; Ctrl+B panel; Esc/F4 back to editing at the same place. |
| Ctrl+S / Alt+A | Save / Save as |
| Ctrl+O / Ctrl+N | Open (file browser) / New file |
| Ctrl+W / Ctrl+Q | Close tab (asks before discarding changes) / Quit (keeps everything for next time) |
| Alt+H / Alt+J | Previous / next tab: two keys on the CardputerZero (`,` `.` and the arrows need Sym/Fn there). Alt+, / Alt+. and Alt+←/→ also work on a USB keyboard. |
| Ctrl+E | List of open tabs |
| Alt+Shift+H / J | Move the tab left / right. The Tabs menu (F10, T) also lists every open tab and closes the others. |
| Ctrl+Z / Ctrl+Y | Undo / Redo |
| Ctrl+C / Ctrl+X / Ctrl+V | Copy / Cut / Paste. With no selection they act on the whole line. |
| **Ctrl+Space** or Alt+M | Start a selection, then move with the arrows. Esc ends it. |
| Shift+← / → | Select by character |
| Ctrl+A / Ctrl+L | Select all / Select line (repeat to grow) |
| Ctrl+K | Cut line. Pressing it again adds more lines to the clipboard. |
| Ctrl+D | Duplicate line or selection |
| Ctrl+↑ / Ctrl+↓ | Move line(s) up / down |
| Ctrl+← / → | Previous / next word |
| Ctrl+Home / End | Start / end of the file |
| Tab / Shift+Tab | Indent / unindent (the selected lines) |
| Alt+/ | Toggle comment |
| Alt+Backspace / Alt+D | Delete the word to the left / right |
| Ctrl+F | Find. ↑/↓ = previous/next match, Alt+C = match case, Alt+R = regex. Enter keeps the match. Esc goes back. |
| F3 / Shift+F3 | Find next / previous |
| Ctrl+R | Replace. Then y / n / a (all) / q at each match. Regex mode supports `\1`…`\9`. |
| Ctrl+G | Go to line (`120`, `120:5`, `+10`, `-1`) |
| Ctrl+] | Jump to the matching bracket |
| F5 / Shift+F5 | Run the file / set the run command (`%f` file, `%d` folder, `%n` name) |
| Alt+X | Run a shell command. With a selection, the selection is piped through it (`sort`, `jq .`, `column -t` ...). Without one, the output is inserted. |
| Alt+L / Alt+W | Line numbers / soft wrap |
| Ctrl+1 / Ctrl+2 | Smaller / bigger text. In zeroterm 0.1.13+ only the text gets bigger; the menu, tabs and status rows keep the small font. Also View > Bigger/Smaller text. Saved as `textsize` in the config. In other terminals (SSH, xterm, Konsole, Windows Terminal, GNOME Terminal) Alt+2 switches the text rows to VT100 double size (ESC # 3/4: 2x, half the columns) and Ctrl+1 back (Alt+1 / Alt+2 work there too); saved as `bigtext`. Terminals without it (iTerm2, Alacritty, kitty, tmux) show each line twice: press Ctrl+1. Inside zeroterm, Alt+1 / Alt+2 belong to zeroterm and size the whole terminal. |
| Esc | Clear the selection and the search highlight |

Default run commands: `python3`, `bash`, `node`, `go run`, `lua`, `java`, gcc/g++ (or `make` when a Makefile is next to the file), `rustc`. HTML opens in zerobrowser.

## Settings

`~/.config/zeroeditor/config` (written when you change them from the palette):

```ini
tabwidth = 4
numbers = 1
autoindent = 1
wrap = auto      # auto (Markdown/text), on, off
session = 1      # keep tabs and unsaved edits for the next start
topbar = 1       # menu row + tabs row at the top (F10 works either way)
textsize = 1     # text this many font sizes bigger than the menus (zeroterm)
```

Indentation (tabs or spaces, and its width) is detected from each file. Cursor positions are kept in `~/.local/state/zeroeditor/positions`.

The session lives in `~/.local/state/zeroeditor/session/` (an `index` plus one snapshot file per unsaved tab and per undo history, written with fsync + atomic rename). `zedit file` adds the file to the restored tabs. Only one zedit owns the session at a time; a second one runs without it and asks before quitting with unsaved changes. Set `session = 0` in the config to turn it off.

## Building and testing

```bash
make              # ./zedit
make deb          # zeroeditor_<version>_arm64.deb
python3 tools/test.py   # end-to-end tests in a pseudo-terminal (needs python3-pyte)
```

`tools/ze-test.py` drives the editor in a pty and reads the screen with pyte. The tests type real key sequences and check the saved files.

Source: `src/main.c` (keys, commands), `src/buf.c` (lines, undo, files), `src/draw.c` (layout, wrapping, drawing), `src/syntax.c` (highlighting), `src/ui.c` (prompt, lists, file browser), `src/session.c` (session restore), `src/panel.c` (files panel), `src/md.c` (Markdown preview).

---

## Tiếng Việt

**zeroeditor** là trình soạn thảo văn bản nhỏ cho **CardputerZero**, chạy trong terminal, hợp nhất là chạy trong zeroterm. Qua SSH cũng dùng được.

- Viết bằng C, không dùng thư viện. Binary khoảng 135 KB, chạy tốn khoảng 1 MB RAM.
- Tô màu cú pháp cho 16 loại file. Tự xuống dòng (soft wrap), số dòng, tô cặp ngoặc.
- Undo/redo theo từng từ. Tìm kiếm tô sáng trực tiếp, thay thế có regex. Nhảy tới dòng.
- Mở nhiều file cùng lúc: dòng trên cùng là menu bar (`F10 File Edit Find Tabs View Run` — bấm F10 tức Fn+0 để mở), dòng dưới là danh sách tab, cuộn được khi nhiều tab (`<3` / `2>` = số tab bị khuất). **Alt+H / Alt+J** chuyển tab (2 phím), Alt+Shift+H/J dời tab, F10 rồi T ra đủ danh sách tab.
- Tab không hiển thị được nén lại thành một khối, tốn RAM xấp xỉ kích thước file.
- Ctrl+B: panel file bên trái, bật/tắt tuỳ ý, tạo file mới ngay trong thư mục (Ctrl+N trong panel).
- F4: xem Markdown đã render (heading, in đậm/nghiêng, list, task, quote, code có màu, bảng).
- Tự lưu toàn bộ phiên: tab, file chưa lưu, undo, con trỏ; tắt máy mở lại vẫn còn nguyên.
- Có trình duyệt file và bảng lệnh (Ctrl+P) kiêm trang trợ giúp.
- Clipboard dùng chung với zeroterm. Gõ tiếng Việt qua vnimed (Alt+Z trong zeroterm).
- F5 chạy file đang mở. Alt+X lọc vùng chọn qua lệnh shell.
- Lưu an toàn, hỏi dùng `sudo` khi file chỉ đọc, nhớ vị trí con trỏ của từng file.

**Cài:** `sudo apt install ./zeroeditor_0.5.1_arm64.deb`. Icon **ZeroEditor** hiện trên launcher sau khi chạy `systemctl --user restart APPLaunch`. Trong terminal gõ `zedit file.txt`. Gõ `zedit` không kèm file thì trình duyệt file mở ở thư mục hiện tại. Mở từ icon launcher (hoặc khi không xác định được thư mục) thì mở ở `~`.

**Phím chính:** Fn+F/X/Z/C là 4 phím mũi tên.

- **F10** (Fn+0): menu bar, **F1**: trợ giúp đủ lệnh, **Ctrl+B**: panel file, **F4**: xem Markdown
- **Ctrl+P**: xem mọi lệnh kèm phím tắt
- Ctrl+S: lưu, Ctrl+Q: thoát
- Ctrl+O: mở file, Ctrl+N: file mới
- Ctrl+Z / Ctrl+Y: undo / redo
- Ctrl+Space: bắt đầu chọn rồi di chuyển bằng mũi tên
- Ctrl+C / X / V: copy / cut / paste (không chọn gì thì áp dụng cho cả dòng)
- Ctrl+F: tìm, Ctrl+R: thay thế
- Ctrl+G: nhảy tới dòng
- Alt+/: comment
- F5: chạy file

Bảng đầy đủ xem phần **Keys** ở trên.
