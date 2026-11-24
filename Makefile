# Build and test every module, and the installer that ties them together.
MODULES := $(patsubst modules/%/Makefile,%,$(wildcard modules/*/Makefile))

all:
	@for m in $(MODULES); do $(MAKE) -C modules/$$m --no-print-directory || exit 1; done

test:
	@for m in $(MODULES); do echo "== $$m"; $(MAKE) -C modules/$$m --no-print-directory test || exit 1; done
	@echo "== installer"
	@bash tests/installer-test.sh

clean:
	@for m in $(MODULES); do $(MAKE) -C modules/$$m --no-print-directory clean; done

.PHONY: all test clean
