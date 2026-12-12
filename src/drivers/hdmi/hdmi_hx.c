// Universal image only: the HSTX command-expander copy of hdmi.c (see hdmi_uni.h).
// Its own object so the linker script can place it by basename (*hdmi_hx.c.o*).
#if defined(BOARD_UNIVERSAL) && BOARD_UNIVERSAL
#define HDMI_HSTX 2
#include "hdmi.c"
#endif
