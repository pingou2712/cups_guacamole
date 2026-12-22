CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra
LDLIBS += -lcups

.PHONY: all test clean
all: cups-guacamole

cups-guacamole: cups-guacamole.c cups-guacamole.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $< $(LDFLAGS) $(LDLIBS) -o $@

test: cups-guacamole
	@set -eu; \
	  test "$$(id -u)" != 0 || { echo "Run the tests as an unprivileged user."; exit 1; }; \
	  tmp=$$(mktemp -d /tmp/cups-guacamole-test.XXXXXXXX); \
	  trap 'rm -rf -- "$$tmp"' EXIT; \
	  cupstestppd -q CUPS-GUACAMOLE_opt.ppd; \
	  ./cups-guacamole | grep '^file cups-guacamole:/ '; \
	  $(CC) $(CPPFLAGS) $(CFLAGS) -UNDEBUG tests/test.c $(LDFLAGS) $(LDLIBS) -o "$$tmp/test"; \
	  ppd="$$PWD/CUPS-GUACAMOLE_opt.ppd"; \
	  cd "$$tmp"; \
	  ./test "$$ppd" 2>messages.log || { cat messages.log >&2; exit 1; }; \
	  pdftotext 'Facture été.pdf' result.txt; \
	  grep -qx 'New content' result.txt; \
	  if grep -q 'Old content' result.txt; then exit 1; fi; \
	  echo "PASS: PDF text checked"

clean:
	$(RM) cups-guacamole
