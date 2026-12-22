// SPDX-License-Identifier: BSD-2-Clause-Patent
// YukinoXNU: start the SoftwareAES (NativeAES) IOAESAccelerator provider once
// com.apple.iokit.IOCryptoAcceleratorFamily has started.  This is the same
// mechanism as UniXNU/fuxi's SoftwareAES component: AppleImage4's expert
// finalize waits for IOAESAccelerator while holding its expert gate, so the
// provider must be registered before Image4 asks for it.
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSIterator.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/OSKextLib.h>
#include <kern/thread.h>
#include <string.h>

extern "C" int printf(const char *, ...);
extern "C" int yukino_bootlog_flush_throttled(void);
#define YA_LOG(...) do { printf(__VA_ARGS__); (void)yukino_bootlog_flush_throttled(); } while (0)
// The object is compiled from NativeAES.cpp; the static initializer is moved
// out of __DATA,__mod_init_func and called manually after preModLoad().
extern "C" void native_aes_static_init(void) __asm__("__GLOBAL__sub_I_NativeAES.cpp");
extern kmod_info_t g_kernel_kmod_info;

namespace {

volatile int yukino_software_aes_state = 0;

bool
yukino_software_aes_setup(void)
{
    void *handle;
    kern_return_t kr;
    OSObject *object;
    IOService *aes;
    IOService *parent;
    bool started;

    YA_LOG("YA aes setup enter\n");
    handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    YA_LOG("YA aes preModLoad handle=%p\n", handle);
    if (!handle) {
        yukino_software_aes_state = -1;
        YA_LOG("YA aes fail preModLoad\n");
        return false;
    }
    native_aes_static_init();
    YA_LOG("YA aes static init done\n");
    kr = OSMetaClass::postModLoad(handle);
    YA_LOG("YA aes postModLoad ret=%d\n", (int)kr);
    if (kr != 0) {
        yukino_software_aes_state = -2;
        YA_LOG("YA aes fail postModLoad\n");
        return false;
    }
    object = OSMetaClass::allocClassWithName("NativeAES");
    aes = OSDynamicCast(IOService, object);
    /*
     * loadSecurityExtensions() runs before PE_lockdown_iokit() starts IOKit
     * matching.  IOPlatformExpert::start() calls setPlatform() only then,
     * and that is where IOResources is attached under the service root.
     * Attaching NativeAES to IOResources this early would leave it outside
     * the rooted service tree, so registerService() would return at its
     * parent-chain check with state still 0 and AppleImage4 could never
     * match it.  InitIOKit() has already attached the service root, so use
     * that as the provider until the platform startup path exists.
     */
    parent = IOService::getServiceRoot();
    YA_LOG("YA aes root=%p resources=%p\n",
        (void *)parent, (void *)IOService::getResourceService());
    YA_LOG("YA aes alloc object=%p aes=%p parent=%p\n",
        (void *)object, (void *)aes, (void *)parent);
    if (!aes || !parent || !aes->init()) {
        if (object) object->release();
        yukino_software_aes_state = -3;
        YA_LOG("YA aes fail init\n");
        return false;
    }
    if (!aes->attach(parent)) {
        aes->release();
        yukino_software_aes_state = -4;
        YA_LOG("YA aes fail attach\n");
        return false;
    }
    started = aes->start(parent);
    YA_LOG("YA aes start=%d\n", started ? 1 : 0);
    if (started) {
        const OSMetaClass *meta = aes->getMetaClass();
        const OSMetaClass *superClass = meta ? meta->getSuperClass() : nullptr;
        OSDictionary *matching = IOService::serviceMatching("IOAESAccelerator");
        OSIterator *iterator = matching
            ? IOService::getMatchingServices(matching) : nullptr;
        unsigned matches = 0;

        if (iterator) {
            while (OSObject *entry = iterator->getNextObject()) {
                if (OSDynamicCast(IOService, entry)) matches++;
            }
            iterator->release();
        }
        YA_LOG("YA aes class=%s super=%s state=%x match=%u\n",
            meta ? meta->getClassName() : "null",
            superClass ? superClass->getClassName() : "null",
            (unsigned)aes->getState(), matches);

        /* NativeAES registers synchronously, so this check should return at
         * once.  A small timeout only bounds a diagnostic failure; it must
         * never delay boot or hold up AppleImage4's wait. */
        IOService *found = matching
            ? IOService::waitForMatchingService(matching, 1000000ULL)
            : nullptr;
        YA_LOG("YA aes wait=%p state=%x found=%s\n", (void *)found,
            (unsigned)aes->getState(),
            found && found->getMetaClass()
                ? found->getMetaClass()->getClassName() : "null");
        if (found) found->release();
        if (matching) matching->release();
    }
    aes->release();
    yukino_software_aes_state = started ? 1 : -5;
    return started;
}

void
yukino_software_aes_worker(void *, wait_result_t)
{
    YA_LOG("YA aes worker enter\n");
    (void)yukino_software_aes_setup();
    thread_terminate(current_thread());
}

void
yukino_software_aes_kick(void)
{
    thread_t thread = nullptr;
    kern_return_t kr;

    kr = kernel_thread_start(yukino_software_aes_worker, nullptr, &thread);
    YA_LOG("YA aes kernel_thread_start ret=%d\n", (int)kr);
    if (kr == KERN_SUCCESS) {
        thread_deallocate(thread);
    } else {
        yukino_software_aes_state = -6;
    }
}

}

/* Called by OSKext::start right after IOCryptoAcceleratorFamily's start
 * function returns.  It runs on the kext-loading thread, which already holds
 * sKextLock (recursively); NativeAES::start publishes with synchronous
 * matching, so the service is matched before the outer AppleImage4 load
 * reaches its own start/expert finalize. */
extern "C" int
yukino_software_aes_ensure(const char *identifier)
{
    if (!identifier ||
        strcmp(identifier, "com.apple.iokit.IOCryptoAcceleratorFamily") != 0) {
        return 0;
    }
    if (yukino_software_aes_state != 0) {
        return yukino_software_aes_state == 1 ? 1 : 0;
    }
    YA_LOG("YA aes ensure in\n");
    bool started = yukino_software_aes_setup();
    YA_LOG("YA aes ensure state=%d\n", (int)yukino_software_aes_state);
    return started ? 1 : 0;
}

extern "C" void
yukino_software_aes_start(const char *identifier)
{
    if (!identifier ||
        strcmp(identifier, "com.apple.iokit.IOCryptoAcceleratorFamily") != 0) {
        return;
    }
    if (yukino_software_aes_state != 0) {
        YA_LOG("YA aes already state=%d\n", yukino_software_aes_state);
        return;
    }
    /* Mark the kick before returning so the late IOMedia hook cannot start a
     * second setup worker while this first one is still waiting for sKextLock
     * or registering NativeAES. */
    yukino_software_aes_state = -7;
    YA_LOG("YA aes kick\n");
    yukino_software_aes_kick();
}

/*
 * Called at the start of KLDBootstrap::loadSecurityExtensions(), before
 * AppleImage4 and its dependency IOCryptoAcceleratorFamily are loaded.
 * Load the family here, which triggers the OSKext::start hook to kick the
 * SoftwareAES worker, then wait for the worker to publish NativeAES.  The
 * boot must not load AppleImage4 until IOAESAccelerator is already registered:
 * otherwise Image4's expert finalize closes its userspace gate without a
 * provider to hand off to and later launchd blocks in lck_mtx_gate_wait.
 */
extern "C" void
yukino_software_aes_prepare_early(void)
{
    OSReturn ret;

    if (yukino_software_aes_state == 1) {
        YA_LOG("YA aes early ready\n");
        return;
    }
    if (yukino_software_aes_state != 0) {
        YA_LOG("YA aes early skip state=%d\n", (int)yukino_software_aes_state);
        return;
    }

    YA_LOG("YA aes early load family\n");
    ret = OSKextLoadKextWithIdentifier(
        "com.apple.iokit.IOCryptoAcceleratorFamily");
    YA_LOG("YA aes early family ret=%d state=%d\n", (int)ret,
        (int)yukino_software_aes_state);
    if (yukino_software_aes_state == 0) {
        /* The family may have been loaded before the start hook existed. */
        yukino_software_aes_start("com.apple.iokit.IOCryptoAcceleratorFamily");
    }

    /* The worker cannot acquire the kext load lock until
     * OSKextLoadKextWithIdentifier returns.  Give it a bounded window to
     * publish NativeAES; a timeout is diagnostics, not a boot stop. */
    for (unsigned int i = 0;
        i < 200 && yukino_software_aes_state == -7; i++) {
        IOSleep(10);
    }
    YA_LOG("YA aes early wait state=%d\n", (int)yukino_software_aes_state);
}
