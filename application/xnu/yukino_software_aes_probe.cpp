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

    printf("YA aes setup enter\n");
    handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    printf("YA aes preModLoad handle=%p\n", handle);
    if (!handle) {
        yukino_software_aes_state = -1;
        printf("YA aes fail preModLoad\n");
        return false;
    }
    native_aes_static_init();
    printf("YA aes static init done\n");
    kr = OSMetaClass::postModLoad(handle);
    printf("YA aes postModLoad ret=%d\n", (int)kr);
    if (kr != 0) {
        yukino_software_aes_state = -2;
        printf("YA aes fail postModLoad\n");
        return false;
    }
    object = OSMetaClass::allocClassWithName("NativeAES");
    aes = OSDynamicCast(IOService, object);
    parent = IOService::getResourceService();
    printf("YA aes alloc object=%p aes=%p parent=%p\n",
        (void *)object, (void *)aes, (void *)parent);
    if (!aes || !parent || !aes->init()) {
        if (object) object->release();
        yukino_software_aes_state = -3;
        printf("YA aes fail init\n");
        return false;
    }
    if (!aes->attach(parent)) {
        aes->release();
        yukino_software_aes_state = -4;
        printf("YA aes fail attach\n");
        return false;
    }
    started = aes->start(parent);
    printf("YA aes start=%d\n", started ? 1 : 0);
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
        printf("YA aes class=%s super=%s state=%x match=%u\n",
            meta ? meta->getClassName() : "null",
            superClass ? superClass->getClassName() : "null",
            (unsigned)aes->getState(), matches);

        /* NativeAES registers synchronously, so this check should return at
         * once.  A small timeout only bounds a diagnostic failure; it must
         * never delay boot or hold up AppleImage4's wait. */
        IOService *found = matching
            ? IOService::waitForMatchingService(matching, 1000000ULL)
            : nullptr;
        printf("YA aes wait=%p state=%x found=%s\n", (void *)found,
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
    (void)yukino_software_aes_setup();
    thread_terminate(current_thread());
}

void
yukino_software_aes_kick(void)
{
    thread_t thread = nullptr;
    kern_return_t kr;

    kr = kernel_thread_start(yukino_software_aes_worker, nullptr, &thread);
    printf("YA aes kernel_thread_start ret=%d\n", (int)kr);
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
    printf("YA aes ensure in\n");
    bool started = yukino_software_aes_setup();
    printf("YA aes ensure state=%d\n", (int)yukino_software_aes_state);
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
        printf("YA aes already state=%d\n", yukino_software_aes_state);
        return;
    }
    printf("YA aes kick\n");
    yukino_software_aes_kick();
}
