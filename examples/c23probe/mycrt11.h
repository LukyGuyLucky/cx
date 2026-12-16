#ifndef MYCRT11_H
#define MYCRT11_H
_Noreturn void cx_die(void);
int cx_rs(int * restrict p);
typedef int (*cx_binop)(int, int);
#endif
