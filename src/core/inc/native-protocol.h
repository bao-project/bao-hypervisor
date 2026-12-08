#ifndef BAO_VNIC_NATIVE_PROTOCOL_H
#define BAO_VNIC_NATIVE_PROTOCOL_H

/* Five words of each Guest's private diagnostic page, starting at +0x80. */
#define NATIVE_DIAG_WORD 32U
#define NATIVE_STATE 0
#define NATIVE_UP_COUNT 1
#define NATIVE_DOWN_COUNT 2
#define NATIVE_REUP_COUNT 3
#define NATIVE_DETAIL 4
#define NATIVE_WORDS 5

#define NATIVE_BOOTED 1
#define NATIVE_TUN_LOADED 2
#define NATIVE_LINK_READY 3
#define NATIVE_PASSED 4
#define NATIVE_FAILED 5

#endif
