# amltest: the kernel's AML interpreter on the build host (see amltest.c)
#   make                 with gcc (build/amltest)
#   make PXX=.../pascal26   with pxx (build-pxx/amltest)
SRC := amltest.c ../../kernel/acpi/aml.c ../../kernel/acpi/aml_stack.S ../../kernel/acpi/acpi_ns.c ../../kernel/acpi/ec.c
HDR := ../../kernel/acpi/aml.h ../../kernel/acpi/aml_os.h ../../kernel/acpi/acpi_ns.h
CC ?= cc
CFLAGS ?= -std=c11 -O2 -g -Wall -Wextra

ifdef PXX
OUT := build-pxx
$(OUT)/obj/%.o: %.c $(HDR)
	@mkdir -p $(dir $@)
	$(PXX) --emit-obj $< $@ > /dev/null
$(OUT)/amltest: $(patsubst %.S,$(OUT)/obj/%.o,$(patsubst %.c,$(OUT)/obj/%.o,$(notdir $(SRC))))
	$(PXX) --link -o $@ $^ > /dev/null
$(OUT)/obj/aml.o: ../../kernel/acpi/aml.c $(HDR)
	@mkdir -p $(dir $@)
	$(PXX) --emit-obj $< $@ > /dev/null
$(OUT)/obj/aml_stack.o: ../../kernel/acpi/aml_stack.S
	@mkdir -p $(dir $@)
	$(PXX) --emit-obj $< $@ > /dev/null
$(OUT)/obj/ec.o: ../../kernel/acpi/ec.c $(HDR)
	@mkdir -p $(dir $@)
	$(PXX) --emit-obj $< $@ > /dev/null
$(OUT)/obj/acpi_ns.o: ../../kernel/acpi/acpi_ns.c $(HDR)
	@mkdir -p $(dir $@)
	$(PXX) --emit-obj $< $@ > /dev/null
else
OUT := build
$(OUT)/amltest: $(SRC) $(HDR)
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) -o $@ $(SRC)
endif

all: $(OUT)/amltest

clean:
	rm -r -f build build-pxx

.PHONY: all clean
