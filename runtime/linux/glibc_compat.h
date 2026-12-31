#ifndef WSG_GLIBC_COMPAT_H
#define WSG_GLIBC_COMPAT_H

/* Force-include in each Linux DSP translation unit, before libc headers.
 * Version undefined assembler references, not C identifiers: both std::exp
 * overloads and function pointers keep their normal declarations. */
#if defined(__linux__) && defined(__x86_64__)
#include <features.h>
#if defined(__GLIBC__)
#define WSG_PIN_LIBM(name) __asm__(".symver " #name "," #name "@GLIBC_2.2.5")
WSG_PIN_LIBM(exp);
WSG_PIN_LIBM(exp2);
WSG_PIN_LIBM(log);
WSG_PIN_LIBM(log2);
WSG_PIN_LIBM(pow);
WSG_PIN_LIBM(expf);
WSG_PIN_LIBM(exp2f);
WSG_PIN_LIBM(logf);
WSG_PIN_LIBM(log2f);
WSG_PIN_LIBM(powf);
#undef WSG_PIN_LIBM

/* _GNU_SOURCE (including g++) can redirect strto* to C23 entry points.
 * This target deliberately uses pre-C23 parsing (no 0b prefix). */
#define WSG_LEGACY_PARSE(name) __asm__(".symver __isoc23_" #name "," #name "@GLIBC_2.2.5")
WSG_LEGACY_PARSE(strtol);
WSG_LEGACY_PARSE(strtoul);
WSG_LEGACY_PARSE(strtoll);
WSG_LEGACY_PARSE(strtoull);
#undef WSG_LEGACY_PARSE
#endif
#endif
#endif
