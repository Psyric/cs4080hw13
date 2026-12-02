#include <limits.h>
#include <stdio.h>
#include <string.h>

#include "memory.h"
#include "object.h"
#include "table.h"
#include "vm.h"

static Obj* objects;

static Obj* allocateObject(size_t size, ObjType type) {
    Obj* object = (Obj*)reallocate(NULL, 0, size);
    object->type = type;
    object->next = objects;
    objects = object;
    return object;
}

static uint32_t hashString(const char* chars, int length) {
    uint32_t hash = 2166136261u;
    for (int index = 0; index < length; index++) {
        hash ^= (uint8_t)chars[index];
        hash *= 16777619u;
    }
    return hash;
}

static ObjString* allocateString(int length) {
    size_t size = sizeof(ObjString) + (size_t)length + 1;
    ObjString* string = (ObjString*)allocateObject(size, OBJ_STRING);
    string->length = length;
    string->ownsChars = true;
    string->chars = string->data;
    string->data[length] = '\0';
    return string;
}

static void discardUninternedString(ObjString* string) {
    if (objects == (Obj*)string) {
        objects = string->obj.next;
    }
    size_t size = sizeof(ObjString) + (size_t)string->length + 1;
    reallocate(string, size, 0);
}

ObjString* copyString(const char* chars, int length) {
    uint32_t hash = hashString(chars, length);
    ObjString* interned = tableFindString(vmStringTable(), chars, length, hash);
    if (interned != NULL) {
        return interned;
    }

    ObjString* string = allocateString(length);
    memcpy((char*)string->chars, chars, (size_t)length);
    string->hash = hash;
    tableSet(vmStringTable(), OBJ_VAL(string), NIL_VAL);
    return string;
}

ObjString* constantString(const char* chars, int length) {
    return copyString(chars, length);
}

ObjString* concatenateStrings(const ObjString* a, const ObjString* b) {
    if (a->length > INT_MAX - b->length) {
        return NULL;
    }

    int length = a->length + b->length;
    ObjString* string = allocateString(length);
    char* chars = (char*)string->chars;
    memcpy(chars, a->chars, (size_t)a->length);
    memcpy(chars + a->length, b->chars, (size_t)b->length);
    string->hash = hashString(chars, length);

    ObjString* interned = tableFindString(vmStringTable(), chars, length, string->hash);
    if (interned != NULL) {
        discardUninternedString(string);
        return interned;
    }
    tableSet(vmStringTable(), OBJ_VAL(string), NIL_VAL);
    return string;
}

void printObject(Value value) {
    switch (OBJ_TYPE(value)) {
        case OBJ_STRING: {
            ObjString* string = AS_STRING(value);
            fwrite(string->chars, sizeof(char), (size_t)string->length, stdout);
            break;
        }
        case OBJ_FUNCTION: {
            ObjFunction* function = AS_FUNCTION(value);
            if (function->name == NULL) {
                printf("<script>");
            } else {
                printf("<fn %s>", function->name->chars);
            }
            break;
        }
        case OBJ_NATIVE:
            printf("<native fn>");
            break;
        case OBJ_CLOSURE:
            printObject(OBJ_VAL(AS_CLOSURE(value)->function));
            break;
        case OBJ_UPVALUE:
            printf("upvalue");
            break;
    }
}

void freeObjects(void) {
    Obj* object = objects;
    while (object != NULL) {
        Obj* next = object->next;
        switch (object->type) {
            case OBJ_FUNCTION: {
                ObjFunction* function = (ObjFunction*)object;
                freeChunk(&function->chunk);
                reallocate(function, sizeof(ObjFunction), 0);
                break;
            }
            case OBJ_NATIVE:
                reallocate(object, sizeof(ObjNative), 0);
                break;
            case OBJ_STRING: {
                ObjString* string = (ObjString*)object;
                size_t size = sizeof(ObjString);
                if (string->ownsChars) {
                    size += (size_t)string->length + 1;
                }
                reallocate(object, size, 0);
                break;
            }
            case OBJ_CLOSURE: {
                ObjClosure* closure = (ObjClosure*)object;
                reallocate(closure->upvalues, sizeof(ObjUpvalue*) * closure->upvalueCount, 0);
                reallocate(closure, sizeof(ObjClosure), 0);
                break;
            }
            case OBJ_UPVALUE:
                reallocate(object, sizeof(ObjUpvalue), 0);
                break;
        }
        object = next;
    }
    objects = NULL;
}

ObjFunction* newFunction(void) {
    ObjFunction* function = (ObjFunction*)allocateObject(sizeof(ObjFunction), OBJ_FUNCTION);
    function->arity = 0;
    function->upvalueCount = 0;
    function->name = NULL;
    initChunk(&function->chunk);
    return function;
}

ObjNative* newNative(int arity, NativeFn function) {
    ObjNative* native = (ObjNative*)allocateObject(sizeof(ObjNative), OBJ_NATIVE);
    native->arity = arity;
    native->function = function;
    return native;
}

ObjClosure* newClosure(ObjFunction* function) {
    ObjClosure* closure = (ObjClosure*)allocateObject(sizeof(ObjClosure), OBJ_CLOSURE);
    closure->function = function;
    closure->upvalueCount = function->upvalueCount;
    closure->upvalues = ALLOCATE(ObjUpvalue*, closure->upvalueCount);
    for (int index = 0; index < closure->upvalueCount; index++) {
        closure->upvalues[index] = NULL;
    }
    return closure;
}

ObjUpvalue* newUpvalue(Value* slot) {
    ObjUpvalue* upvalue = (ObjUpvalue*)allocateObject(sizeof(ObjUpvalue), OBJ_UPVALUE);
    upvalue->location = slot;
    upvalue->closed = NIL_VAL;
    upvalue->next = NULL;
    return upvalue;
}

NativeResult nativeSuccess(Value value) {
    NativeResult result = {false, value};
    return result;
}

NativeResult nativeError(const char* message) {
    NativeResult result = {true, OBJ_VAL(copyString(message, (int)strlen(message)))};
    return result;
}