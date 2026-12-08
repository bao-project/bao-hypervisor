#ifndef R21_ISOLATION_H
#define R21_ISOLATION_H
#include <bao.h>
struct vm;
void r21_attach(struct vm*,volatile uint32_t*,paddr_t);
bool r21_control(unsigned);
bool r21_abort(uint64_t,uint64_t,uint64_t,uint64_t);
void r21_console_put(const char*);
#endif
