#define RD_EXPORT(name) __attribute__((export_name(#name)))
#define RD_IMPORT(name) __attribute__((import_module("test"), import_name(#name)))

extern "C" {
RD_IMPORT(twice)
int twice(int value);
RD_IMPORT(fail)
void fail();

RD_EXPORT(add)
int add(int left, int right) { return left + right; }
RD_EXPORT(call_twice)
int call_twice(int value) { return twice(value) + 1; }
RD_EXPORT(call_fail)
int call_fail() {
    fail();
    return 0;
}
RD_EXPORT(spin)
int spin() {
    volatile int counter = 0;
    for (;;)
        counter = counter + 1;
}
RD_EXPORT(grow)
int grow(int pages) { return __builtin_wasm_memory_grow(0, pages); }
RD_EXPORT(difference_bits)
unsigned difference_bits(float value) { return __builtin_bit_cast(unsigned, value - value); }
RD_EXPORT(halt)
void halt() { __builtin_trap(); }
}
