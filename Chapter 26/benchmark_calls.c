#include <stdio.h>
#include <time.h>

#include "compiler.h"
#include "vm.h"

static int benchmark(const char* label, const char* source) {
    Value result;
    initVM();
    ObjFunction* function = compile(source);
    if (function == NULL) {
        freeVM();
        return 1;
    }
    clock_t start = clock();
    InterpretResult status = interpretFunction(function, &result);
    clock_t end = clock();
    if (status != INTERPRET_OK) {
        freeVM();
        return 1;
    }
#ifdef CLOX_WRAP_ALL_FUNCTIONS
    printf("all-wrapped, %s: %.6f seconds\n", label,
           (double)(end - start) / CLOCKS_PER_SEC);
#else
    printf("selective-wrapping, %s: %.6f seconds\n", label,
           (double)(end - start) / CLOCKS_PER_SEC);
#endif
    freeVM();
    return 0;
}

int main(void) {
    const char* plainCalls =
        "var sink = 0;"
        "fun identity(value) { return value; }"
        "var index = 0;"
        "while (index < 500000) { sink = identity(sink + 1); index = index + 1; }";
    const char* capturedCalls =
        "fun makeCounter() {"
        "var count = 0;"
        "fun increment() { count = count + 1; return count; }"
        "return increment;"
        "}"
        "var counter = makeCounter();"
        "var sink = 0;"
        "var index = 0;"
        "while (index < 500000) { sink = counter(); index = index + 1; }";
    return benchmark("500,000 plain calls", plainCalls) ||
            benchmark("500,000 captured calls", capturedCalls);
}