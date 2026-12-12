#include <stdio.h>
#include "drivers/board/BoardDesc.h"
#include <pico.h>
#include <pico/platform.h>
#include <hardware/clocks.h>
#include <hardware/pwm.h>
#include <hardware/timer.h>
#include <hardware/structs/systick.h>
#include "PinSerialData_595.h"

extern int board_zifi_owns_pin(unsigned pin); // BoardPins.cpp — yield AY clk to ZiFi

static volatile bool ts_595_enabled = false;

static void PWM_init_pin(uint pinN){
    gpio_set_function(pinN, GPIO_FUNC_PWM);
    uint slice_num = pwm_gpio_to_slice_num(pinN);
	//printf("595 slice_num:%d\n",slice_num);
	pwm_config c_pwm=pwm_get_default_config();
	pwm_config_set_clkdiv(&c_pwm,clock_get_hz(clk_sys)/(4.0*1750000));
	pwm_config_set_wrap(&c_pwm,3);//MAX PWM value
	pwm_init(slice_num,&c_pwm,true);
}

static void PWM_deinit_pin(uint pinN){
	if ( gpio_get_function(pinN) == GPIO_FUNC_PWM ) {
    	uint slice_num = pwm_gpio_to_slice_num(pinN);
		//printf("595 deslice_num:%d\n",slice_num);
		pwm_set_enabled(slice_num, false);
		pwm_config c_pwm = pwm_get_default_config();
		pwm_init(slice_num, &c_pwm, false);
		gpio_deinit(pinN);
	}
}

// A configured AY-clock pin may be unusable for two reasons: the board does not
// route one at all (255 — the W/WS boards, whose module has no free GPIO
// where the carrier expects GP29), or ZiFi has claimed it for its UART. Same answer to
// both: leave the pad alone.
static inline bool ay_clk_usable(unsigned pin) {
	return pin != 255 && !board_zifi_owns_pin(pin);
}

void Init_PWM_175(uint8_t tspin_mode){
	if (!ts_595_enabled) {
		//printf("Init 595\n");
		ts_595_enabled = true;
		switch (tspin_mode) {
			case TSPIN_MODE_GP21:
				PWM_init_pin(g_board.clk_ay1);
				pwm_set_gpio_level(g_board.clk_ay1, 2);
				break;
			case TSPIN_MODE_GP29:
				if (ay_clk_usable(g_board.clk_ay2))
				{
					PWM_init_pin(g_board.clk_ay2);
					pwm_set_gpio_level(g_board.clk_ay2, 2);
				}
				break;
			case TSPIN_MODE_BOTH:
				PWM_init_pin(g_board.clk_ay1);
				pwm_set_gpio_level(g_board.clk_ay1, 2);
				if (ay_clk_usable(g_board.clk_ay2))
				{
					PWM_init_pin(g_board.clk_ay2);
					pwm_set_gpio_level(g_board.clk_ay2, 2);
				}
				break;
		}
		gpio_init(g_board.clk_595);
		gpio_set_dir(g_board.clk_595,GPIO_OUT);
		gpio_init(g_board.data_595);
		gpio_set_dir(g_board.data_595,GPIO_OUT);
		gpio_init(g_board.latch_595);
		gpio_set_dir(g_board.latch_595,GPIO_OUT);
	}
}

void Deinit_PWM_175() {
	if (ts_595_enabled) {
		//printf("DeInit 595\n");
		PWM_deinit_pin(g_board.clk_ay1);
		if (g_board.clk_ay2 != 255) PWM_deinit_pin(g_board.clk_ay2);
		gpio_deinit(g_board.clk_595);
		gpio_deinit(g_board.data_595);
		gpio_deinit(g_board.latch_595);
		ts_595_enabled = false;
	}
}

#define _30MHZ 30000000

inline static void wait_to_adjust(uint32_t wait_nops) {
	for (int i = 0; i < wait_nops; ++i) __asm volatile("nop");
}

static uint32_t wait_nops = 0;

// clk_sys changed (the Config::cpu_mhz switch in main()): the 1.75 MHz AY clock is
// a PWM divider of clk_sys and the 595 strobe delay is counted in nops, so both
// were sized for the boot clock. Re-derive them for the live one.
void ay595_reclock(void) {
	wait_nops = 0;                       // send_to_595 recomputes on its next call
	if (!ts_595_enabled) return;
	const float div = clock_get_hz(clk_sys)/(4.0*1750000);
	if (gpio_get_function(g_board.clk_ay1) == GPIO_FUNC_PWM)
		pwm_set_clkdiv(pwm_gpio_to_slice_num(g_board.clk_ay1), div);
	if (g_board.clk_ay2 != 255 && gpio_get_function(g_board.clk_ay2) == GPIO_FUNC_PWM)
		pwm_set_clkdiv(pwm_gpio_to_slice_num(g_board.clk_ay2), div);
}

void __not_in_flash_func(send_to_595)(uint16_t data) {
	if (wait_nops == 0) {
     	wait_nops = clock_get_hz(clk_sys) / (_30MHZ * 5);
	}
	// The pins are g_board data now: read them once, outside the 16-bit loop.
	// gpio_put is the RP2350 GPIO-coprocessor op (mcrr), which takes the pin in a
	// register either way, so the loop body is what it was with compile-time pins.
	// (Not sio_hw->gpio_set masks: the *_WS boards put the 595 on GPIO40-42.)
	const uint clk = g_board.clk_595, dat = g_board.data_595, lat = g_board.latch_595;
	gpio_put(clk, 0);
	wait_to_adjust(wait_nops);
	for(int i = 0; i < 16; ++i) { 
		gpio_put(dat, (0x8000 & data));
		data <<= 1;
	    gpio_put(clk, 1);
		wait_to_adjust(wait_nops);
	    gpio_put(clk, 0);
		wait_to_adjust(wait_nops);
	}
    gpio_put(lat, 1);
	wait_to_adjust(wait_nops);
	gpio_put(lat, 0);
}

uint16_t control_bits = 0;

void __not_in_flash_func(AY_to595Beep)(bool Beep){ 
	if (Beep) send_to_595( HIGH(Beeper));
	else send_to_595( LOW(Beeper));
};
