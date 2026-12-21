/*
 * Copyright (c) 1998-2015 Apple Inc. All rights reserved.
 *
 * @APPLE_LICENSE_HEADER_START@
 * 
 * This file contains Original Code and/or Modifications of Original Code
 * as defined in and that are subject to the Apple Public Source License
 * Version 2.0 (the 'License'). You may not use this file except in
 * compliance with the License. Please obtain a copy of the License at
 * http://www.opensource.apple.com/apsl/ and read it before using this
 * file.
 * 
 * The Original Code and all software distributed under the License are
 * distributed on an 'AS IS' basis, WITHOUT WARRANTY OF ANY KIND, EITHER
 * EXPRESS OR IMPLIED, AND APPLE HEREBY DISCLAIMS ALL SUCH WARRANTIES,
 * INCLUDING WITHOUT LIMITATION, ANY WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE, QUIET ENJOYMENT OR NON-INFRINGEMENT.
 * Please see the License for the specific language governing rights and
 * limitations under the License.
 * 
 * @APPLE_LICENSE_HEADER_END@
 */
/*
 * YukinoXNU: the body of this file is Apple's public
 * IOStorageFamily/IOBlockStorageDevice.cpp.  Only the metaclass name and
 * registration are changed: the original IOBlockStorageDevice is already in
 * the prelinked IOStorageFamily kext, and iOS panics on a duplicate class
 * name.  The class is also spelled YukinoBlockStorageDevice in C++ so the
 * kernel exports no symbol (vtable, typeinfo, metaclass) that could preempt
 * the kext's own; only the layout from Apple's header is shared.  The renamed
 * class is linked below the original at run time (see yukino_io_media_setup)
 * and the concrete YukinoBlockDevice below publishes the kernel's block
 * window through the stock IOBlockStorageDriver.
 */
#pragma clang diagnostic ignored "-Wunused-parameter"
#pragma clang diagnostic ignored "-Wunused-variable"
#pragma clang diagnostic ignored "-Wunused-but-set-variable"
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#pragma clang diagnostic ignored "-Wcast-function-type"
#pragma clang diagnostic ignored "-Wcast-function-type-strict"
#pragma clang diagnostic ignored "-Wmissing-field-initializers"
#include <IOKit/IOLib.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#define IOBlockStorageDevice YukinoBlockStorageDevice
#include <IOKit/storage/IOBlockStorageDevice.h>
#include <IOKit/storage/IOMedia.h>
#include <IOKit/storage/IOStorage.h>
#include <IOKit/storage/IOStorageDeviceCharacteristics.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSIterator.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSymbol.h>
#include <sys/errno.h>
#include <sys/param.h>
#include <string.h>
#include <sys/types.h>

/*
 * SoftwareAES (NativeAES) is a late kernel archive.  Keep this a weak import
 * so a build without the 24A446 archive still links; when the archive is
 * force-loaded, the strong definition resolves the reference.
 */
extern "C" void yukino_software_aes_start(const char *)
    __attribute__((weak_import));

#define	super	IOService
OSDefineMetaClassWithInit(IOBlockStorageDevice, IOService, )
IOBlockStorageDevice::MetaClass::MetaClass()
    : OSMetaClass("YukinoBlockStorageDevice", IOBlockStorageDevice::superClass,
                  sizeof(IOBlockStorageDevice))
{
}
OSDefineAbstractStructors(IOBlockStorageDevice, IOService)
OSDefineOperatorMethods(IOBlockStorageDevice)

bool
IOBlockStorageDevice::init(OSDictionary * properties)
{
    bool result;

    result = super::init(properties);
    if (result) {
        result = setProperty(kIOBlockStorageDeviceTypeKey,
                             kIOBlockStorageDeviceTypeGeneric);
    }
    
    return(result);
}

/* Route a user-client getter request.  We should make a full-
 * fledged user-client for IOBlockStorageDevice at some point.
 */
OSObject *
IOBlockStorageDevice::getProperty(const OSSymbol * key) const
{
    OSObject *obj = NULL;

    if (key->isEqualTo(kIOBlockStorageDeviceWriteCacheStateKey)) {
        bool enabled;
        IOReturn result;

        result = ((IOBlockStorageDevice *)this)->getWriteCacheState(&enabled);
        if (result == kIOReturnSuccess) {
            obj = (enabled) ? kOSBooleanTrue : kOSBooleanFalse;
        }
/*  } else if (key->isEqualTo(...)) {
 *      obj = ...;
 */
    } else {
        obj = super::getProperty(key);
    }

    return(obj);
}

/* Route a user-client setter request.  We should make a full-
 * fledged user-client for IOBlockStorageDevice at some point.
 */
IOReturn
IOBlockStorageDevice::setProperties(OSObject * properties)
{
    OSDictionary *dict;
    OSObject *obj;
    IOReturn result;

    result = super::setProperties(properties);
    if (result != kIOReturnUnsupported) {
        return(result);
    }

    result = IOUserClient::clientHasPrivilege(current_task(),kIOClientPrivilegeAdministrator);
    if (result != kIOReturnSuccess) {
        return(result);
    }

    dict = OSDynamicCast(OSDictionary,properties);
    if (!dict) {
        return(kIOReturnBadArgument);
    }

    obj = dict->getObject(kIOBlockStorageDeviceWriteCacheStateKey);
    if (obj) {
        if (OSDynamicCast(OSBoolean,obj)) {
            result = setWriteCacheState((obj == kOSBooleanTrue));
        } else {
            result = kIOReturnBadArgument;
        }
        return(result);
    }

/*  obj = dict->getObject(...);
 *  if (obj) {
 *      result = ...;
 *      return(result);
 *  }
 */

    return(kIOReturnUnsupported);
}

IOReturn
IOBlockStorageDevice::getWriteCacheState(bool *enabled)
{
    return(kIOReturnUnsupported);
}

IOReturn
IOBlockStorageDevice::setWriteCacheState(bool enabled)
{
    return(kIOReturnUnsupported);
}

#if TARGET_OS_OSX
IOReturn
IOBlockStorageDevice::doLockUnlockMedia(bool doLock)
{
    return(kIOReturnUnsupported);
}

IOReturn
IOBlockStorageDevice::reportLockability(bool *isLockable)
{
    return(kIOReturnUnsupported);
}

IOReturn
IOBlockStorageDevice::reportPollRequirements(bool *pollRequired,
                                             bool *pollIsExpensive)
{
    return(kIOReturnUnsupported);
}
#endif /* TARGET_OS_OSX */

IOReturn
IOBlockStorageDevice::requestIdle(void)
{
    return(kIOReturnUnsupported);
}

#if TARGET_OS_OSX
IOReturn
IOBlockStorageDevice::doDiscard(UInt64 block, UInt64 nblks)
{
    return(kIOReturnUnsupported);
}
#endif /* TARGET_OS_OSX */

IOReturn
IOBlockStorageDevice::doUnmap(IOBlockStorageDeviceExtent * extents,
                              UInt32                       extentsCount,
                              IOStorageUnmapOptions        options)
{
#if TARGET_OS_OSX
    if (options) {
        return(kIOReturnUnsupported);
    } else {
        UInt32 i;

        for (i = 0; i < extentsCount; i++) {
            IOReturn result;

            result = doDiscard(extents[i].blockStart, extents[i].blockCount);
            if (result != kIOReturnSuccess) {
                return(result);
            }
        }
    }

    return(kIOReturnSuccess);
#else /* !TARGET_OS_OSX */
    return(kIOReturnUnsupported);
#endif /* !TARGET_OS_OSX */
}

IOReturn
IOBlockStorageDevice::doSetPriority(IOBlockStorageDeviceExtent * extents,
                                    UInt32                       extentsCount,
                                    IOStoragePriority            priority)
{
    return(kIOReturnUnsupported);
}

IOReturn
IOBlockStorageDevice::doSynchronizeCache(void)
{
    return(kIOReturnUnsupported);
}

IOReturn
IOBlockStorageDevice::doSynchronize(UInt64                      block,
                                    UInt64                      nblks,
                                    IOStorageSynchronizeOptions options)
{
    /* default the barrier synchronize to full flush */
    return(doSynchronizeCache());
}

IOReturn
IOBlockStorageDevice:: doGetProvisionStatus(UInt64                                block,
                                            UInt64                                nblks,
                                            UInt32 *                              extentsCount,
                                            IOBlockStorageProvisionDeviceExtent * extents,
                                            IOStorageGetProvisionStatusOptions    options)
{
    return(kIOReturnUnsupported);
}

OSMetaClassDefineReservedUsed(IOBlockStorageDevice,  0);
OSMetaClassDefineReservedUsed(IOBlockStorageDevice,  1);
OSMetaClassDefineReservedUsed(IOBlockStorageDevice,  2);
OSMetaClassDefineReservedUsed(IOBlockStorageDevice,  3);
OSMetaClassDefineReservedUnused(IOBlockStorageDevice,  4);
OSMetaClassDefineReservedUnused(IOBlockStorageDevice,  5);
OSMetaClassDefineReservedUnused(IOBlockStorageDevice,  6);
OSMetaClassDefineReservedUnused(IOBlockStorageDevice,  7);
OSMetaClassDefineReservedUnused(IOBlockStorageDevice,  8);
OSMetaClassDefineReservedUnused(IOBlockStorageDevice,  9);
OSMetaClassDefineReservedUnused(IOBlockStorageDevice, 10);
OSMetaClassDefineReservedUnused(IOBlockStorageDevice, 11);
OSMetaClassDefineReservedUnused(IOBlockStorageDevice, 12);
OSMetaClassDefineReservedUnused(IOBlockStorageDevice, 13);
OSMetaClassDefineReservedUnused(IOBlockStorageDevice, 14);
OSMetaClassDefineReservedUnused(IOBlockStorageDevice, 15);
OSMetaClassDefineReservedUnused(IOBlockStorageDevice, 16);
OSMetaClassDefineReservedUnused(IOBlockStorageDevice, 17);
OSMetaClassDefineReservedUnused(IOBlockStorageDevice, 18);
OSMetaClassDefineReservedUnused(IOBlockStorageDevice, 19);
OSMetaClassDefineReservedUnused(IOBlockStorageDevice, 20);
OSMetaClassDefineReservedUnused(IOBlockStorageDevice, 21);
OSMetaClassDefineReservedUnused(IOBlockStorageDevice, 22);
OSMetaClassDefineReservedUnused(IOBlockStorageDevice, 23);
OSMetaClassDefineReservedUnused(IOBlockStorageDevice, 24);
OSMetaClassDefineReservedUnused(IOBlockStorageDevice, 25);
OSMetaClassDefineReservedUnused(IOBlockStorageDevice, 26);
OSMetaClassDefineReservedUnused(IOBlockStorageDevice, 27);
OSMetaClassDefineReservedUnused(IOBlockStorageDevice, 28);
OSMetaClassDefineReservedUnused(IOBlockStorageDevice, 29);
OSMetaClassDefineReservedUnused(IOBlockStorageDevice, 30);
OSMetaClassDefineReservedUnused(IOBlockStorageDevice, 31);

#undef super

/*
 * YukinoXNU: the concrete device is deliberately small.  It exports the
 * already-probed SHNGROOT root window as a whole block device; the stock
 * IOBlockStorageDriver then creates the IOMedia that APFS looks up by BSD
 * major/minor.  There is no caching or queueing here: kernel_storage already
 * owns the UFS link and serialises every transfer.
 */
#define YUKINO_IO_MEDIA_BOUNCE_BYTES (64U * 1024U)

extern "C" {
int yukino_storage_media_geometry(unsigned long long *blocks, unsigned *block_size,
                                  int *writable);
int yukino_storage_media_read(unsigned long long offset, unsigned bytes, void *buffer);
int yukino_storage_media_write(unsigned long long offset, unsigned bytes,
                               const void *buffer);
int yukino_storage_media_flush(void);
int yukino_bootlog_printf(const char *fmt, ...);
int yukino_bootlog_flush(void);
/* v162: the v150 loader wrapper (libkern/OSKextLib.cpp) publishes a kext's
 * IOKit personalities and starts matching; the plain C wrapper excludes both. */
int yukino_OSKextLoadKextWithIdentifierStartMatching(const char *bundle_id);
}

#define YMEDIA_LOG(...) yukino_bootlog_printf("YukinoXNU: IOMedia: " __VA_ARGS__)
/* v170: never flush the persistent boot log from inside a storage request.
 * The v98/v102 bring-up already showed that a successful block write followed
 * by another block write from the same probe sequence can strand the second
 * one (the line is on disk, the next flush never returns).  Keep these traces
 * in the ring; the periodic bootlog worker and the explicit safe-point flushes
 * in rootdev commit them. */
#define YMEDIA_TRACE(...) YMEDIA_LOG(__VA_ARGS__)

class YukinoBlockDevice : public IOBlockStorageDevice {
    OSDeclareDefaultStructors(YukinoBlockDevice)

private:
    UInt64 _blocks = 0;
    UInt32 _blockSize = 0;
    bool _writable = false;
    IOLock *_ioLock = nullptr;
    uint8_t *_bounce = nullptr;

public:
    bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
    void stop(IOService *provider) APPLE_KEXT_OVERRIDE;
    void free() APPLE_KEXT_OVERRIDE;

    IOReturn doEjectMedia() APPLE_KEXT_OVERRIDE { return kIOReturnUnsupported; }
    IOReturn doFormatMedia(UInt64 byteCapacity) APPLE_KEXT_OVERRIDE
    {
        (void)byteCapacity;
        return kIOReturnUnsupported;
    }
    UInt32 doGetFormatCapacities(UInt64 *capacities, UInt32 capacitiesMaxCount) const APPLE_KEXT_OVERRIDE
    {
        (void)capacities;
        (void)capacitiesMaxCount;
        return 0;
    }
    char *getVendorString() APPLE_KEXT_OVERRIDE
    {
        return const_cast<char *>("Yukino");
    }
    char *getProductString() APPLE_KEXT_OVERRIDE
    {
        return const_cast<char *>("YukinoXNU root window");
    }
    char *getRevisionString() APPLE_KEXT_OVERRIDE
    {
        return const_cast<char *>("1");
    }
    char *getAdditionalDeviceInfoString() APPLE_KEXT_OVERRIDE
    {
        return const_cast<char *>("SHNGROOT root window through IOStorageFamily");
    }
    IOReturn reportBlockSize(UInt64 *blockSize) APPLE_KEXT_OVERRIDE
    {
        if (!blockSize) return kIOReturnBadArgument;
        *blockSize = _blockSize;
        return kIOReturnSuccess;
    }
    IOReturn reportEjectability(bool *isEjectable) APPLE_KEXT_OVERRIDE
    {
        if (!isEjectable) return kIOReturnBadArgument;
        *isEjectable = false;
        return kIOReturnSuccess;
    }
    IOReturn reportMaxValidBlock(UInt64 *maxBlock) APPLE_KEXT_OVERRIDE
    {
        if (!maxBlock || !_blocks) return kIOReturnBadArgument;
        *maxBlock = _blocks - 1;
        return kIOReturnSuccess;
    }
    IOReturn reportMediaState(bool *mediaPresent, bool *changedState) APPLE_KEXT_OVERRIDE
    {
        if (!mediaPresent) return kIOReturnBadArgument;
        *mediaPresent = _blocks != 0;
        if (changedState) *changedState = false;
        return kIOReturnSuccess;
    }
    IOReturn reportRemovability(bool *isRemovable) APPLE_KEXT_OVERRIDE
    {
        if (!isRemovable) return kIOReturnBadArgument;
        *isRemovable = false;
        return kIOReturnSuccess;
    }
    IOReturn reportWriteProtection(bool *isWriteProtected) APPLE_KEXT_OVERRIDE
    {
        if (!isWriteProtected) return kIOReturnBadArgument;
        *isWriteProtected = !_writable;
        return kIOReturnSuccess;
    }
    IOReturn getWriteCacheState(bool *enabled) APPLE_KEXT_OVERRIDE
    {
        if (!enabled) return kIOReturnBadArgument;
        *enabled = false;
        return kIOReturnSuccess;
    }
    IOReturn setWriteCacheState(bool enabled) APPLE_KEXT_OVERRIDE
    {
        (void)enabled;
        return kIOReturnUnsupported;
    }
    IOReturn doSynchronizeCache() APPLE_KEXT_OVERRIDE;
    IOReturn doAsyncReadWrite(IOMemoryDescriptor *buffer, UInt64 block, UInt64 nblks,
                              IOStorageAttributes *attributes,
                              IOStorageCompletion *completion) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(YukinoBlockDevice, IOBlockStorageDevice)

bool
YukinoBlockDevice::start(IOService *provider)
{
    if (!IOBlockStorageDevice::start(provider)) {
        return false;
    }

    unsigned long long blocks = 0;
    unsigned blockSize = 0;
    int writable = 0;
    if (yukino_storage_media_geometry(&blocks, &blockSize, &writable) != 0 ||
        blocks == 0 || blockSize == 0) {
        YMEDIA_LOG("start: block geometry unavailable\n");
        return false;
    }

    _blocks = blocks;
    _blockSize = blockSize;
    _writable = writable != 0;
    _ioLock = IOLockAlloc();
    _bounce = static_cast<uint8_t *>(IOMalloc(YUKINO_IO_MEDIA_BOUNCE_BYTES));
    if (!_ioLock || !_bounce) {
        YMEDIA_LOG("start: no memory for I/O staging\n");
        return false;
    }

    OSDictionary *protocol = OSDictionary::withCapacity(2);
    OSString *bus = OSString::withCString("Apple Fabric");
    OSString *location = OSString::withCString("Internal");
    if (protocol && bus && location &&
        protocol->setObject("Physical Interconnect", bus) &&
        protocol->setObject("Physical Interconnect Location", location)) {
        setProperty("Protocol Characteristics", protocol);
    }
    if (location) location->release();
    if (bus) bus->release();
    if (protocol) protocol->release();

    OSDictionary *characteristics = OSDictionary::withCapacity(1);
    OSString *medium = OSString::withCString("Solid State");
    if (characteristics && medium &&
        characteristics->setObject("Medium Type", medium)) {
        setProperty("Device Characteristics", characteristics);
    }
    if (medium) medium->release();
    if (characteristics) characteristics->release();

    registerService();
    YMEDIA_LOG("device started: blocks=%llu block_size=%u writable=%d\n",
               blocks, blockSize, writable);
    return true;
}

void
YukinoBlockDevice::stop(IOService *provider)
{
    IOBlockStorageDevice::stop(provider);
}

void
YukinoBlockDevice::free()
{
    if (_bounce) {
        IOFree(_bounce, YUKINO_IO_MEDIA_BOUNCE_BYTES);
        _bounce = nullptr;
    }
    if (_ioLock) {
        IOLockFree(_ioLock);
        _ioLock = nullptr;
    }
    IOBlockStorageDevice::free();
}

IOReturn
YukinoBlockDevice::doSynchronizeCache()
{
    if (!_ioLock) {
        YMEDIA_TRACE("bdev flush: no lock\n");
        return kIOReturnNotReady;
    }
    YMEDIA_TRACE("bdev flush: enter\n");
    IOLockLock(_ioLock);
    int error = yukino_storage_media_flush();
    IOLockUnlock(_ioLock);
    YMEDIA_TRACE("bdev flush: done error=%d\n", error);
    if (error == 0) return kIOReturnSuccess;
    return error == EOPNOTSUPP ? kIOReturnUnsupported : kIOReturnIOError;
}

IOReturn
YukinoBlockDevice::doAsyncReadWrite(IOMemoryDescriptor *buffer, UInt64 block,
                                    UInt64 nblks, IOStorageAttributes *attributes,
                                    IOStorageCompletion *completion)
{
    (void)attributes;
    if (!buffer || !completion || !completion->action || nblks == 0 ||
        block >= _blocks || nblks > _blocks - block) {
        YMEDIA_TRACE("bdev rw: invalid args block=%llu nblks=%llu blocks=%llu buffer=%p completion=%p\n",
                     (unsigned long long)block, (unsigned long long)nblks,
                     (unsigned long long)_blocks, buffer, completion);
        return kIOReturnBadArgument;
    }

    UInt64 bytes = nblks * (UInt64)_blockSize;
    if (bytes == 0 || bytes > buffer->getLength()) {
        YMEDIA_TRACE("bdev rw: invalid bytes=%llu length=%llu\n",
                     (unsigned long long)bytes,
                     (unsigned long long)buffer->getLength());
        return kIOReturnBadArgument;
    }

    IODirection direction = buffer->getDirection();
    bool reading = direction == kIODirectionIn;
    bool writing = direction == kIODirectionOut;
    if (!reading && !writing) {
        YMEDIA_TRACE("bdev rw: invalid direction=%d\n", (int)direction);
        return kIOReturnBadArgument;
    }
    if (writing && !_writable) {
        YMEDIA_TRACE("bdev rw: write on read-only device\n");
        return kIOReturnNotWritable;
    }
    if (!_ioLock || !_bounce) {
        YMEDIA_TRACE("bdev rw: not ready lock=%p bounce=%p\n", _ioLock, _bounce);
        return kIOReturnNotReady;
    }

    YMEDIA_TRACE("bdev rw: enter block=%llu nblks=%llu bytes=%llu dir=%d\n",
                 (unsigned long long)block, (unsigned long long)nblks,
                 (unsigned long long)bytes, (int)direction);

    UInt64 offset = block * (UInt64)_blockSize;
    UInt64 done = 0;
    int error = 0;
    IOLockLock(_ioLock);
    while (done < bytes) {
        UInt64 remaining = bytes - done;
        UInt32 chunk = remaining > YUKINO_IO_MEDIA_BOUNCE_BYTES
                     ? YUKINO_IO_MEDIA_BOUNCE_BYTES : (UInt32)remaining;
        if (reading) {
            error = yukino_storage_media_read(offset + done, chunk, _bounce);
            if (error != 0) break;
            if (buffer->writeBytes((IOByteCount)done, _bounce, chunk) != chunk) {
                error = EIO;
                break;
            }
        } else {
            if (buffer->readBytes((IOByteCount)done, _bounce, chunk) != chunk) {
                error = EIO;
                break;
            }
            error = yukino_storage_media_write(offset + done, chunk, _bounce);
            if (error != 0) break;
        }
        done += chunk;
    }
    IOLockUnlock(_ioLock);
    YMEDIA_TRACE("bdev rw: media done done=%llu error=%d\n",
                 (unsigned long long)done, error);

    IOReturn result = kIOReturnSuccess;
    if (error != 0) {
        result = (error == EROFS) ? kIOReturnNotWritable : kIOReturnIOError;
    }
    /* Do not dereference completion fields here: this trace must be able to
     * report an invalid completion pointer instead of faulting on it. */
    YMEDIA_TRACE("bdev rw: completion enter completion=%p result=0x%x done=%llu\n",
                 completion, (unsigned)result, (unsigned long long)done);
    completion->action(completion->target, completion->parameter, result, done);
    YMEDIA_TRACE("bdev rw: completion returned\n");
    return kIOReturnSuccess;
}

/* ------------------------------------------------------------------------- */

static YukinoBlockDevice *g_yukino_media_device;
static bool g_yukino_media_setup_done;
static bool g_yukino_media_setup_ok;
static bool g_yukino_media_whole_ready;
static bool g_yukino_media_volume_ready;
static bool g_yukino_media_whole_timeout_logged;
static bool g_yukino_media_volume_timeout_logged;
static dev_t g_yukino_media_whole_dev;
static dev_t g_yukino_media_volume_dev;
static char g_yukino_media_whole_name[32];
static char g_yukino_media_volume_name[32];

static unsigned
yukino_io_media_depth_to_device(IOService *service, IOService *device)
{
    unsigned depth = 0;
    for (IOService *provider = service ? service->getProvider() : nullptr;
         provider && depth < 16; provider = provider->getProvider()) {
        depth++;
        if (provider == device) return depth;
    }
    return 0;
}

static bool
yukino_io_media_identity(IOService *media, dev_t *device, char *name, size_t nameSize)
{
    OSNumber *major = OSDynamicCast(OSNumber, media->getProperty("BSD Major"));
    OSNumber *minor = OSDynamicCast(OSNumber, media->getProperty("BSD Minor"));
    OSString *bsdName = OSDynamicCast(OSString, media->getProperty("BSD Name"));
    if (!major || !minor || !bsdName || major->unsigned32BitValue() == 0) {
        return false;
    }
    const char *cstring = bsdName->getCStringNoCopy();
    if (!cstring || !cstring[0] || strlen(cstring) >= nameSize) {
        return false;
    }
    *device = makedev(major->unsigned32BitValue(), minor->unsigned32BitValue());
    strlcpy(name, cstring, nameSize);
    return true;
}

static bool
yukino_io_media_is_whole(IOService *media)
{
    OSBoolean *whole = OSDynamicCast(OSBoolean, media->getProperty("Whole"));
    return whole != nullptr && whole->isTrue();
}

/* v176: the v175 boot reached a whole IOMedia but still reported
 * identity_skip=1 and no IOStorageFamily stub was hit, so the BSD identity
 * (BSD Major/Minor/Name) was never published by IOMediaBSDClient.  This dump
 * separates the two candidate causes: the client never matched (class missing,
 * IOBSD resource absent, no IOMediaBSDClient service) or it matched but did not
 * publish the properties.  Output is bounded so the ring log stays small. */
static unsigned g_yukino_media_identity_dumps;

static const char *
yukino_io_media_class_name(IOService *service)
{
    const OSMetaClass *meta = service ? service->getMetaClass() : nullptr;
    const char *name = meta ? meta->getClassName() : nullptr;
    return name ? name : "?";
}

static const char *
yukino_io_media_string_property(IOService *service, const char *key)
{
    OSString *value = OSDynamicCast(OSString, service->getProperty(key));
    const char *cstring = value ? value->getCStringNoCopy() : nullptr;
    return (cstring && cstring[0]) ? cstring : "-";
}

static void
yukino_io_media_dump_identity(IOService *media, unsigned waited)
{
    if (!media || g_yukino_media_identity_dumps >= 4) {
        return;
    }
    g_yukino_media_identity_dumps++;

    OSObject *majorObject = media->getProperty("BSD Major");
    OSObject *minorObject = media->getProperty("BSD Minor");
    OSObject *nameObject = media->getProperty("BSD Name");
    OSNumber *major = OSDynamicCast(OSNumber, majorObject);
    OSNumber *minor = OSDynamicCast(OSNumber, minorObject);
    IOService *provider = media->getProvider();
    unsigned depth = yukino_io_media_depth_to_device(media, (IOService *)g_yukino_media_device);

    YMEDIA_LOG("find_whole: t=%u identity media=%p class=%s depth=%u provider=%s content=%s"
               " content_hint=%s\n",
               waited, media, yukino_io_media_class_name(media), depth,
               yukino_io_media_class_name(provider),
               yukino_io_media_string_property(media, "Content"),
               yukino_io_media_string_property(media, "Content Hint"));
    YMEDIA_LOG("find_whole: t=%u identity bsd major=%p(%u) minor=%p(%u) name=%p(%s)\n",
               waited, majorObject, major ? major->unsigned32BitValue() : 0,
               minorObject, minor ? minor->unsigned32BitValue() : 0,
               nameObject, yukino_io_media_string_property(media, "BSD Name"));

    unsigned clients = 0;
    unsigned attached = 0;
    OSDictionary *matching = IOService::serviceMatching("IOMediaBSDClient");
    OSIterator *iterator = matching ? IOService::getMatchingServices(matching) : nullptr;
    if (matching) matching->release();
    if (iterator) {
        while (OSObject *object = iterator->getNextObject()) {
            IOService *client = OSDynamicCast(IOService, object);
            if (!client) {
                continue;
            }
            clients++;
            if (client->getProvider() == media) {
                attached++;
            }
        }
        iterator->release();
    }
    const OSSymbol *clientSymbol = OSSymbol::withCString("IOMediaBSDClient");
    const OSMetaClass *clientClass = clientSymbol
        ? OSMetaClass::getMetaClassWithName(clientSymbol) : nullptr;
    if (clientSymbol) clientSymbol->release();
    IOService *resources = IOService::getResourceService();
    OSObject *iobsd = resources ? resources->getProperty("IOBSD") : nullptr;
    YMEDIA_LOG("find_whole: t=%u identity IOMediaBSDClient class=%p services=%u attached=%u"
               " resources=%p IOBSD=%p\n",
               waited, clientClass, clients, attached, resources, iobsd);

    /* v177: IOMediaBSDClient::start() calls createNodes() and ignores its result,
     * then registers the service anyway - which is why v176 saw services=1
     * attached=1 with no BSD identity.  createNodes() gives up when the anchor
     * table insert (anchor->registerInterest) or the minor table insert
     * (devfs_make_node) fails, so read the kext's own globals: the
     * IOMediaBSDClientGlobals object sits 0x80 bytes above the IOMediaBSDClient
     * OSMetaClass in the same __DATA image ({anchors, minors, majorID, ...}),
     * and each table starts with {slots, slotCount}.  Only the two slot counts
     * are dereferenced, behind a kernel-pointer check; everything else is the
     * raw global value. */
    if (clientClass) {
        const unsigned char *globals = (const unsigned char *)clientClass + 0x80;
        const void *anchors = *(const void *const *)(const void *)globals;
        const void *minors = *(const void *const *)(const void *)(globals + 8);
        unsigned majorID = *(const unsigned *)(const void *)(globals + 0x10);
        unsigned anchorSlots = 0xffffffffU;
        unsigned minorSlots = 0xffffffffU;
        if ((unsigned long)anchors >= 0xffffff0000000000UL) {
            anchorSlots = *(const unsigned *)((const unsigned char *)anchors + 8);
        }
        if ((unsigned long)minors >= 0xffffff0000000000UL) {
            minorSlots = *(const unsigned *)((const unsigned char *)minors + 8);
        }
        YMEDIA_LOG("find_whole: t=%u identity bsdclient globals anchors=%p minors=%p"
                   " major=%#x anchor_slots=%u minor_slots=%u\n",
                   waited, anchors, minors, majorID, anchorSlots, minorSlots);

        /* v178: the slot counts alone cannot say which insert failed.  insert()
         * grows the anchor table before it calls anchor->registerInterest(),
         * and createNodes() zeroes the new slot again (anchors->remove) when a
         * later step fails, so "count=2" covers both.  Read the anchor table's
         * slot 0 (AnchorSlot {flags, anchor, key, notifier}, 0x20 bytes; the
         * isAssigned bit is flags & 1, anchor at +8, key at +0x10) and the
         * minor table's bucket pointer: MinorTable::insert() returns
         * kInvalidMinorID without growing when buckets == 0. */
        const void *anchorTable = nullptr;
        const void *minorBuckets = nullptr;
        unsigned anchor0Flags = 0;
        const void *anchor0 = nullptr;
        const void *key0 = nullptr;
        if ((unsigned long)anchors >= 0xffffff0000000000UL) {
            anchorTable = *(const void *const *)(const void *)anchors;
            if ((unsigned long)anchorTable >= 0xffffff0000000000UL) {
                anchor0Flags = *(const unsigned *)(const void *)anchorTable;
                anchor0 = *(const void *const *)((const unsigned char *)anchorTable + 8);
                key0 = *(const void *const *)((const unsigned char *)anchorTable + 0x10);
            }
        }
        if ((unsigned long)minors >= 0xffffff0000000000UL) {
            minorBuckets = *(const void *const *)(const void *)minors;
        }
        YMEDIA_LOG("find_whole: t=%u identity tables anchor_table=%p anchor0_flags=%#x"
                   " anchor0=%p key0=%p provider=%p minor_buckets=%p\n",
                   waited, anchorTable, anchor0Flags, anchor0, key0, provider,
                   minorBuckets);
    }
}

static bool
yukino_io_media_find_whole(unsigned timeoutMs)
{
    YMEDIA_TRACE("find_whole: enter timeout=%u\n", timeoutMs);
    for (unsigned waited = 0; waited < timeoutMs; waited += 10) {
        if ((waited % 100U) == 0) {
            YMEDIA_TRACE("find_whole: t=%u scan begin\n", waited);
        }
        OSDictionary *matching = IOService::serviceMatching("IOMedia");
        OSIterator *iterator = matching ? IOService::getMatchingServices(matching) : nullptr;
        if (matching) matching->release();
        bool found = false;
        unsigned total = 0;
        unsigned whole = 0;
        unsigned depthSkip = 0;
        unsigned identitySkip = 0;
        if (iterator) {
            while (OSObject *object = iterator->getNextObject()) {
                IOService *media = OSDynamicCast(IOService, object);
                if (!media) {
                    continue;
                }
                total++;
                if (!yukino_io_media_is_whole(media)) {
                    continue;
                }
                whole++;
                if (yukino_io_media_depth_to_device(media, (IOService *)g_yukino_media_device) > 2) {
                    depthSkip++;
                    continue;
                }
                dev_t device = 0;
                char name[sizeof(g_yukino_media_whole_name)];
                if (!yukino_io_media_identity(media, &device, name, sizeof(name))) {
                    identitySkip++;
                    if (identitySkip == 1 && (waited % 100U) == 0) {
                        yukino_io_media_dump_identity(media, waited);
                    }
                    continue;
                }
                g_yukino_media_whole_dev = device;
                strlcpy(g_yukino_media_whole_name, name, sizeof(g_yukino_media_whole_name));
                g_yukino_media_whole_ready = true;
                found = true;
                break;
            }
            iterator->release();
        }
        if ((waited % 100U) == 0) {
            YMEDIA_TRACE("find_whole: t=%u scan end found=%d total=%u whole=%u depth_skip=%u identity_skip=%u\n",
                         waited, found ? 1 : 0, total, whole, depthSkip, identitySkip);
        }
        if (found) {
            YMEDIA_TRACE("whole media ready: %s dev=0x%x\n",
                         g_yukino_media_whole_name, (unsigned)g_yukino_media_whole_dev);
            return true;
        }
        IOSleep(10);
    }
    YMEDIA_TRACE("find_whole: exit timeout=%u\n", timeoutMs);
    return false;
}

static bool
yukino_io_media_volume_is_system(IOService *media)
{
    OSNumber *role = OSDynamicCast(OSNumber, media->getProperty("RoleValue"));
    return role != nullptr && (role->unsigned32BitValue() & 1U) != 0;
}

static bool
yukino_io_media_find_volume(unsigned timeoutMs)
{
    YMEDIA_TRACE("find_volume: enter timeout=%u\n", timeoutMs);
    for (unsigned waited = 0; waited < timeoutMs; waited += 10) {
        if ((waited % 100U) == 0) {
            YMEDIA_TRACE("find_volume: t=%u scan begin\n", waited);
        }
        OSDictionary *matching = IOService::serviceMatching("IOMedia");
        OSIterator *iterator = matching ? IOService::getMatchingServices(matching) : nullptr;
        if (matching) matching->release();
        dev_t chosenDevice = 0;
        char chosenName[sizeof(g_yukino_media_volume_name)];
        bool chosen = false;
        bool chosenSystem = false;
        unsigned visible = 0;
        if (iterator) {
            while (OSObject *object = iterator->getNextObject()) {
                IOService *media = OSDynamicCast(IOService, object);
                if (!media || media->metaCast("AppleAPFSMedia") == nullptr ||
                    yukino_io_media_depth_to_device(media, (IOService *)g_yukino_media_device) == 0) {
                    continue;
                }
                dev_t device = 0;
                char name[sizeof(g_yukino_media_volume_name)];
                if (!yukino_io_media_identity(media, &device, name, sizeof(name))) {
                    continue;
                }
                visible++;
                bool system = yukino_io_media_volume_is_system(media);
                if (!chosen || (system && !chosenSystem)) {
                    chosenDevice = device;
                    strlcpy(chosenName, name, sizeof(chosenName));
                    chosen = true;
                    chosenSystem = system;
                }
                if (system) {
                    /* A System volume is what the root mount expects; no later
                     * candidate can improve on it. */
                    break;
                }
            }
            iterator->release();
        }
        if ((waited % 100U) == 0) {
            YMEDIA_TRACE("find_volume: t=%u scan end chosen=%d visible=%u\n",
                         waited, chosen ? 1 : 0, visible);
        }
        if (chosen) {
            g_yukino_media_volume_dev = chosenDevice;
            strlcpy(g_yukino_media_volume_name, chosenName,
                    sizeof(g_yukino_media_volume_name));
            g_yukino_media_volume_ready = true;
            YMEDIA_TRACE("apfs volume ready: %s dev=0x%x system=%d visible=%u\n",
                         g_yukino_media_volume_name, (unsigned)chosenDevice,
                         chosenSystem ? 1 : 0, visible);
            return true;
        }
        IOSleep(10);
    }
    YMEDIA_TRACE("find_volume: exit timeout=%u\n", timeoutMs);
    return false;
}

static void
yukino_io_media_count_services(const char *className, unsigned *count)
{
    OSDictionary *matching = IOService::serviceMatching(className);
    OSIterator *iterator = matching ? IOService::getMatchingServices(matching) : nullptr;
    if (matching) matching->release();
    unsigned found = 0;
    if (iterator) {
        while (OSObject *object = iterator->getNextObject()) {
            if (OSDynamicCast(IOService, object)) found++;
        }
        iterator->release();
    }
    *count = found;
}

static bool
yukino_io_media_setup(void)
{
    /*
     * AppleImage4's start waits for an IOAESAccelerator while holding the
     * userspace-cork gate.  Register our SoftwareAES provider before the
     * root-device setup starts any more IOKit matching, so the Image4 start
     * can finish and release the gate before launchd queries the blob.
     */
    if (yukino_software_aes_start) {
        yukino_software_aes_start("com.apple.iokit.IOCryptoAcceleratorFamily");
    }
    if (g_yukino_media_setup_done) {
        return g_yukino_media_setup_ok;
    }
    g_yukino_media_setup_done = true;
    g_yukino_media_setup_ok = false;

    int load = yukino_OSKextLoadKextWithIdentifierStartMatching(
        "com.apple.iokit.IOStorageFamily");
    YMEDIA_LOG("setup: IOStorageFamily load+match=%d\n", load);
    const OSSymbol *className = OSSymbol::withCString("IOBlockStorageDevice");
    const OSMetaClass *stock = className
        ? OSMetaClass::getMetaClassWithName(className) : nullptr;
    if (className) className->release();
    if (stock == nullptr) {
        YMEDIA_LOG("setup: IOBlockStorageDevice class missing (load=%d)\n", load);
        return false;
    }
    if (stock->getClassSize() != sizeof(IOBlockStorageDevice)) {
        YMEDIA_LOG("setup: IOBlockStorageDevice size mismatch stock=%u local=%u\n",
                   (unsigned)stock->getClassSize(), (unsigned)sizeof(IOBlockStorageDevice));
        return false;
    }

    OSMetaClass *base = const_cast<OSMetaClass *>(IOBlockStorageDevice::metaClass);
    const OSMetaClass *oldParent = base->getSuperClass();
    if (oldParent != stock) {
        if (oldParent != IOService::metaClass) {
            YMEDIA_LOG("setup: unexpected base superclass %p (IOService %p)\n",
                       oldParent, IOService::metaClass);
            return false;
        }
        int hits = 0;
        int hit = -1;
        uint64_t *words = reinterpret_cast<uint64_t *>(base);
        for (int index = 0; index < 8; index++) {
            if (words[index] == reinterpret_cast<uint64_t>(oldParent)) {
                hits++;
                hit = index;
            }
        }
        if (hits != 1) {
            YMEDIA_LOG("setup: cannot locate superclass link (hits=%d)\n", hits);
            return false;
        }
        words[hit] = reinterpret_cast<uint64_t>(stock);
        if (base->getSuperClass() != stock) {
            YMEDIA_LOG("setup: superclass relink did not take\n");
            return false;
        }
        YMEDIA_LOG("setup: relinked YukinoBlockStorageDevice below stock (slot=%d)\n", hit);
    }

    IOService *provider = nullptr;
    OSDictionary *matching = IOService::serviceMatching("IOPlatformExpertDevice");
    if (matching) {
        provider = IOService::waitForMatchingService(matching, 200000000ULL);
        matching->release();
    }
    if (!provider) {
        provider = IOService::getPlatform();
        if (provider) provider->retain();
    }
    if (!provider) {
        YMEDIA_LOG("setup: platform expert provider unavailable\n");
        return false;
    }

    OSObject *object = OSMetaClass::allocClassWithName("YukinoBlockDevice");
    YukinoBlockDevice *device = OSDynamicCast(YukinoBlockDevice, object);
    if (!device) {
        if (object) object->release();
        YMEDIA_LOG("setup: YukinoBlockDevice allocation failed\n");
        return false;
    }
    if (!device->init(nullptr)) {
        device->release();
        YMEDIA_LOG("setup: YukinoBlockDevice init failed\n");
        return false;
    }
    if (!device->attach(provider)) {
        device->release();
        YMEDIA_LOG("setup: attach failed\n");
        return false;
    }
    if (!device->start(provider)) {
        device->detach(provider);
        device->release();
        YMEDIA_LOG("setup: start failed\n");
        return false;
    }
    g_yukino_media_device = device;
    g_yukino_media_setup_ok = true;
    YMEDIA_LOG("setup: device metaCast(IOBlockStorageDevice)=%d\n",
               device->metaCast("IOBlockStorageDevice") != nullptr ? 1 : 0);
    {
        unsigned drivers = 0;
        yukino_io_media_count_services("IOBlockStorageDriver", &drivers);
        YMEDIA_LOG("setup: after registerService IOBlockStorageDriver=%u\n", drivers);
    }
    return true;
}

extern "C" int
yukino_io_media_rootdev(dev_t *device)
{
    if (!device) return EINVAL;
    YMEDIA_TRACE("rootdev: enter\n");
    if (!yukino_io_media_setup()) {
        YMEDIA_TRACE("rootdev: setup failed\n");
        yukino_bootlog_flush();
        return ENXIO;
    }
    if (!g_yukino_media_whole_ready) {
        YMEDIA_TRACE("rootdev: waiting for whole media\n");
        if (!yukino_io_media_find_whole(500)) {
            if (!g_yukino_media_whole_timeout_logged) {
                unsigned media = 0, drivers = 0, clients = 0;
                yukino_io_media_count_services("IOMedia", &media);
                yukino_io_media_count_services("IOBlockStorageDriver", &drivers);
                yukino_io_media_count_services("IOMediaBSDClient", &clients);
                IOService *resources = IOService::getResourceService();
                OSObject *iobsd = resources ? resources->getProperty("IOBSD") : nullptr;
                YMEDIA_LOG("whole media did not appear within 500 ms (IOMedia=%u IOBlockStorageDriver=%u IOMediaBSDClient=%u IOBSD=%p)\n",
                           media, drivers, clients, iobsd);
                yukino_bootlog_flush();
                g_yukino_media_whole_timeout_logged = true;
            }
            return ENXIO;
        }
    }
    if (!g_yukino_media_volume_ready) {
        if (!yukino_io_media_find_volume(500)) {
            if (!g_yukino_media_volume_timeout_logged) {
                unsigned media = 0, volumes = 0;
                yukino_io_media_count_services("IOMedia", &media);
                (void)yukino_io_media_count_services("AppleAPFSMedia", &volumes);
                YMEDIA_LOG("no APFS volume yet; using whole media for this attempt (IOMedia=%u AppleAPFSMedia=%u)\n",
                           media, volumes);
                yukino_bootlog_flush();
                g_yukino_media_volume_timeout_logged = true;
            }
        }
    }
    *device = g_yukino_media_volume_ready ? g_yukino_media_volume_dev
                                          : g_yukino_media_whole_dev;
    YMEDIA_TRACE("rootdev: return dev=0x%x whole=%d volume=%d\n",
                 (unsigned)*device, g_yukino_media_whole_ready ? 1 : 0,
                 g_yukino_media_volume_ready ? 1 : 0);
    yukino_bootlog_flush();
    return 0;
}

extern "C" int
yukino_io_media_rootname(char *name, size_t size)
{
    if (!name || size == 0) return EINVAL;
    const char *source = nullptr;
    if (g_yukino_media_volume_ready) {
        source = g_yukino_media_volume_name;
    } else if (g_yukino_media_whole_ready) {
        source = g_yukino_media_whole_name;
    }
    if (!source || !source[0] || strlen(source) >= size) return ENXIO;
    strlcpy(name, source, size);
    return 0;
}
