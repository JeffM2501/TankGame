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

namespace tg::online
{

#ifdef _WIN32
namespace
{

static_assert(sizeof(SRWLOCK) == sizeof(void*) && sizeof(CONDITION_VARIABLE) == sizeof(void*));

SRWLOCK* LockOf(mbedtls_platform_mutex_t* m)
{
    return reinterpret_cast<SRWLOCK*>(&m->lock);
}
CONDITION_VARIABLE* CondOf(mbedtls_platform_condition_variable_t* c)
{
    return reinterpret_cast<CONDITION_VARIABLE*>(&c->cond);
}

int MutexInit(mbedtls_platform_mutex_t* m)
{
    InitializeSRWLock(LockOf(m));
    return 0;
}
void MutexDestroy(mbedtls_platform_mutex_t*)
{
} // SRW locks hold no resources
int MutexLock(mbedtls_platform_mutex_t* m)
{
    AcquireSRWLockExclusive(LockOf(m));
    return 0;
}
int MutexUnlock(mbedtls_platform_mutex_t* m)
{
    ReleaseSRWLockExclusive(LockOf(m));
    return 0;
}
int CondInit(mbedtls_platform_condition_variable_t* c)
{
    InitializeConditionVariable(CondOf(c));
    return 0;
}
void CondDestroy(mbedtls_platform_condition_variable_t*)
{
}
int CondSignal(mbedtls_platform_condition_variable_t* c)
{
    WakeConditionVariable(CondOf(c));
    return 0;
}
int CondBroadcast(mbedtls_platform_condition_variable_t* c)
{
    WakeAllConditionVariable(CondOf(c));
    return 0;
}
int CondWait(mbedtls_platform_condition_variable_t* c, mbedtls_platform_mutex_t* m)
{
    return SleepConditionVariableSRW(CondOf(c), LockOf(m), INFINITE, 0) ? 0 : MBEDTLS_ERR_THREADING_USAGE_ERROR;
}

} // namespace
#endif

void InitTls()
{
    static std::once_flag once;
    std::call_once(once,
                   []
                   {
#ifdef _WIN32
                       mbedtls_threading_set_alt(MutexInit, MutexDestroy, MutexLock, MutexUnlock, CondInit, CondDestroy,
                                                 CondSignal, CondBroadcast, CondWait);
#endif
                   });
}

} // namespace tg::online
