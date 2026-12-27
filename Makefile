CC := tcc
CFLAGS := -std=c11 -Wall -Wextra -Werror -pedantic
CPPFLAGS := -Isrc
CBS_VERSION ?= $(shell sed -n '1p' VERSION 2>/dev/null || printf '%s' 'unknown')
CPPFLAGS += -DCBS_VERSION=\"$(CBS_VERSION)\"
CPPFLAGS += -DZSTD_DISABLE_DEPRECATE_WARNINGS

SOURCES := \
	src/ast.c \
	src/archive.c \
	src/cixpkg.c \
	src/api.c \
	src/sandbox.c \
	src/service.c \
	src/observe.c \
	src/signature.c \
	src/diag.c \
	src/dependency.c \
	src/exec.c \
	src/fetch.c \
	src/fs.c \
	src/identity.c \
	src/lexer.c \
	src/lock.c \
	src/main.c \
	src/manifest.c \
	src/kconfig.c \
	src/package.c \
	src/prune.c \
	src/plan.c \
	src/report.c \
	src/workspace.c \
	src/parser.c \
	src/runtime.c \
	src/source.c \
	src/validate.c
OBJECTS := $(SOURCES:.c=.o)
TARGET := cbs
LIBRARY := libcbs.a
LIB_OBJECTS := $(filter-out src/main.o,$(OBJECTS))
CIXPKG_TEST_OBJECTS := \
	src/ast.o src/archive.o src/cixpkg.o src/diag.o src/exec.o src/fs.o \
	src/observe.o src/source.o src/lexer.o src/parser.o src/runtime.o \
	src/validate.o
CIXPKG_TEST_LIBS := -larchive -lzstd
PREFIX ?= /usr/local
INSTALL ?= install

.PHONY: all clean test install version-check upstream-test qualification-test recipe-test

all: version-check $(TARGET) $(LIBRARY)

version-check:
	@tag=$$(git describe --tags --exact-match 2>/dev/null || true); \
	if [ -n "$$tag" ]; then \
		expected=$${tag#v}; \
		actual=$$(sed -n '1p' VERSION); \
		test "$$actual" = "$$expected" || { \
			echo "VERSION ($$actual) does not match tag ($$tag)" >&2; exit 1; \
		}; \
	fi

$(TARGET): version-check $(OBJECTS)
	$(CC) $(CFLAGS) $(OBJECTS) -larchive -lzstd -ldl -o $@

$(LIBRARY): $(LIB_OBJECTS)
	ar rcs $@ $(LIB_OBJECTS)

install: $(TARGET) $(LIBRARY)
	$(INSTALL) -d $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(PREFIX)/lib \
		$(DESTDIR)$(PREFIX)/include/cbs $(DESTDIR)$(PREFIX)/lib/pkgconfig
	$(INSTALL) -m 755 $(TARGET) $(DESTDIR)$(PREFIX)/bin/cbs
	$(INSTALL) -m 644 $(LIBRARY) $(DESTDIR)$(PREFIX)/lib/$(LIBRARY)
	$(INSTALL) -m 644 src/cbs_public.h $(DESTDIR)$(PREFIX)/include/cbs/cbs.h
	sed -e 's|@prefix@|$(PREFIX)|g' -e 's|@version@|$(CBS_VERSION)|g' \
		cbs.pc.in >$(DESTDIR)$(PREFIX)/lib/pkgconfig/cbs.pc

src/%.o: src/%.c src/cbs.h src/cbs_public.h VERSION
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

test: $(TARGET) upstream-test recipe-test
	./tests/parser-validation.sh ./$(TARGET)
	./tests/recipe-metadata-test.sh cbs.cbs
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/http-server.c -o tests/http-server
	HTTP_SERVER=./tests/http-server ./tests/cli-build-test.sh ./$(TARGET)
	rm -f tests/http-server
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/finalize-helper.c -o tests/finalize-helper
	./tests/cli-finalize-test.sh ./$(TARGET) ./tests/finalize-helper
	rm -f tests/finalize-helper
	./tests/cli-contract-test.sh ./$(TARGET)
	./tests/revise-test.sh ./$(TARGET)
	./tests/upstream-contract-test.sh ./$(TARGET)
	./tests/command-path-test.sh ./$(TARGET)
	./tests/tool-policy-test.sh ./$(TARGET)
	./tests/library-path-test.sh ./$(TARGET)
	./tests/stdout-test.sh ./$(TARGET)
	./tests/observability-test.sh ./$(TARGET)
	./tests/descriptor-hygiene-test.sh ./$(TARGET)
	./tests/finalizer-identity-test.sh ./$(TARGET)
	./tests/fingerprint-parity-test.sh ./$(TARGET)
	./tests/docs-contract-test.sh ./$(TARGET)
	./tests/docs-examples-test.sh ./$(TARGET)
	./tests/prune-test.sh ./$(TARGET)
	./tests/context-contract-test.sh ./$(TARGET)
	./tests/workspace-diagnostic-test.sh ./$(TARGET)
	./tests/multi-output-test.sh ./$(TARGET)
	./tests/output-items-test.sh ./$(TARGET)
	./tests/manifest-line-test.sh ./$(TARGET)
	./tests/package-items-test.sh ./$(TARGET)
	./tests/privileged-declaration-test.sh ./$(TARGET)
	./tests/jobs-option-test.sh ./$(TARGET)
	./tests/limit-option-test.sh ./$(TARGET)
	./tests/resume-test.sh ./$(TARGET)
	./tests/upstream-line-test.sh ./$(TARGET)
	./tests/lock-test.sh ./$(TARGET)
	./tests/verbatim-test.sh ./$(TARGET)
	./tests/doctor-test.sh ./$(TARGET)
	./tests/install-contract-test.sh
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/exec-test.c \
		src/ast.o src/archive.o src/diag.o src/exec.o src/fs.o src/observe.o src/source.o src/lexer.o src/parser.o src/validate.o \
		-larchive -o tests/exec-test
	./tests/exec-test tests/fixtures/execution/argv.cbs
	rm -f tests/exec-test
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/fs-test.c \
		$(CIXPKG_TEST_OBJECTS) $(CIXPKG_TEST_LIBS) -o tests/fs-test
	./tests/fs-test tests/fixtures/execution/filesystem.cbs
	rm -f tests/fs-test
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/edit-assert-test.c \
		$(CIXPKG_TEST_OBJECTS) $(CIXPKG_TEST_LIBS) -o tests/edit-assert-test
	./tests/edit-assert-test tests/fixtures/execution/edit-assert.cbs
	rm -f tests/edit-assert-test
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/runtime-test.c \
		$(CIXPKG_TEST_OBJECTS) $(CIXPKG_TEST_LIBS) -o tests/runtime-test
	./tests/runtime-test tests/fixtures/execution/failure.cbs
	rm -f tests/runtime-test
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/each-test.c \
		$(CIXPKG_TEST_OBJECTS) $(CIXPKG_TEST_LIBS) -o tests/each-test
	./tests/each-test tests/fixtures/execution/each.cbs
	rm -f tests/each-test
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/identity-test.c \
		src/ast.o src/archive.o src/diag.o src/exec.o src/fs.o src/observe.o src/source.o src/identity.o src/lexer.o src/parser.o \
		src/validate.o -larchive -o tests/identity-test
	./tests/identity-test tests/fixtures/execution/identity.cbs
	rm -f tests/identity-test
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/source-test.c \
		src/ast.o src/archive.o src/diag.o src/exec.o src/fs.o src/observe.o src/lexer.o src/parser.o src/source.o \
		src/validate.o -larchive -o tests/source-test
	./tests/source-test tests/fixtures/execution/sources.cbs
	rm -f tests/source-test
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/fetch-test.c \
		src/ast.o src/archive.o src/diag.o src/exec.o src/fs.o src/observe.o src/lexer.o src/parser.o src/source.o \
		src/validate.o -larchive -o tests/fetch-test
	./tests/fetch-test tests/fixtures/execution/sources.cbs
	rm -f tests/fetch-test
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/archive-test.c src/archive.o src/ast.o src/diag.o \
		-larchive -o tests/archive-test
	./tests/archive-test
	rm -f tests/archive-test
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/extract-test.c \
		src/ast.o src/archive.o src/cixpkg.o src/diag.o src/exec.o src/fs.o src/observe.o src/source.o src/lexer.o \
		src/manifest.o src/parser.o src/runtime.o src/validate.o -larchive -lzstd -o tests/extract-test
	./tests/extract-test tests/fixtures/execution/extract.cbs
	rm -f tests/extract-test
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/jobs-test.c \
		$(CIXPKG_TEST_OBJECTS) $(CIXPKG_TEST_LIBS) -o tests/jobs-test
	./tests/jobs-test
	rm -f tests/jobs-test
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/stage-test.c \
		$(CIXPKG_TEST_OBJECTS) $(CIXPKG_TEST_LIBS) -o tests/stage-test
	./tests/stage-test
	rm -f tests/stage-test
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/manifest-test.c src/manifest.o src/source.o src/archive.o \
		src/ast.o src/diag.o src/exec.o src/fs.o src/observe.o src/lexer.o src/parser.o src/validate.o -larchive -o tests/manifest-test
	./tests/manifest-test
	rm -f tests/manifest-test
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/package-test.c src/package.o src/lock.o src/prune.o src/cixpkg.o src/source.o src/manifest.o src/archive.o \
		src/ast.o src/diag.o src/exec.o src/fs.o src/observe.o src/lexer.o src/parser.o src/validate.o src/plan.o src/workspace.o src/identity.o src/runtime.o \
		-larchive -lzstd -o tests/package-test
	./tests/package-test
	rm -f tests/package-test
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/repro-test.c src/package.o src/lock.o src/prune.o src/cixpkg.o src/source.o src/manifest.o src/archive.o \
		src/ast.o src/diag.o src/exec.o src/fs.o src/observe.o src/lexer.o src/parser.o src/validate.o src/plan.o src/workspace.o src/identity.o src/runtime.o \
		-larchive -lzstd -o tests/repro-test
	./tests/repro-test
	rm -f tests/repro-test
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/dependency-test.c \
		src/ast.o src/archive.o src/dependency.o src/diag.o src/exec.o src/fs.o src/observe.o src/source.o src/lexer.o src/parser.o \
		src/validate.o -larchive -o tests/dependency-test
	./tests/dependency-test tests/fixtures/valid/complete.cbs
	rm -f tests/dependency-test
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/plan-test.c \
		$(filter-out src/main.o,$(OBJECTS)) -larchive -lzstd -ldl -o tests/plan-test
	./tests/plan-test
	rm -f tests/plan-test
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/observe-test.c src/observe.o -o tests/observe-test
	./tests/observe-test
	rm -f tests/observe-test
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/fuzz-test.c \
		$(filter-out src/main.o,$(OBJECTS)) -larchive -lzstd -ldl -o tests/fuzz-test
	./tests/fuzz-test
	rm -f tests/fuzz-test
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/seams-test.c src/api.o src/observe.o src/sandbox.o src/service.o src/signature.o -o tests/seams-test
	./tests/seams-test
	rm -f tests/seams-test
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/typed-package-test.c \
		$(filter-out src/main.o,$(OBJECTS)) -larchive -lzstd -ldl -o tests/typed-package-test
	./tests/typed-package-test
	rm -f tests/typed-package-test
	rm -f tests/cixpkg-limit-test
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/cixpkg-limit-test.c \
		$(filter-out src/main.o,$(OBJECTS)) -larchive -lzstd -ldl -o tests/cixpkg-limit-test
	./tests/cixpkg-limit-test
	rm -f tests/cixpkg-limit-test
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/policy-test.c src/package.o src/lock.o src/prune.o src/cixpkg.o src/source.o src/manifest.o \
		src/archive.o src/ast.o src/diag.o src/exec.o src/fs.o src/observe.o src/lexer.o src/parser.o src/validate.o \
		src/plan.o src/workspace.o src/identity.o src/runtime.o -larchive -lzstd -o tests/policy-test
	./tests/policy-test
	rm -f tests/policy-test
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/kconfig-test.c src/kconfig.o src/ast.o -o tests/kconfig-test
	./tests/kconfig-test
	rm -f tests/kconfig-test

upstream-test: $(TARGET)
	./tests/upstream-smoke-test.sh ./$(TARGET)

recipe-test: $(TARGET)
	for recipe in recipes/*.cbs; do \
		./$(TARGET) validate "$$recipe" >/dev/null || exit 1; \
	done
	printf '%s\n' 'recipe corpus tests: PASS (all repository recipes validate)'

qualification-test: test

clean:
	rm -f $(OBJECTS) $(TARGET) $(LIBRARY) tests/exec-test tests/fs-test \
		tests/edit-assert-test tests/http-server
	rm -f tests/runtime-test
	rm -f tests/each-test
	rm -f tests/identity-test
	rm -f tests/source-test
	rm -f tests/fetch-test
	rm -f tests/archive-test
	rm -f tests/extract-test
	rm -f tests/jobs-test
	rm -f tests/stage-test
	rm -f tests/manifest-test
	rm -f tests/package-test
	rm -f tests/repro-test
	rm -f tests/dependency-test
	rm -f tests/plan-test
	rm -f tests/observe-test
	rm -f tests/fuzz-test
	rm -f tests/seams-test
	rm -f tests/typed-package-test
	rm -f tests/cixpkg-limit-test
