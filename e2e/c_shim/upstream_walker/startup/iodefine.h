/* Host stand-in for the H8/38602 register file, for the registers the walker's
 * infrared, EEPROM and support code touch. Bit fields are declared low bit
 * first, the host compiler's order, so each BIT view names the same bit as on
 * the H8. Every access goes through a function that charges the walker's clock
 * and brings the peripheral models up to date (upstream_walker.c). Registers a
 * model must see being written (TDR3, SSTDR) are wider than a byte and read
 * back 0x100 until written; RDR3 and SSRDR are read through a call, because
 * reading them clears RDRF. */
#ifndef UPSTREAM_WALKER_IODEFINE_H
#define UPSTREAM_WALKER_IODEFINE_H

#define UW_BITS8(b0, b1, b2, b3, b4, b5, b6, b7) \
    struct { unsigned char b0 : 1, b1 : 1, b2 : 1, b3 : 1, b4 : 1, b5 : 1, b6 : 1, b7 : 1; }

struct uw_sci3 {
    union { unsigned char BYTE; } SPCR;
    union { unsigned char BYTE; } SMR3;
    unsigned char BRR3;
    union { unsigned char BYTE; UW_BITS8(CKE0, CKE1, TEIE, MPIE, RE, TE, RIE, TIE) BIT; } SCR3;
    unsigned short TDR3;
    union { unsigned char BYTE; UW_BITS8(MPBT, MPBR, TEND, PER, FER, OER, RDRF, TDRE) BIT; } SSR3;
    unsigned char (*RDR3_read)(void);
    union { unsigned char BYTE; } SEMR;
    union { unsigned char BYTE; } IrCR;
};

struct uw_tw {
    union { unsigned char BYTE; UW_BITS8(r0, r1, r2, r3, r4, BUFEA, BUFEB, CTS) BIT; } TMRW;
    union { unsigned char BYTE; UW_BITS8(IOA, IOB, IOC, IOD, CKS0, CKS1, CKS2, CCLR) BIT; } TCRW;
    union { unsigned char BYTE; UW_BITS8(IMIEA, IMIEB, IMIEC, IMIED, r4, r5, r6, OVIE) BIT; } TIERW;
    /* Read as an unsigned int, as wide as the host's int, so a difference of
     * two counts stays unsigned as it is on the H8 (see upstream_walker.c). */
    unsigned int TCNT;
};

struct uw_io {
    union { unsigned char BYTE; UW_BITS8(B0, B1, B2, B3, B4, B5, B6, B7) BIT; } PDR1;
    union { unsigned char BYTE; UW_BITS8(B0, B1, B2, B3, B4, B5, B6, B7) BIT; } PDR3;
    unsigned char PCR3;
    unsigned char TARGET_F088;
};

struct uw_ssu {
    union { unsigned char BYTE; } SSMR;
    union { unsigned char BYTE; UW_BITS8(CEIE, RIE, TIE, TEIE, r4, RSSTP, RE, TE) BIT; } SSER;
    union { unsigned char BYTE; UW_BITS8(CE, RDRF, TDRE, TEND, r4, r5, ORER, r7) BIT; } SSSR;
    unsigned char (*SSRDR_read)(void);
    unsigned short SSTDR;
};

struct uw_wdt {
    union { unsigned char BYTE; } TCSRWD1;
    unsigned char TCWD;
    union { unsigned char BYTE; } TMWD;
};

union uw_ckstpr1 { unsigned char BYTE; UW_BITS8(TACKSTP, r1, ADCKSTP, r3, r4, r5, S3CKSTP, r7) BIT; };
union uw_ckstpr2 { unsigned char BYTE; UW_BITS8(r0, r1, WDCKSTP, TWCKSTP, SSUCKSTP, r5, r6, r7) BIT; };
union uw_syscr { unsigned char BYTE; };
union uw_irr1 { unsigned char BYTE; UW_BITS8(IRRI0, IRRI1, IRRI2, IRRI3, r4, r5, IRRTB1, IRRTA) BIT; };

volatile struct uw_sci3 *uw_sci3(void);
volatile struct uw_tw *uw_tw(void);
volatile struct uw_io *uw_io(void);
volatile struct uw_ssu *uw_ssu(void);
volatile struct uw_wdt *uw_wdt(void);
volatile union uw_ckstpr1 *uw_ckstpr1(void);
volatile union uw_ckstpr2 *uw_ckstpr2(void);
volatile union uw_irr1 *uw_irr1(void);
volatile union uw_syscr *uw_syscr1(void);
volatile union uw_syscr *uw_syscr2(void);

#define SCI3 (*uw_sci3())
#define TW (*uw_tw())
#define IO (*uw_io())
#define SSU (*uw_ssu())
#define WDT (*uw_wdt())
#define CKSTPR1 (*uw_ckstpr1())
#define CKSTPR2 (*uw_ckstpr2())
#define IRR1 (*uw_irr1())
#define SYSCR1 (*uw_syscr1())
#define SYSCR2 (*uw_syscr2())
#define RDR3 RDR3_read()
#define SSRDR SSRDR_read()

#endif
