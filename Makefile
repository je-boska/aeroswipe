CC      = clang
CFLAGS  = -std=c11 -O2 -Wall -Wextra
LDFLAGS = -framework CoreFoundation -framework IOKit \
          -F/System/Library/PrivateFrameworks -framework MultitouchSupport

PREFIX  = $(HOME)/.local/bin
LABEL   = local.aeroswipe
PLIST   = $(HOME)/Library/LaunchAgents/$(LABEL).plist
DOMAIN  = gui/$(shell id -u)

.PHONY: all install uninstall restart logs clean

all: aeroswipe

aeroswipe: aeroswipe.c
	$(CC) $(CFLAGS) -o $@ $< $(LDFLAGS)
	codesign --force --sign - $@

install: aeroswipe
	mkdir -p $(PREFIX)
	cp aeroswipe $(PREFIX)/aeroswipe
	codesign --force --sign - $(PREFIX)/aeroswipe
	sed -e "s|@BIN@|$(PREFIX)/aeroswipe|g" -e "s|@HOME@|$(HOME)|g" $(LABEL).plist.in > $(PLIST)
	-launchctl bootout $(DOMAIN)/$(LABEL) 2>/dev/null
	launchctl bootstrap $(DOMAIN) $(PLIST)

uninstall:
	-launchctl bootout $(DOMAIN)/$(LABEL)
	rm -f $(PLIST) $(PREFIX)/aeroswipe

restart:
	launchctl kickstart -k $(DOMAIN)/$(LABEL)

logs:
	tail -f $(HOME)/Library/Logs/aeroswipe.log

clean:
	rm -f aeroswipe
