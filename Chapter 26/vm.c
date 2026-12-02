#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "compiler.h"
#include "memory.h"
#include "object.h"
#include "table.h"
#include "vm.h"

typedef struct {
    ObjFunction* function;
    ObjClosure* closure;
    uint8_t* ip;
    int slots;
} CallFrame;

typedef struct {
    Value* stack;
    int stackCount;
    int stackCapacity;
    CallFrame frames[FRAMES_MAX];
    int frameCount;
    Value result;
    Table strings;
    Table globals;
    Table immutableGlobals;
    ObjUpvalue* openUpvalues;
} VM;

static VM vm;

static void resetStack(void) {
    vm.stackCount = 0;
    vm.frameCount = 0;
    vm.openUpvalues = NULL;
}

static void runtimeError(const char* format, ...) {
    va_list args;
    va_start(args, format);
    vfprintf(stderr, format, args);
    va_end(args);
    fputs("\n", stderr);

    for (int index = vm.frameCount - 1; index >= 0; index--) {
        CallFrame* frame = &vm.frames[index];
        ObjFunction* function = frame->function;
        size_t instruction = (size_t)(frame->ip - function->chunk.code - 1);
        int line = getLine(&function->chunk, (int)instruction);
        fprintf(stderr, "[line %d] in ", line);
        if (function->name == NULL) fprintf(stderr, "script\n");
        else fprintf(stderr, "%s()\n", function->name->chars);
    }
    resetStack();
}

static bool push(Value value) {
    if (vm.stackCount == vm.stackCapacity) {
        if (vm.stackCapacity > INT_MAX / 2) {
            fprintf(stderr, "Runtime error: value stack is too large.\n");
            return false;
        }
        int oldCapacity = vm.stackCapacity;
        vm.stackCapacity = GROW_CAPACITY(oldCapacity);
        vm.stack = GROW_ARRAY(Value, vm.stack, oldCapacity, vm.stackCapacity);
    }
    vm.stack[vm.stackCount++] = value;
    return true;
}

static bool pop(Value* value) {
    if (vm.stackCount == 0) {
        fprintf(stderr, "Runtime error: value stack underflow.\n");
        return false;
    }
    *value = vm.stack[--vm.stackCount];
    return true;
}

static Value peek(int distance) {
    return vm.stack[vm.stackCount - 1 - distance];
}

static bool call(ObjFunction* function, ObjClosure* closure, int argCount) {
    if (argCount != function->arity) {
        runtimeError("Expected %d arguments but got %d.", function->arity, argCount);
        return false;
    }
    if (vm.frameCount == FRAMES_MAX) {
        runtimeError("Stack overflow.");
        return false;
    }
    int functionSlot = vm.stackCount - argCount - 1;
    CallFrame* frame = &vm.frames[vm.frameCount++];
    frame->function = function;
    frame->closure = closure;
    frame->ip = function->chunk.code;
    frame->slots = functionSlot;
    return true;
}

static bool callValue(Value callee, int argCount) {
    if (IS_FUNCTION(callee)) {
        return call(AS_FUNCTION(callee), NULL, argCount);
    }
    if (IS_CLOSURE(callee)) {
        ObjClosure* closure = AS_CLOSURE(callee);
        return call(closure->function, closure, argCount);
    }
    if (IS_NATIVE(callee)) {
        ObjNative* native = AS_NATIVE(callee);
        int functionSlot = vm.stackCount - argCount - 1;
        if (argCount != native->arity) {
            runtimeError("Expected %d arguments but got %d.", native->arity, argCount);
            return false;
        }
        NativeResult result = native->function(argCount, &vm.stack[functionSlot + 1]);
        if (result.isError) {
            runtimeError("Native function error: %s", AS_CSTRING(result.value));
            return false;
        }
        vm.stackCount = functionSlot;
        return push(result.value);
    }
    runtimeError("Can only call functions and native functions.");
    return false;
}

static NativeResult clockNative(int argCount, Value* args) {
    (void)argCount;
    (void)args;
    return nativeSuccess(NUMBER_VAL((double)clock() / CLOCKS_PER_SEC));
}

static NativeResult sqrtNative(int argCount, Value* args) {
    (void)argCount;
    if (!IS_NUMBER(args[0])) return nativeError("sqrt() expects a number.");
    if (AS_NUMBER(args[0]) < 0) return nativeError("sqrt() expects a non-negative number.");
    return nativeSuccess(NUMBER_VAL(sqrt(AS_NUMBER(args[0]))));
}

static NativeResult absNative(int argCount, Value* args) {
    (void)argCount;
    if (!IS_NUMBER(args[0])) return nativeError("abs() expects a number.");
    return nativeSuccess(NUMBER_VAL(fabs(AS_NUMBER(args[0]))));
}

static NativeResult lenNative(int argCount, Value* args) {
    (void)argCount;
    if (!IS_STRING(args[0])) return nativeError("len() expects a string.");
    return nativeSuccess(NUMBER_VAL(AS_STRING(args[0])->length));
}

static void defineNative(const char* name, int arity, NativeFn function) {
    ObjString* key = copyString(name, (int)strlen(name));
    ObjNative* native = newNative(arity, function);
    tableSet(&vm.globals, OBJ_VAL(key), OBJ_VAL(native));
}

static bool isFalsey(Value value) {
    return IS_NIL(value) || (IS_BOOL(value) && !AS_BOOL(value));
}

void initVM(void) {
    vm.stack = NULL;
    vm.stackCount = 0;
    vm.stackCapacity = 0;
    vm.frameCount = 0;
    initTable(&vm.strings);
    initTable(&vm.globals);
    initTable(&vm.immutableGlobals);
    defineNative("clock", 0, clockNative);
    defineNative("sqrt", 1, sqrtNative);
    defineNative("abs", 1, absNative);
    defineNative("len", 1, lenNative);
}

void freeVM(void) {
    freeTable(&vm.globals);
    freeTable(&vm.immutableGlobals);
    freeTable(&vm.strings);
    freeObjects();
    FREE_ARRAY(Value, vm.stack, vm.stackCapacity);
    vm.stack = NULL;
    vm.stackCount = 0;
    vm.stackCapacity = 0;
    vm.frameCount = 0;
}

Table* vmStringTable(void) {
    return &vm.strings;
}

Table* vmGlobalTable(void) {
    return &vm.globals;
}

Table* vmImmutableGlobalTable(void) {
    return &vm.immutableGlobals;
}

static ObjUpvalue* captureUpvalue(Value* local) {
    ObjUpvalue* previous = NULL;
    ObjUpvalue* upvalue = vm.openUpvalues;
    while (upvalue != NULL && upvalue->location > local) {
        previous = upvalue;
        upvalue = upvalue->next;
    }
    if (upvalue != NULL && upvalue->location == local) {
        return upvalue;
    }
    ObjUpvalue* created = newUpvalue(local);
    created->next = upvalue;
    if (previous == NULL) {
        vm.openUpvalues = created;
    } else {
        previous->next = created;
    }
    return created;
}

static void closeUpvalues(Value* last) {
    while (vm.openUpvalues != NULL && vm.openUpvalues->location >= last) {
        ObjUpvalue* upvalue = vm.openUpvalues;
        upvalue->closed = *upvalue->location;
        upvalue->location = &upvalue->closed;
        vm.openUpvalues = upvalue->next;
        upvalue->next = NULL;
    }
}

static InterpretResult run(void) {
    CallFrame* frame = &vm.frames[vm.frameCount - 1];
#ifdef CLOX_NO_REGISTER_IP
    uint8_t* ip = frame->ip;
#else
    register uint8_t* ip = frame->ip;
#endif
#define READ_BYTE() (*ip++)
#define READ_SHORT() \
    (ip += 2, (uint16_t)((uint16_t)ip[-2] | ((uint16_t)ip[-1] << 8)))
#define READ_JUMP() \
    (ip += 2, (uint16_t)(((uint16_t)ip[-2] << 8) | ip[-1]))
#define READ_CONSTANT() (frame->function->chunk.constants.values[READ_BYTE()])
#define READ_STRING() AS_STRING(READ_CONSTANT())
#define BINARY_OP(valueType, op) \
    do { \
        if (!IS_NUMBER(peek(0)) || !IS_NUMBER(peek(1))) { \
            runtimeError("Operands must be numbers."); \
            return INTERPRET_RUNTIME_ERROR; \
        } \
        Value b; \
        if (!pop(&b)) return INTERPRET_RUNTIME_ERROR; \
        Value a; \
        if (!pop(&a)) return INTERPRET_RUNTIME_ERROR; \
        if (!push(valueType(AS_NUMBER(a) op AS_NUMBER(b)))) return INTERPRET_RUNTIME_ERROR; \
    } while (false)

        while ((size_t)(ip - frame->function->chunk.code) <
            (size_t)frame->function->chunk.count) {
        uint8_t instruction = READ_BYTE();
        frame->ip = ip;
        switch (instruction) {
            case OP_CONSTANT: {
                if ((size_t)(ip - frame->function->chunk.code) >=
                    (size_t)frame->function->chunk.count) {
                    fprintf(stderr, "Runtime error: missing constant operand.\n");
                    return INTERPRET_RUNTIME_ERROR;
                }
                if (!push(READ_CONSTANT())) return INTERPRET_RUNTIME_ERROR;
                break;
            }
            case OP_CONSTANT_LONG: {
                if ((size_t)(ip - frame->function->chunk.code) + 3 >
                    (size_t)frame->function->chunk.count) {
                    fprintf(stderr, "Runtime error: missing long constant operand.\n");
                    return INTERPRET_RUNTIME_ERROR;
                }
                uint32_t constant = READ_BYTE();
                constant |= (uint32_t)READ_BYTE() << 8;
                constant |= (uint32_t)READ_BYTE() << 16;
                if (constant >= (uint32_t)frame->function->chunk.constants.count) {
                    fprintf(stderr, "Runtime error: constant index out of range.\n");
                    return INTERPRET_RUNTIME_ERROR;
                }
                if (!push(frame->function->chunk.constants.values[constant])) return INTERPRET_RUNTIME_ERROR;
                break;
            }
            case OP_NIL:
                if (!push(NIL_VAL)) return INTERPRET_RUNTIME_ERROR;
                break;
            case OP_TRUE:
                if (!push(BOOL_VAL(true))) return INTERPRET_RUNTIME_ERROR;
                break;
            case OP_FALSE:
                if (!push(BOOL_VAL(false))) return INTERPRET_RUNTIME_ERROR;
                break;
            case OP_EQUAL: {
                Value b;
                if (!pop(&b)) return INTERPRET_RUNTIME_ERROR;
                Value a;
                if (!pop(&a)) return INTERPRET_RUNTIME_ERROR;
                if (!push(BOOL_VAL(valuesEqual(a, b)))) return INTERPRET_RUNTIME_ERROR;
                break;
            }
            case OP_GREATER:
                BINARY_OP(BOOL_VAL, >);
                break;
            case OP_LESS:
                BINARY_OP(BOOL_VAL, <);
                break;
            case OP_ADD: {
                if (IS_STRING(peek(0)) && IS_STRING(peek(1))) {
                    Value b;
                    if (!pop(&b)) return INTERPRET_RUNTIME_ERROR;
                    Value a;
                    if (!pop(&a)) return INTERPRET_RUNTIME_ERROR;
                    ObjString* resultString = concatenateStrings(AS_STRING(a), AS_STRING(b));
                    if (resultString == NULL) {
                        runtimeError("String is too large.");
                        return INTERPRET_RUNTIME_ERROR;
                    }
                    if (!push(OBJ_VAL(resultString))) return INTERPRET_RUNTIME_ERROR;
                } else if (IS_NUMBER(peek(0)) && IS_NUMBER(peek(1))) {
                    BINARY_OP(NUMBER_VAL, +);
                } else {
                    runtimeError("Operands must be two numbers or two strings.");
                    return INTERPRET_RUNTIME_ERROR;
                }
                break;
            }
            case OP_SUBTRACT:
                BINARY_OP(NUMBER_VAL, -);
                break;
            case OP_MULTIPLY:
                BINARY_OP(NUMBER_VAL, *);
                break;
            case OP_DIVIDE:
                BINARY_OP(NUMBER_VAL, /);
                break;
            case OP_NOT: {
                Value value;
                if (!pop(&value)) return INTERPRET_RUNTIME_ERROR;
                if (!push(BOOL_VAL(isFalsey(value)))) return INTERPRET_RUNTIME_ERROR;
                break;
            }
            case OP_NEGATE:
                if (!IS_NUMBER(peek(0))) {
                    runtimeError("Operand must be a number.");
                    return INTERPRET_RUNTIME_ERROR;
                }
                Value operand;
                if (!pop(&operand)) return INTERPRET_RUNTIME_ERROR;
                if (!push(NUMBER_VAL(-AS_NUMBER(operand)))) return INTERPRET_RUNTIME_ERROR;
                break;
            case OP_PRINT: {
                Value value;
                if (!pop(&value)) return INTERPRET_RUNTIME_ERROR;
                printValue(value);
                printf("\n");
                break;
            }
            case OP_POP: {
                Value discarded;
                if (!pop(&discarded)) return INTERPRET_RUNTIME_ERROR;
                break;
            }
            case OP_GET_LOCAL: {
                uint16_t slot = READ_SHORT();
                if (frame->slots + (int)slot >= vm.stackCount ||
                    !push(vm.stack[frame->slots + slot])) {
                    runtimeError("Invalid local variable slot.");
                    return INTERPRET_RUNTIME_ERROR;
                }
                break;
            }
            case OP_SET_LOCAL: {
                uint16_t slot = READ_SHORT();
                if (frame->slots + (int)slot >= vm.stackCount) {
                    runtimeError("Invalid local variable slot.");
                    return INTERPRET_RUNTIME_ERROR;
                }
                vm.stack[frame->slots + slot] = peek(0);
                break;
            }
            case OP_DUP:
                if (!push(peek(0))) return INTERPRET_RUNTIME_ERROR;
                break;
            case OP_JUMP: {
                uint16_t offset = READ_JUMP();
                ip += offset;
                break;
            }
            case OP_JUMP_IF_FALSE: {
                uint16_t offset = READ_JUMP();
                if (isFalsey(peek(0))) ip += offset;
                break;
            }
            case OP_LOOP: {
                uint16_t offset = READ_JUMP();
                ip -= offset;
                break;
            }
            case OP_CALL: {
                int argCount = READ_BYTE();
                frame->ip = ip;
                if (!callValue(peek(argCount), argCount)) {
                    return INTERPRET_RUNTIME_ERROR;
                }
                frame = &vm.frames[vm.frameCount - 1];
                ip = frame->ip;
                break;
            }
            case OP_CLOSURE: {
                ObjFunction* function = AS_FUNCTION(READ_CONSTANT());
                ObjClosure* closure = newClosure(function);
                push(OBJ_VAL(closure));
                for (int index = 0; index < closure->upvalueCount; index++) {
                    uint8_t isLocal = READ_BYTE();
                    uint8_t slot = READ_BYTE();
                    if (isLocal) {
                        closure->upvalues[index] = captureUpvalue(&vm.stack[frame->slots + slot]);
                    } else {
                        if (frame->closure == NULL) {
                            runtimeError("Cannot capture a missing enclosing upvalue.");
                            return INTERPRET_RUNTIME_ERROR;
                        }
                        closure->upvalues[index] = frame->closure->upvalues[slot];
                    }
                }
                break;
            }
            case OP_GET_UPVALUE: {
                uint8_t slot = READ_BYTE();
                push(*frame->closure->upvalues[slot]->location);
                break;
            }
            case OP_SET_UPVALUE: {
                uint8_t slot = READ_BYTE();
                *frame->closure->upvalues[slot]->location = peek(0);
                break;
            }
            case OP_CLOSE_UPVALUE:
                closeUpvalues(&vm.stack[vm.stackCount - 1]);
                pop(&vm.result);
                break;
            case OP_DEFINE_GLOBAL: {
                ObjString* name = READ_STRING();
                tableSet(&vm.globals, OBJ_VAL(name), peek(0));
                Value discarded;
                if (!pop(&discarded)) return INTERPRET_RUNTIME_ERROR;
                break;
            }
            case OP_GET_GLOBAL: {
                ObjString* name = READ_STRING();
                Value value;
                if (!tableGet(&vm.globals, OBJ_VAL(name), &value)) {
                    runtimeError("Undefined variable '%s'.", name->chars);
                    return INTERPRET_RUNTIME_ERROR;
                }
                if (!push(value)) return INTERPRET_RUNTIME_ERROR;
                break;
            }
            case OP_SET_GLOBAL: {
                ObjString* name = READ_STRING();
                if (tableSet(&vm.globals, OBJ_VAL(name), peek(0))) {
                    tableDelete(&vm.globals, OBJ_VAL(name));
                    runtimeError("Undefined variable '%s'.", name->chars);
                    return INTERPRET_RUNTIME_ERROR;
                }
                break;
            }
            case OP_RETURN: {
                closeUpvalues(&vm.stack[frame->slots]);
                Value returned;
                int firstReturnValue = frame->slots +
                    (frame->function->name == NULL ? 1 : 0);
                if (vm.stackCount > firstReturnValue) {
                    if (!pop(&returned)) return INTERPRET_RUNTIME_ERROR;
                } else {
                    returned = NIL_VAL;
                }
                int returnSlot = frame->slots;
                vm.frameCount--;
                if (vm.frameCount == 0) {
                    vm.result = returned;
                    return INTERPRET_OK;
                }
                vm.stackCount = returnSlot;
                if (!push(returned)) return INTERPRET_RUNTIME_ERROR;
                frame = &vm.frames[vm.frameCount - 1];
                ip = frame->ip;
                break;
            }
            default:
                fprintf(stderr, "Runtime error: unknown opcode %u.\n", instruction);
                return INTERPRET_RUNTIME_ERROR;
        }
    }

    fprintf(stderr, "Runtime error: function ended without OP_RETURN.\n");
    return INTERPRET_RUNTIME_ERROR;

#undef READ_BYTE
#undef READ_SHORT
#undef READ_JUMP
#undef READ_CONSTANT
#undef READ_STRING
#undef BINARY_OP
}

InterpretResult interpretFunction(ObjFunction* function, Value* result) {
    resetStack();
    vm.stackCount = 0;
    if (!push(OBJ_VAL(function)) || !call(function, NULL, 0)) {
        return INTERPRET_RUNTIME_ERROR;
    }
    InterpretResult status = run();
    if (status == INTERPRET_OK && result != NULL) {
        *result = vm.result;
    }
    return status;
}

InterpretResult interpret(Chunk* chunk, Value* result) {
    ObjFunction* function = newFunction();
    freeChunk(&function->chunk);
    function->chunk = *chunk;
    initChunk(chunk);
    InterpretResult status = interpretFunction(function, result);
    *chunk = function->chunk;
    initChunk(&function->chunk);
    return status;
}

InterpretResult interpretSource(const char* source, Value* result) {
    ObjFunction* function = compile(source);
    if (function == NULL) {
        return INTERPRET_COMPILE_ERROR;
    }
    return interpretFunction(function, result);
}