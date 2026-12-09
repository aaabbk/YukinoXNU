/* Build target for the ARM64 Darwin cross build. This is not a hardware
 * description and must not enter Linux-native host builds. The platform is not
 * fixed: an iOS triple defines __ENVIRONMENT_IPHONE_OS_VERSION_MIN_REQUIRED__
 * instead of the macOS one, and everything below has to follow it. */
#if !defined(__arm64__) || \
    !(defined(__ENVIRONMENT_MAC_OS_X_VERSION_MIN_REQUIRED__) || \
      defined(__ENVIRONMENT_IPHONE_OS_VERSION_MIN_REQUIRED__))
#error "TargetConditionals.h is scoped to the ARM64 Darwin cross build"
#endif
#ifndef YUKINO_TARGET_CONDITIONALS_H
#define YUKINO_TARGET_CONDITIONALS_H
#define TARGET_CPU_ARM64 1
#define TARGET_CPU_X86_64 0
#define TARGET_CPU_ARM 0
#define TARGET_CPU_X86 0
#ifdef __ENVIRONMENT_IPHONE_OS_VERSION_MIN_REQUIRED__
#define TARGET_OS_MAC 0
#define TARGET_OS_OSX 0
#define TARGET_OS_IPHONE 1
#define TARGET_OS_IOS 1
#define TARGET_OS_EMBEDDED 1
#else
#define TARGET_OS_MAC 1
#define TARGET_OS_OSX 1
#define TARGET_OS_IPHONE 0
#define TARGET_OS_IOS 0
#define TARGET_OS_EMBEDDED 0
#endif
#define TARGET_OS_TV 0
#define TARGET_OS_WATCH 0
#define TARGET_OS_BRIDGE 0
#define TARGET_OS_SIMULATOR 0
#define TARGET_OS_DRIVERKIT 0
#define TARGET_OS_MACCATALYST 0
#define TARGET_RT_LITTLE_ENDIAN 1
#define TARGET_RT_BIG_ENDIAN 0
#define TARGET_RT_64_BIT 1
#endif
