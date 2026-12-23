#include "online/Tls.h"

#include <mutex>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <mbedtls/threading.h>
#endif

namespace tg::online {

#ifdef _WIN32
namespace {

static_assert(sizeof(SRWLOCK) == sizeof(void*) && sizeof(CONDITION_VARIABLE) == sizeof(void*));

SRWLOCK* lockOf(mbedtls_platform_mutex_t* m) { return reinterpret_cast<SRWLOCK*>(&m->lock); }
CONDITION_VARIABLE* condOf(mbedtls_platform_condition_variable_t* c)
{
    return reinterpret_cast<CONDITION_VARIABLE*>(&c->cond);
}

int mutexInit(mbedtls_platform_mutex_t* m)
{
    InitializeSRWLock(lockOf(m));
    return 0;
}
void mutexDestroy(mbedtls_platform_mutex_t*) {} // SRW locks hold no resources
int mutexLock(mbedtls_platform_mutex_t* m)
{
    AcquireSRWLockExclusive(lockOf(m));
    return 0;
}
int mutexUnlock(mbedtls_platform_mutex_t* m)
{
    ReleaseSRWLockExclusive(lockOf(m));
    return 0;
}
int condInit(mbedtls_platform_condition_variable_t* c)
{
    InitializeConditionVariable(condOf(c));
    return 0;
}
void condDestroy(mbedtls_platform_condition_variable_t*) {}
int condSignal(mbedtls_platform_condition_variable_t* c)
{
    WakeConditionVariable(condOf(c));
    return 0;
}
int condBroadcast(mbedtls_platform_condition_variable_t* c)
{
    WakeAllConditionVariable(condOf(c));
    return 0;
}
int condWait(mbedtls_platform_condition_variable_t* c, mbedtls_platform_mutex_t* m)
{
    return SleepConditionVariableSRW(condOf(c), lockOf(m), INFINITE, 0) ? 0 : MBEDTLS_ERR_THREADING_USAGE_ERROR;
}

} // namespace
#endif

void initTls()
{
    static std::once_flag once;
    std::call_once(once, [] {
#ifdef _WIN32
        mbedtls_threading_set_alt(mutexInit, mutexDestroy, mutexLock, mutexUnlock, condInit, condDestroy, condSignal,
                                  condBroadcast, condWait);
#endif
    });
}

} // namespace tg::online
