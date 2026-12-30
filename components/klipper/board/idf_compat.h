#ifndef __IDF_COMPAT_H
#define __IDF_COMPAT_H
// Recent ESP-IDF releases (seen in v5.5.7) redefine __noreturn to nothing in
// <sys/cdefs.h>. Klipper's sched.h uses that macro, so the compiler no longer
// knows that shutdown() never returns. Attributes of repeated declarations
// add up, so declare it here without the macro.

#include <stdint.h> // uint_fast8_t

void sched_shutdown(uint_fast8_t reason) __attribute__((noreturn));

#endif // idf_compat.h
