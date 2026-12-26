CC      ?= gcc
# O painel só procura plugins no prefixo dele (normalmente /usr).
PREFIX  ?= /usr
CFLAGS  ?= -O2 -Wall -Wextra
LDFLAGS ?= -Wl,-O1,--as-needed
VERSION ?= 1.3
CFLAGS  += -DMENU_VERSION=\"$(VERSION)\"
APP_PKGS := gtk+-3.0 gio-unix-2.0
PLG_PKGS := gtk+-3.0 libxfce4panel-2.0

HAVE_PANEL := $(shell pkg-config --exists libxfce4panel-2.0 && echo yes)

PLG_LIBDIR  := $(shell pkg-config --variable=libdir libxfce4panel-2.0 2>/dev/null)/xfce4/panel/plugins
PLG_DATADIR := $(shell pkg-config --variable=datarootdir libxfce4panel-2.0 2>/dev/null)/xfce4/panel/plugins

TARGETS := xfce4-modern-menu
ifeq ($(HAVE_PANEL),yes)
TARGETS += libmodernmenu.so
endif

all: $(TARGETS)
ifneq ($(HAVE_PANEL),yes)
	@echo "AVISO: libxfce4panel-2.0-dev não encontrado; o applet NÃO foi compilado."
endif

xfce4-modern-menu: xfce4-modern-menu.c
	$(CC) $(CFLAGS) $< -o $@ `pkg-config --cflags --libs $(APP_PKGS)` $(LDFLAGS)

libmodernmenu.so: modern-menu-plugin.c
	$(CC) $(CFLAGS) -shared -fPIC $< -o $@ `pkg-config --cflags --libs $(PLG_PKGS)` $(LDFLAGS)

install: all
	install -Dm755 -s xfce4-modern-menu $(DESTDIR)$(PREFIX)/bin/xfce4-modern-menu
	install -Dm644 xfce4-modern-menu.desktop $(DESTDIR)$(PREFIX)/share/applications/xfce4-modern-menu.desktop
ifeq ($(HAVE_PANEL),yes)
	install -Dm755 -s libmodernmenu.so $(DESTDIR)$(PLG_LIBDIR)/libmodernmenu.so
	install -Dm644 modernmenu.desktop $(DESTDIR)$(PLG_DATADIR)/modernmenu.desktop
endif
	@echo "Pronto. Clique direito no painel > Painel > Adicionar novos itens > Menu Moderno"

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/xfce4-modern-menu
	rm -f $(DESTDIR)$(PREFIX)/share/applications/xfce4-modern-menu.desktop
	rm -f $(DESTDIR)$(PLG_LIBDIR)/libmodernmenu.so
	rm -f $(DESTDIR)$(PLG_DATADIR)/modernmenu.desktop

clean:
	rm -f xfce4-modern-menu libmodernmenu.so

.PHONY: all install uninstall clean
