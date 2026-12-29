.DEFAULT_GOAL := help
UV ?= uv
RUN = $(UV) run --locked python -I
BUILD ?= latest
VOLUME ?= /Volumes/Music
CLANG_FORMAT ?= $(if $(LLVM_BIN),$(LLVM_BIN)/clang-format,$(or $(wildcard /opt/homebrew/opt/llvm/bin/clang-format),clang-format))
C_SOURCES := $(shell git ls-files 'patch/*.c' 'patch/*.h' 'soulseek/*.c' 'soulseek/*.h' 'tagfix/*.c')
SLSK_CFLAGS = -std=gnu11 -O2 -g -Wall -Wextra -Wshadow
SLSK_ENGINE = soulseek/slsk.c soulseek/inflate.c soulseek/tags.c soulseek/sort.c

.PHONY: soulseek soulseek-test tagfix-test help setup doctor test dev preview flash lastfm check accept publish clean format format-check lint
help:
	@echo 'make setup                  Sync the uv environment (Python 3.15)'
	@echo 'make doctor                 Check inputs, toolchain and native emulator'
	@echo 'make test [TEST=albums]      Feature tests; no package or goldens'
	@echo 'make dev                    Build, test and package a fresh dev version'
	@echo 'make preview [BUILD=latest] Preview that dev build'
	@echo 'make flash [BUILD=latest]   Copy the tested dev package to the card'
	@echo 'make lastfm [OFF=1]         Sign the card in to Last.fm (scrobbling), or out'
	@echo 'make soulseek                Build the Soulseek test client for this PC (work/soulseek/slsk)'
	@echo 'make tagfix-test             Test the Fix Artists program, with sanitizers'
	@echo 'make soulseek-test           Test it against a fake server, with sanitizers'
	@echo 'make check                  Full release + restore integration check'
	@echo 'make accept                 Integration-only golden acceptance'
	@echo 'make publish [PUBLISH=1]    Upload the golden package as a draft GitHub release named VERSION'
	@echo 'make clean                  Remove retained check scratch files/logs'
	@echo 'make format                 Format payload C and headers'
	@echo 'make format-check           Check payload formatting without edits'
	@echo 'make lint                   Ruff bug checks on the Python (test, dev and check run it first)'

setup:
	$(UV) sync --locked
doctor:
	$(RUN) tools/doctor.py
test: lint
	$(RUN) tools/check.py $(if $(TEST),--test "$(TEST)",--tests-only) $(if $(JOBS),--jobs "$(JOBS)")
dev: lint
	$(RUN) tools/check.py --dev $(if $(JOBS),--jobs "$(JOBS)")
preview:
	$(RUN) tools/preview.py --build "$(BUILD)"
flash:
	$(RUN) tools/flash_sd.py --build "$(BUILD)" --volume "$(VOLUME)" $(if $(DRY_RUN),--dry-run)
lastfm:
	$(RUN) tools/lastfm_login.py --volume "$(VOLUME)" $(if $(OFF),--off)
check: lint
	$(RUN) tools/check.py $(if $(JOBS),--jobs "$(JOBS)")
accept:
	$(RUN) tools/check.py --update $(if $(JOBS),--jobs "$(JOBS)")
publish:
	$(RUN) tools/publish.py $(if $(PUBLISH),--publish) $(if $(DRY_RUN),--dry-run)
clean:
	$(RUN) tools/check.py --clean
format:
	$(CLANG_FORMAT) -i $(C_SOURCES)
format-check:
	$(CLANG_FORMAT) --dry-run --Werror $(C_SOURCES)
lint:
	$(UV) run --locked ruff check
soulseek:
	mkdir -p work/soulseek
	$(CC) $(SLSK_CFLAGS) -o work/soulseek/slsk $(SLSK_ENGINE) soulseek/main.c
SLSK_ASAN = $(CC) $(SLSK_CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all
tagfix-test:
	mkdir -p work/tagfix
	$(SLSK_ASAN) -o work/tagfix/tagfix-asan tagfix/tagfix.c
	$(RUN) test/tagfix.py work/tagfix/tagfix-asan

soulseek-test:
	mkdir -p work/soulseek
	$(SLSK_ASAN) -o work/soulseek/slsk-asan $(SLSK_ENGINE) soulseek/main.c
	$(SLSK_ASAN) -o work/soulseek/device-asan $(SLSK_ENGINE) soulseek/device.c
	$(SLSK_ASAN) -o work/soulseek/inflate-asan soulseek/inflate.c test/soulseek_inflate.c
	$(SLSK_ASAN) -o work/soulseek/sort-asan $(SLSK_ENGINE) test/soulseek_sort.c
	$(RUN) test/soulseek.py work/soulseek/slsk-asan work/soulseek/device-asan work/soulseek/inflate-asan work/soulseek/sort-asan
