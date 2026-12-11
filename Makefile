CC      = clang
CFLAGS  = -std=c11 -O2 -Wall -Wextra
LDFLAGS = -framework CoreFoundation -framework IOKit -framework ApplicationServices \
          -F/System/Library/PrivateFrameworks -framework MultitouchSupport

PREFIX  = $(HOME)/.local/bin
LABEL   = local.aeroswipe
PLIST   = $(HOME)/Library/LaunchAgents/$(LABEL).plist
DOMAIN  = gui/$(shell id -u)
CERT    = local-codesign

# Sign with a stable self-signed cert (see aerotransition's `make cert`) when
# present, so the Accessibility grant survives rebuilds. Falls back to ad-hoc.
SIGN_ID = $(shell security find-certificate -c $(CERT) >/dev/null 2>&1 && echo $(CERT) || echo -)

.PHONY: all install uninstall restart logs clean

all: aeroswipe

aeroswipe: aeroswipe.c
	$(CC) $(CFLAGS) -o $@ $< $(LDFLAGS)
	codesign --force --sign "$(SIGN_ID)" --identifier $(LABEL) $@

install: aeroswipe
	mkdir -p $(PREFIX)
	rm -f $(PREFIX)/aeroswipe
	cp aeroswipe $(PREFIX)/aeroswipe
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
