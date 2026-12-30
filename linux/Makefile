PKGS = gtk+-3.0 ayatana-appindicator3-0.1 libpulse libpulse-mainloop-glib x11
PREFIX ?= $(HOME)/.local
CXXFLAGS ?= -Os -flto
CXXFLAGS += -std=c++17 -Wall -Wextra -Wno-unused-parameter -fstack-protector-strong -D_FORTIFY_SOURCE=2 -fPIE \
            $(shell pkg-config --cflags $(PKGS))
LDFLAGS += -pie -Wl,-z,relro,-z,now -s $(EXTRA_LDFLAGS)
LDLIBS = $(shell pkg-config --libs $(PKGS))

apolo: apolo.cpp
	$(CXX) $(CXXFLAGS) $< -o $@ $(LDFLAGS) $(LDLIBS)

install: apolo
	install -Dm755 apolo $(DESTDIR)$(PREFIX)/bin/apolo
	install -Dm644 apolo.desktop $(DESTDIR)$(PREFIX)/share/applications/apolo.desktop
	sed -i 's|^Exec=apolo|Exec=$(PREFIX)/bin/apolo|' $(DESTDIR)$(PREFIX)/share/applications/apolo.desktop
	install -Dm644 ../assets/logo.svg $(DESTDIR)$(PREFIX)/share/icons/hicolor/scalable/apps/apolo.svg
	install -Dm644 ../assets/apolo-symbolic.svg $(DESTDIR)$(PREFIX)/share/icons/hicolor/symbolic/apps/apolo-symbolic.svg

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/apolo $(DESTDIR)$(PREFIX)/share/applications/apolo.desktop \
	  $(DESTDIR)$(PREFIX)/share/icons/hicolor/scalable/apps/apolo.svg \
	  $(DESTDIR)$(PREFIX)/share/icons/hicolor/symbolic/apps/apolo-symbolic.svg

clean:
	rm -f apolo

.PHONY: install uninstall clean
