/* TankGame addition (not part of Mbed TLS): the types behind
 * MBEDTLS_THREADING_ALT on Windows. They hold an SRWLOCK and a
 * CONDITION_VARIABLE (one pointer each); src/online/Tls.cpp implements the
 * functions and checks the sizes, so this header needs no <windows.h>. */
#ifndef TANKGAME_MBEDTLS_THREADING_ALT_H
#define TANKGAME_MBEDTLS_THREADING_ALT_H

typedef struct mbedtls_platform_mutex_t {
    void *lock;
} mbedtls_platform_mutex_t;

typedef struct mbedtls_platform_condition_variable_t {
    void *cond;
} mbedtls_platform_condition_variable_t;

#endif
