#ifndef CLOX_VM_H
#define CLOX_VM_H

#include "chunk.h"
#include "object.h"
#include "table.h"

#define FRAMES_MAX 64

typedef enum {
    INTERPRET_OK,
    INTERPRET_COMPILE_ERROR,
    INTERPRET_RUNTIME_ERROR
} InterpretResult;

void initVM(void);
void freeVM(void);
Table* vmStringTable(void);
Table* vmGlobalTable(void);
Table* vmImmutableGlobalTable(void);
InterpretResult interpret(Chunk* chunk, Value* result);
InterpretResult interpretFunction(ObjFunction* function, Value* result);
InterpretResult interpretSource(const char* source, Value* result);

#endif