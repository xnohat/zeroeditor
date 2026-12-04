CC      ?= gcc
CFLAGS  ?= -Os -Wall -Wextra -Wno-unused-parameter -ffunction-sections -fdata-sections
LDFLAGS ?= -Wl,--gc-sections
VERSION  = 0.1.0
APPDIR   = /usr/share/APPLaunch
OBJ      = src/main.o src/buf.o src/syntax.o src/draw.o src/ui.o

zeroeditor: $(OBJ)
	$(CC) $(LDFLAGS) -o $@ $(OBJ)
	strip $@

src/%.o: src/%.c src/ze.h
	$(CC) $(CFLAGS) -c -o $@ $<

install: zeroeditor
	install -D -m 755 zeroeditor $(DESTDIR)/usr/bin/zeroeditor
	install -D -m 644 assets/zeroeditor.desktop $(DESTDIR)$(APPDIR)/applications/zeroeditor.desktop
	install -D -m 644 assets/zeroeditor.png $(DESTDIR)$(APPDIR)/share/images/zeroeditor.png
	ln -sf zeroeditor $(DESTDIR)/usr/bin/ze

uninstall:
	rm -f /usr/bin/zeroeditor /usr/bin/ze $(APPDIR)/applications/zeroeditor.desktop $(APPDIR)/share/images/zeroeditor.png

deb: zeroeditor
	rm -rf build/deb
	$(MAKE) install DESTDIR=build/deb
	install -d build/deb/DEBIAN
	printf 'Package: zeroeditor\nVersion: $(VERSION)\nArchitecture: arm64\nMaintainer: zeroeditor\nDepends: libc6\nRecommends: zeroterm\nSection: editors\nPriority: optional\nDescription: Small text editor for the M5 CardputerZero\n Terminal text editor sized for a 320x170 screen and a 46-key keyboard:\n syntax highlighting, soft wrap, undo/redo, find/replace, several files,\n zeroterm clipboard and Vietnamese input.\n' > build/deb/DEBIAN/control
	dpkg-deb -Zgzip --build --root-owner-group build/deb zeroeditor_$(VERSION)_arm64.deb

clean:
	rm -f zeroeditor src/*.o
	rm -rf build

.PHONY: install uninstall deb clean
