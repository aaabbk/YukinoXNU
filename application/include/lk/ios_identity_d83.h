#pragma once
/* Local iOS boot identity = SHA-384 of the pinned iPhone16,1 24B156
 * BuildManifest.plist (manifest SHA-256 1cc6b1a004cbb7d483e0bf95911008c864a4a5479c81eae41acbe4f6402402a4).
 * This is NOT an authenticated iBoot/IM4M trust assertion. */
static const unsigned char lk_ios_boot_manifest[48] = {
    0x6e, 0x1d, 0xbc, 0xe5, 0xb4, 0x6f, 0x04, 0xa9, 0x2e, 0xcd, 0x66, 0xac,
    0x86, 0x76, 0x37, 0xac, 0xea, 0xbe, 0xf1, 0x4a, 0x84, 0xc5, 0x19, 0xfd,
    0x52, 0x3b, 0x3f, 0x08, 0xec, 0x3e, 0x51, 0xee, 0xac, 0x57, 0x40, 0x3f,
    0x49, 0x94, 0x5f, 0xf8, 0x64, 0xa9, 0x4a, 0x8b, 0x5f, 0x14, 0xd7, 0x89,
};
static const char lk_ios_product[] = "iPhone16,1";
static const char lk_ios_board[] = "D83AP";
static const char lk_ios_target[] = "D83";
static const unsigned lk_ios_board_id = 4;
static const char lk_ios_root_matching[] =
    "<dict><key>IOProviderClass</key><string>IOMedia</string>"
    "<key>IOPropertyMatch</key><dict><key>UUID</key><string>"
    "67A26DB8-3EEB-461F-ADB1-98A968E4BA7F</string></dict></dict>";
/* Firmware protocol compatibility ID; not the MT6989 hardware ID. */
static const unsigned lk_ios_chip_id = 0x8130U;
/* Local development identity, not a hardware ECID. */
static const unsigned long long lk_ios_development_id = 0x963ecc0762b044bULL;
/* Development-only identity metadata, not radio resources or Apple credentials. */
static const char lk_ios_development_serial[] = "YKN0762B044B";
static const unsigned char lk_ios_development_wifi[6] = {0x2e, 0x6e, 0x10, 0x7b, 0xfa, 0x10};
static const unsigned char lk_ios_development_bluetooth[6] = {0xe6, 0xac, 0xb7, 0xa9, 0xa9, 0x30};
/* UI facts from the matching DeviceTree; no Apple hardware resources. */
static const struct { char name[32]; unsigned char data[128]; unsigned size; }
lk_ios_product_ui[] = {
    {"product-name", "\x69\x50\x68\x6f\x6e\x65\x20\x31\x35\x20\x50\x72\x6f\x00", 14},
    {"product-description", "\x69\x50\x68\x6f\x6e\x65\x20\x31\x35\x20\x50\x72\x6f\x00", 14},
    {"compatible-device-fallback", "\x69\x50\x68\x6f\x6e\x65\x31\x35\x2c\x32\x00", 11},
    {"compatible-app-variant", "\x30\x00", 2},
    {"artwork-scale-factor", "\x03\x00\x00\x00", 4},
    {"artwork-device-idiom", "\x70\x68\x6f\x6e\x65\x00", 6},
    {"artwork-device-subtype", "\xfc\x09\x00\x00", 4},
    {"artwork-display-gamut", "\x50\x33\x00", 3},
    {"app-macho-architecture", "arm64e", sizeof("arm64e")},
    {"partition-style", "iOS", sizeof("iOS")},
    {"thin-bezel", {1}, 4},
    {"oled-display", {1}, 4},
    {"dictation", {1}, 4},
    {"offline-dictation", {1}, 4},
    {"artwork-dynamic-displaymode", "\x30\x00", 2},
};
