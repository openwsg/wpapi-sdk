#pragma once
#include "api.h"
/* Experimental offline adapter. All C++ objects belong to a single runtime
   and must outlive the binding. Single-threaded. Not a LV1 plugin entry. */
typedef struct {
    uint32_t bytes,inputs,outputs,rateLimit;
    const SfApi *api;
    const char *symbol;
    const void *request;
    void *(*copyRequest)(void*,const void*);
    int (*assignBytes)(void*,const char*,uint64_t);
    const void *(*getBytes)(const void*);
    uint64_t (*getLength)(const void*);
    void *(*assignText)(void*,const char*);
} SfLabBinding;
