// The PIO-USB frame (the SOF and the frame's transactions) from a timer alarm of its
// own: TIMER1 alarm 2, the handler in SRAM, above the default interrupt priority.
// From murr f5da1c85 (rh1tech/murr PR 22).
//
// Pico-PIO-USB's own way is a repeating timer in an SDK alarm pool. That
// dispatcher (alarm_pool_irq_handler, 726 bytes) is FLASH code at the default
// priority: with the XIP cache kept busy by the emulator's ROM reads, and other
// interrupts of the same priority in front of it, the SOF comes tens of
// microseconds early or late from one frame to the next. A device on the port itself
// does not mind; a hub times the end of the frame from the SOFs, sees the device
// behind it answer across that point and disables its port (port status 0x0101,
// C_PORT_ENABLE) about a second after the device was configured.
//
// With a device on the port the alarm comes USB_FRAME_LEAD_US before the frame and
// the handler waits for the timer's tick: the interrupt's own latency (an
// instruction held by a flash or PSRAM read, a section with interrupts off) stays
// out of the SOF's time. 1% of core0, and only then.
//
// TIMER1 has no other user in this firmware (the SDK's alarms and
// hardware_alarm_claim_unused() all take TIMER0).
#if defined(ZERO2_PIO_USB_HOST)

#include "pico.h"
#include "hardware/irq.h"
#include "hardware/timer.h"
#include "hardware/structs/timer.h"
#include "pio_usb.h"
#include "pio_usb_ll.h" // PIO_USB_ROOT_PORT

#define USB_FRAME_ALARM   2
#define USB_FRAME_IRQ     TIMER1_IRQ_2
#define USB_FRAME_LEAD_US 10u

static uint32_t usb_frame_target; // the next frame's time

static void __not_in_flash_func(usb_frame_isr)(void) {
    timer1_hw->intr = 1u << USB_FRAME_ALARM;
    const uint32_t t = usb_frame_target;
    const uint32_t lead = PIO_USB_ROOT_PORT(0)->connected ? USB_FRAME_LEAD_US : 0u;
    usb_frame_target += 1000u;
    // late by most of a frame (a flash write, a stopped core): start over from now
    if ((int32_t)(usb_frame_target - lead - timer1_hw->timerawl) <= 100) usb_frame_target = timer1_hw->timerawl + 1000u;
    timer1_hw->alarm[USB_FRAME_ALARM] = usb_frame_target - lead;
    while ((int32_t)(timer1_hw->timerawl - t) < 0) continue; // at most the lead
    pio_usb_host_frame();
}

// After tuh_init() of the PIO port, with skip_alarm_pool set in its configuration.
// On the core that calls it.
void usb_pio_frame_start(void) {
    irq_set_exclusive_handler(USB_FRAME_IRQ, usb_frame_isr);
    irq_set_priority(USB_FRAME_IRQ, 0x40);
    usb_frame_target = timer1_hw->timerawl + 1000u;
    timer1_hw->intr = 1u << USB_FRAME_ALARM;
    hw_set_bits(&timer1_hw->inte, 1u << USB_FRAME_ALARM);
    timer1_hw->alarm[USB_FRAME_ALARM] = usb_frame_target;
    irq_set_enabled(USB_FRAME_IRQ, true);
}

#endif // ZERO2_PIO_USB_HOST
