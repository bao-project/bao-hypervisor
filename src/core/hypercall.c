/**
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) Bao Project and Contributors. All rights reserved.
 */

#include <hypercall.h>
#include <r19_guest.h>

/* Experimental Guest -> EL2 console via SMCCC 0xC6000003.
 * x1: packed little-endian ASCII (at most 8 bytes), x2: byte count.
 * NO guest pointers, user-controlled format strings, or MMIO access.
 * Bounded output prevents guest console spam from consuming all EL2 time.
 */
/* One writer per managed physical core; Linux cannot consume the RTOS quota. */
static unsigned long guest_log_chunks[2];
static long int guest_log_hypercall(void)
{
 unsigned long payload=hypercall_get_arg(cpu()->vcpu,0);
 unsigned long length=hypercall_get_arg(cpu()->vcpu,1);
 cpuid_t id=cpu()->id;
 if(id>=2 || !length || length>8)return -HC_E_INVAL_ARGS;
 if(payload==0x0a5145525f435049ULL && length==8)return r19_guest_doorbell()?HC_E_SUCCESS:-HC_E_FAILURE;
 if(payload==0x0a4b43415f435049ULL && length==8)return r19_guest_reply_doorbell()?HC_E_SUCCESS:-HC_E_FAILURE;
 if(guest_log_chunks[id]>=1024UL)return -HC_E_FAILURE;
 guest_log_chunks[id]++;
 return r19_guest_hvc(payload,length)?HC_E_SUCCESS:-HC_E_FAILURE;
}

long int hypercall(unsigned long id)
{
    long int ret = -HC_E_INVAL_ID;

    switch (id) {
        case HC_IPC:
            ret = ipc_hypercall();
            break;
        case HC_REMIO:
            ret = remio_hypercall();
            break;
        case HC_GUEST_LOG:
            ret = guest_log_hypercall();
            break;
        default:
            WARNING("Unknown hypercall id %lu\n", id);
    }

    return ret;
}
