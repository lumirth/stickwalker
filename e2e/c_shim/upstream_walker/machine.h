/* Host stand-in for the Renesas H8 compiler's intrinsics header. */
#ifndef UPSTREAM_WALKER_MACHINE_H
#define UPSTREAM_WALKER_MACHINE_H
void uw_sleep(void);
#define nop() ((void)0)
#define sleep() uw_sleep()
#define set_imask_ccr(mask) ((void)(mask))
#define get_imask_ccr() 0
#define set_ccr(value) ((void)(value))
#define get_ccr() 0
#define and_ccr(value) ((void)(value))
#define or_ccr(value) ((void)(value))
#endif
