/**
 * Copyright (c) 2021 sekigon-gonnoc
 */

#pragma GCC push_options
#pragma GCC optimize("-O3")

#include <stdio.h>
#include <stdint.h>
#include <string.h> // memcpy

#include "hardware/clocks.h"
#include "hardware/dma.h"
#include "hardware/pio.h"
#include "hardware/pio_instructions.h"
#include "hardware/sync.h"
#include "pico/bootrom.h"
#include "pico/stdlib.h"
#include "pico/platform.h"

#include "pio_usb.h"
#include "usb_definitions.h"
#include "pio_usb_configuration.h"
#include "pio_usb_ll.h"
#include "usb_crc.h"

#define UNUSED_PARAMETER(x) (void)x

usb_device_t pio_usb_device[PIO_USB_DEVICE_CNT];
pio_port_t pio_port[1];
root_port_t pio_usb_root_port[PIO_USB_ROOT_PORT_CNT];
endpoint_t pio_usb_ep_pool[PIO_USB_EP_POOL_CNT];

static uint8_t ack_encoded[5];
static uint8_t nak_encoded[5];
static uint8_t stall_encoded[5];
static uint8_t pre_encoded[5];

// PICO-SPEC PATCH: bound the TX-side spin loops.
//
// Upstream waits forever on the TX state machine's IRQ/PC flags. All of that code
// runs inside the 1 ms SOF timer IRQ, so a state machine that never completes (bus
// glitch, aborted DMA, a stall while the SM is disabled) freezes the WHOLE firmware
// with interrupts held — observed as "works, then hangs at random". The waits below
// get a ceiling instead: a full-speed 64-byte data packet is ~46 us on the wire and
// a low-speed 8-byte one ~60 us, so PIO_USB_TX_WAIT_US is over an order of magnitude
// of headroom. On expiry we simply return; the transaction then fails its CRC /
// handshake check and TinyUSB retries it, exactly like a NAK'd or corrupted packet.
// pio_usb_tx_timeouts counts the events for diagnostics (main.cpp logs changes).
#define PIO_USB_TX_WAIT_US 500
volatile uint32_t pio_usb_tx_timeouts = 0;

// Variant that must NOT return early: send_pre() has to finish switching the bus
// from full-speed (the PRE token) to low-speed even if the wait timed out, or
// pp->low_speed and the SM programs stay out of sync with the endpoint and EVERY
// following low-speed transaction is garbage (a low-speed device behind a hub is the
// only user of this path — direct-attached devices never send PRE).
#define PIO_USB_TX_WAIT_NORET(cond)                               \
  do {                                                            \
    uint32_t _t0 = get_time_us_32();                              \
    while (cond) {                                                \
      if (get_time_us_32() - _t0 > PIO_USB_TX_WAIT_US) {          \
        pio_usb_tx_timeouts++;                                    \
        break;                                                    \
      }                                                           \
    }                                                             \
  } while (0)

#define PIO_USB_TX_WAIT(cond)                                     \
  do {                                                            \
    uint32_t _t0 = get_time_us_32();                              \
    while (cond) {                                                \
      if (get_time_us_32() - _t0 > PIO_USB_TX_WAIT_US) {           \
        pio_usb_tx_timeouts++;                                    \
        return;                                                   \
      }                                                           \
    }                                                             \
  } while (0)

//--------------------------------------------------------------------+
// Bus functions
//--------------------------------------------------------------------+

static void __no_inline_not_in_flash_func(send_pre)(pio_port_t *pp) {
  // send PRE token in full-speed
  pp->low_speed = false;
  uint16_t instr = pp->fs_tx_pre_program->instructions[0];
  pp->pio_usb_tx->instr_mem[pp->offset_tx] = instr;

  SM_SET_CLKDIV(pp->pio_usb_tx, pp->sm_tx, pp->clk_div_fs_tx);

  pio_sm_exec(pp->pio_usb_tx, pp->sm_tx, pp->tx_start_instr);
  pp->pio_usb_tx->irq = IRQ_TX_ALL_MASK;       // clear complete flag
  dma_channel_transfer_from_buffer_now(pp->tx_ch, pre_encoded,
                                       sizeof(pre_encoded));

  PIO_USB_TX_WAIT_NORET((pp->pio_usb_tx->irq & IRQ_TX_EOP_MASK) == 0); // PICO-SPEC PATCH
  // Wait for complete transmission of the PRE packet. We don't want to
  // accidentally send trailing Ks in low speed mode due to an early start
  // instruction that re-enables the outputs.
  uint32_t stall_mask = 1 << (PIO_FDEBUG_TXSTALL_LSB + pp->sm_tx);
  pp->pio_usb_tx->fdebug = stall_mask; // clear sticky stall mask bit
  PIO_USB_TX_WAIT_NORET(!(pp->pio_usb_tx->fdebug & stall_mask));    // PICO-SPEC PATCH

  // change bus speed to low-speed
  pp->low_speed = true;
  pio_sm_set_enabled(pp->pio_usb_tx, pp->sm_tx, false);
  instr = pp->fs_tx_program->instructions[0];
  pp->pio_usb_tx->instr_mem[pp->offset_tx] = instr;
  SM_SET_CLKDIV(pp->pio_usb_tx, pp->sm_tx, pp->clk_div_ls_tx);
  pio_sm_set_enabled(pp->pio_usb_tx, pp->sm_tx, true);

  // pio_sm_clear_fifos(pp->pio_usb_tx, pp->sm_tx);
  // pio_sm_exec(pp->pio_usb_tx, pp->sm_tx, pp->tx_start_instr);
  // SM_SET_CLKDIV_MAXSPEED(pp->pio_usb_rx, pp->sm_rx);

  pio_sm_set_enabled(pp->pio_usb_rx, pp->sm_eop, false);
  SM_SET_CLKDIV(pp->pio_usb_rx, pp->sm_eop, pp->clk_div_ls_rx);
  pio_sm_set_enabled(pp->pio_usb_rx, pp->sm_eop, true);
}

void __not_in_flash_func(pio_usb_bus_usb_transfer)(pio_port_t *pp,
                                              uint8_t *data, uint16_t len) {
  if (pp->need_pre) {
    send_pre(pp);
  }

  pio_sm_exec(pp->pio_usb_tx, pp->sm_tx, pp->tx_start_instr);
  dma_channel_transfer_from_buffer_now(pp->tx_ch, data, len);
  pp->pio_usb_tx->irq = IRQ_TX_ALL_MASK; // clear complete flag

  io_ro_32 *pc = &pp->pio_usb_tx->sm[pp->sm_tx].addr;
  PIO_USB_TX_WAIT((pp->pio_usb_tx->irq & IRQ_TX_ALL_MASK) == 0);   // PICO-SPEC PATCH
  pp->pio_usb_tx->irq = IRQ_TX_ALL_MASK; // clear complete flag

  if (pp->low_speed) {
    // For Low speed host, wait until EOP is fully sent. Otherwise, we can send another packet
    // before inter-packet delay timeout, which is 2-bit time by USB specs.
    // For Full speed, our overhead is probably enough without this additional wait.
    PIO_USB_TX_WAIT(*pc <= PIO_USB_TX_ENCODED_DATA_COMP);         // PICO-SPEC PATCH
  } else {
    PIO_USB_TX_WAIT(*pc < PIO_USB_TX_ENCODED_DATA_COMP);          // PICO-SPEC PATCH
  }
}

void __no_inline_not_in_flash_func(pio_usb_bus_send_token)(pio_port_t *pp,
                                                           uint8_t token,
                                                           uint8_t addr,
                                                           uint8_t ep_num) {

  uint8_t packet[4] = {USB_SYNC, token, 0, 0};
  uint16_t dat = ((uint16_t)(ep_num & 0xf) << 7) | (addr & 0x7f);
  uint8_t crc = calc_usb_crc5(dat);
  packet[2] = dat & 0xff;
  packet[3] = (crc << 3) | ((dat >> 8) & 0x1f);

  uint8_t packet_encoded[sizeof(packet) * 2 * 7 / 6 + 2];
  uint8_t encoded_len = pio_usb_ll_encode_tx_data(packet, sizeof(packet), packet_encoded);

  pio_usb_bus_usb_transfer(pp, packet_encoded, encoded_len);
}

void __no_inline_not_in_flash_func(pio_usb_bus_prepare_receive)(const pio_port_t *pp) {
  pio_sm_set_enabled(pp->pio_usb_rx, pp->sm_rx, false);
  pio_sm_clear_fifos(pp->pio_usb_rx, pp->sm_rx);
  pio_sm_restart(pp->pio_usb_rx, pp->sm_rx);
  pio_sm_exec(pp->pio_usb_rx, pp->sm_rx, pp->rx_reset_instr);
  pio_sm_exec(pp->pio_usb_rx, pp->sm_rx, pp->rx_reset_instr2);
  pio_sm_set_enabled(pp->pio_usb_rx, pp->sm_rx, true);
}

static inline __force_inline bool pio_usb_bus_wait_for_rx_start(const pio_port_t* pp) {
  // USB 2.0 specs: 7.1.19.1: handshake timeout
  // Full-Speed (12 Mbps): 1 bit time = 1 / 12 MHz = 83.3 ns --> 16 bit times = 1.33 µs
  // Low-Speed (1.5 Mbps): 1 bit time = 1 / 1.5 MHz = 666.7 ns --> 16 bit times = 10.67 µs

  // We're starting the timing somewhere in the current microsecond so always assume the first one
  // is less than a full microsecond. For example, a wait of 2 could actually be 1.1 microseconds.
  // We will use 3 us (24 bit time) for Full speed and 12us (18 bit time) for Low speed.
  uint32_t start = get_time_us_32();
  uint32_t timeout = pp->low_speed ? 12 : 3;
  while (get_time_us_32() - start <= timeout) {
    if ((pp->pio_usb_rx->irq & IRQ_RX_START_MASK) != 0) {
      return true;
    }
  }
  return false;
};

uint8_t __no_inline_not_in_flash_func(pio_usb_bus_wait_handshake)(pio_port_t* pp) {
  if (!pio_usb_bus_wait_for_rx_start(pp)) {
    return 0;
  }

  int16_t idx = 0;
  // Timeout in seven microseconds. That is enough time to receive one byte at low speed.
  // This is to detect packets without an EOP because the device was unplugged.
  uint32_t start = get_time_us_32();
  while (get_time_us_32() - start <= 7) {
    if (idx < 2 && pio_sm_get_rx_fifo_level(pp->pio_usb_rx, pp->sm_rx)) {
      uint8_t data = pio_sm_get(pp->pio_usb_rx, pp->sm_rx) >> 24;
      pp->usb_rx_buffer[idx++] = data;

      start = get_time_us_32(); // reset timeout when a byte is received
    } else if ((pp->pio_usb_rx->irq & IRQ_RX_COMP_MASK) != 0) {
      break; // exit if we've gotten an EOP
    }
  }

  if (idx != 2 || pp->usb_rx_buffer[0] != USB_SYNC) {
    return 0; // invalid handshake
  }

  return pp->usb_rx_buffer[1];
}

int __no_inline_not_in_flash_func(pio_usb_bus_receive_packet_and_handshake)(
    pio_port_t *pp, uint8_t handshake) {
  uint16_t crc = 0xffff;
  uint16_t crc_prev = 0xffff;
  uint16_t crc_prev2 = 0xffff;
  uint16_t crc_receive = 0xffff;
  bool crc_match = false;
  const uint16_t rx_buf_len = sizeof(pp->usb_rx_buffer) / sizeof(pp->usb_rx_buffer[0]);
  int16_t idx = 0;

  // Per USB Specs 7.1.18 for turnaround: We must wait at least 2 bit times for inter-packet delay.
  // This is essential for working with LS device specially when we overlocked the mcu.
  // Pre-calculate number of cycle per bit time
  // - Lowspeed: 1 bit time = (cpufreq / 1.5 Mhz) = clk_div_ls_tx.div_int*6Mhz / 1.5 Mhz = 4 * clk_div_ls_tx.div_int
  // - Fullspeed 1 bit time = (cpufreq / 12 Mhz) = clk_div_fs_tx.div_int*48Mhz / 12 Mhz = 4 * clk_div_fs_tx.div_int
  // Since there is also overhead, we only wait 1.5 bit for LS and no wait for FS
  uint32_t turnaround_in_cycle = 0;
  if (pp->low_speed) {
    turnaround_in_cycle = 6 * pp->clk_div_ls_tx.div_int; // 1.5 bit time
  }

  // PICO-SPEC PATCH (from murr f5da1c85): the full-speed ACK waits the inter-packet
  // delay too (two bit times from the end of the EOP's SE0). "Our overhead is
  // enough" held at the 125 MHz this was written for; at 252..504 MHz the ACK
  // started ~1 bit after the SE0. A device on the root port takes that, a hub does
  // not pass it on: the device behind it never sees its data acknowledged and NAKs
  // the status stage for ever. The bus pins are read back from the RX state
  // machines (full speed: decoder jmp pin = D+, edge detector jmp pin = D-); both
  // inputs are inverted, so idle J reads D+ = 0, D- = 1 and SE0 reads 1, 1.
  uint32_t fs_ack_gap = 0;
  uint32_t fs_bus_mask = 0;
  uint32_t fs_idle_j = 0;
  if (!pp->low_speed && handshake == USB_PID_ACK) {
    fs_ack_gap = 8 * pp->clk_div_fs_tx.div_int; // a bit is 4 * div_int cycles
    uint const base = pio_get_gpio_base(pp->pio_usb_rx);
    uint const dp = base + ((pp->pio_usb_rx->sm[pp->sm_rx].execctrl & PIO_SM0_EXECCTRL_JMP_PIN_BITS) >>
                            PIO_SM0_EXECCTRL_JMP_PIN_LSB);
    uint const dm = base + ((pp->pio_usb_rx->sm[pp->sm_eop].execctrl & PIO_SM0_EXECCTRL_JMP_PIN_BITS) >>
                            PIO_SM0_EXECCTRL_JMP_PIN_LSB);
    fs_idle_j = (uint32_t)(1ull << dm);
    fs_bus_mask = (uint32_t)(1ull << dp) | fs_idle_j;
  }

  if (!pio_usb_bus_wait_for_rx_start(pp)) {
    return -1;
  }

  // Timing Critical: use local variable to reduce de-reference
  PIO pio_usb_rx = pp->pio_usb_rx;
  uint sm_rx =  pp->sm_rx;
  uint8_t *usb_rx_buffer = pp->usb_rx_buffer;

  // Timeout in seven microseconds. That is enough time to receive one byte at low speed.
  // This is to detect packets without an EOP because the device was unplugged.
  uint32_t start = get_time_us_32();
  while (1) {
    if (pio_sm_get_rx_fifo_level(pio_usb_rx, sm_rx)) {
      uint8_t data = pio_sm_get(pio_usb_rx, sm_rx) >> 24;
      if (idx < rx_buf_len) {
        usb_rx_buffer[idx] = data;
      }
      start = get_time_us_32(); // reset timeout when a byte is received

      if (idx >= 2) {
        crc_prev2 = crc_prev;
        crc_prev = crc;
        crc = update_usb_crc16(crc, data);
        crc_receive = (crc_receive >> 8) | (data << 8);
        crc_match = ((crc_receive ^ 0xffff) == crc_prev2);
      }
      idx++;
    } else if ((pio_usb_rx->irq & IRQ_RX_COMP_MASK) != 0) {
      // Exit since we've gotten an EOP.
      // Timing critical: per USB specs, handshake must be sent within 2-7 bit-time strictly
      if (turnaround_in_cycle) {
        busy_wait_at_least_cycles(turnaround_in_cycle); // wait for turnaround for LS only
      }

      if (handshake == USB_PID_ACK) {
        // Only ACK if crc matches
        if (idx >= 4 && crc_match) {
          if (fs_ack_gap) { // PICO-SPEC PATCH: see fs_ack_gap above
            // The EOP flag comes during the SE0: wait for the J after it
            if ((gpio_get_all() & fs_bus_mask) != fs_idle_j) {
              uint32_t const t0 = get_time_us_32();
              do {
                if (get_time_us_32() - t0 > 1) return -1; // no ACK: the device sends again
              } while ((gpio_get_all() & fs_bus_mask) != fs_idle_j);
            }
            busy_wait_at_least_cycles(fs_ack_gap);
          }
          pio_usb_bus_usb_transfer(pp, ack_encoded, 5);
          return idx - 4;
        }
      } else if (handshake == USB_PID_NAK) {
        pio_usb_bus_usb_transfer(pp, nak_encoded, 5);
      } else {
        pio_usb_bus_usb_transfer(pp, stall_encoded, 5);
      }
      break;
    } else if (get_time_us_32() - start > 7) {
      return -1; // device is probably unplugged
    }
  }

  return -1;
}

static __always_inline void add_pio_host_rx_program(PIO pio,
                                             const pio_program_t *program,
                                             const pio_program_t *debug_program,
                                             uint *offset, int debug_pin) {
  if (debug_pin < 0) {
    *offset = pio_add_program(pio, program);
  } else {
    *offset = pio_add_program(pio, debug_program);
  }
}

/* PICO-SPEC PATCH (from murr f5da1c85): start-up only, from flash and for size
 * (1.4 KB of SRAM) */
__attribute__((optimize("Os")))
static void initialize_host_programs(
    pio_port_t *pp, const pio_usb_configuration_t *c, root_port_t *port) {
  // TX program should be placed at address 0
  pio_add_program_at_offset(pp->pio_usb_tx, pp->fs_tx_program, 0);
  pp->offset_tx = 0;
  usb_tx_fs_program_init(pp->pio_usb_tx, pp->sm_tx, pp->offset_tx, port->pin_dp,
                         port->pin_dm);
  uint32_t sideset_fj_lk;
  if (c->pinout == PIO_USB_PINOUT_DPDM) {
    sideset_fj_lk = pio_encode_sideset(2, usb_tx_dpdm_FJ_LK);
  } else {
    sideset_fj_lk = pio_encode_sideset(2, usb_tx_dmdp_FJ_LK);
  }

  pp->tx_start_instr = pio_encode_jmp(pp->offset_tx + 4) | sideset_fj_lk;
  pp->tx_reset_instr = pio_encode_jmp(pp->offset_tx + 2) | sideset_fj_lk;

  add_pio_host_rx_program(pp->pio_usb_rx, &usb_nrzi_decoder_program,
                          &usb_nrzi_decoder_debug_program, &pp->offset_rx,
                          c->debug_pin_rx);
  usb_rx_fs_program_init(pp->pio_usb_rx, pp->sm_rx, pp->offset_rx, port->pin_dp,
                         port->pin_dm, c->debug_pin_rx);
  pp->rx_reset_instr = pio_encode_jmp(pp->offset_rx);
  pp->rx_reset_instr2 = pio_encode_set(pio_x, 0);

  add_pio_host_rx_program(pp->pio_usb_rx, &usb_edge_detector_program,
                          &usb_edge_detector_debug_program, &pp->offset_eop,
                          c->debug_pin_eop);
  eop_detect_fs_program_init(pp->pio_usb_rx, c->sm_eop, pp->offset_eop,
                             port->pin_dp, port->pin_dm, true,
                             c->debug_pin_eop);

  usb_tx_configure_pins(pp->pio_usb_tx, pp->sm_tx, port->pin_dp, port->pin_dm);

  pio_sm_set_jmp_pin(pp->pio_usb_rx, pp->sm_rx, port->pin_dp);
  pio_sm_set_jmp_pin(pp->pio_usb_rx, pp->sm_eop, port->pin_dm);
  pio_sm_set_in_pins(pp->pio_usb_rx, pp->sm_eop, port->pin_dp);
}

static void configure_tx_channel(uint8_t ch, PIO pio, uint sm) {
  dma_channel_config conf = dma_channel_get_default_config(ch);

  channel_config_set_read_increment(&conf, true);
  channel_config_set_write_increment(&conf, false);
  channel_config_set_transfer_data_size(&conf, DMA_SIZE_8);
  channel_config_set_dreq(&conf, pio_get_dreq(pio, sm, true));

  dma_channel_set_config(ch, &conf, false);
  dma_channel_set_write_addr(ch, &pio->txf[sm], false);
}

static void apply_config(pio_port_t *pp, const pio_usb_configuration_t *c,
                         root_port_t *port) {
  pp->pio_usb_tx = pio_get_instance(c->pio_tx_num);
  pp->sm_tx = c->sm_tx;
  pp->tx_ch = c->tx_ch;
  pp->pio_usb_rx = pio_get_instance(c->pio_rx_num);
  pp->sm_rx = c->sm_rx;
  pp->sm_eop = c->sm_eop;
  port->pin_dp = c->pin_dp;

  uint highest_pin;
  if (c->pinout == PIO_USB_PINOUT_DPDM) {
    port->pin_dm = c->pin_dp + 1;
    highest_pin = port->pin_dm;
    pp->fs_tx_program = &usb_tx_dpdm_program;
    pp->fs_tx_pre_program = &usb_tx_pre_dpdm_program;
    pp->ls_tx_program = &usb_tx_dmdp_program;
  } else {
    port->pin_dm = c->pin_dp - 1;
    highest_pin = port->pin_dp;
    pp->fs_tx_program = &usb_tx_dmdp_program;
    pp->fs_tx_pre_program = &usb_tx_pre_dmdp_program;
    pp->ls_tx_program = &usb_tx_dpdm_program;
  }

#if defined(PICO_PIO_USE_GPIO_BASE) && PICO_PIO_USE_GPIO_BASE+0
  if (highest_pin > 32) {
    pio_set_gpio_base(pp->pio_usb_tx, 16);
    pio_set_gpio_base(pp->pio_usb_rx, 16);
  }
#else
  (void)highest_pin;
#endif

  port->pinout = c->pinout;

  pp->debug_pin_rx = c->debug_pin_rx;
  pp->debug_pin_eop = c->debug_pin_eop;

  pio_sm_claim(pp->pio_usb_tx, pp->sm_tx);
  pio_sm_claim(pp->pio_usb_rx, pp->sm_rx);
  pio_sm_claim(pp->pio_usb_rx, pp->sm_eop);
}

static void port_pin_drive_setting(const root_port_t *port) {
  gpio_set_slew_rate(port->pin_dp, GPIO_SLEW_RATE_FAST);
  gpio_set_slew_rate(port->pin_dm, GPIO_SLEW_RATE_FAST);
  gpio_set_drive_strength(port->pin_dp, GPIO_DRIVE_STRENGTH_12MA);
  gpio_set_drive_strength(port->pin_dm, GPIO_DRIVE_STRENGTH_12MA);
}

void pio_usb_bus_init(pio_port_t *pp, const pio_usb_configuration_t *c,
                      root_port_t *root) {
  memset(root, 0, sizeof(root_port_t));

  pp->pio_usb_tx = pio_get_instance(c->pio_tx_num);
  dma_claim_mask(1<<c->tx_ch);
  configure_tx_channel(c->tx_ch, pp->pio_usb_tx, c->sm_tx);

  apply_config(pp, c, root);
  initialize_host_programs(pp, c, root);
  port_pin_drive_setting(root);
  root->initialized = true;
  root->dev_addr = 0;

  // pre-encode handshake packets
  uint8_t raw_packet[] = {USB_SYNC, USB_PID_ACK};
  pio_usb_ll_encode_tx_data(raw_packet, 2, ack_encoded);
  raw_packet[1] = USB_PID_NAK;
  pio_usb_ll_encode_tx_data(raw_packet, 2, nak_encoded);
  raw_packet[1] = USB_PID_STALL;
  pio_usb_ll_encode_tx_data(raw_packet, 2, stall_encoded);
  raw_packet[1] = USB_PID_PRE;
  pio_usb_ll_encode_tx_data(raw_packet, 2, pre_encoded);
}

//--------------------------------------------------------------------+
// Application API
//--------------------------------------------------------------------+

endpoint_t *pio_usb_get_endpoint(usb_device_t *device, uint8_t idx) {
  uint8_t ep_id = device->endpoint_id[idx];
  if (ep_id == 0) {
    return NULL;
  } else if (ep_id >= 1) {
    return &pio_usb_ep_pool[ep_id - 1];
  }
  return NULL;
}

int __no_inline_not_in_flash_func(pio_usb_get_in_data)(endpoint_t *ep,
                                                       uint8_t *buffer,
                                                       uint8_t len) {
#if PIO_USB_TX_BUF_CNT
  (void)ep; (void)buffer; (void)len;
  return -1; // no buffer of its own to receive into
#else
  if (ep->has_transfer || ep->is_tx) {
    return -1;
  }

  if (ep->new_data_flag) {
    len = len < ep->actual_len ? len : ep->actual_len;
    memcpy(buffer, (void *)ep->buffer, len);

    ep->new_data_flag = false;

    return pio_usb_ll_transfer_start(ep, ep->buffer, ep->size) ? len : -1;
  }

  return -1;
#endif
}

int __no_inline_not_in_flash_func(pio_usb_set_out_data)(endpoint_t *ep,
                                                        const uint8_t *buffer,
                                                        uint8_t len) {
  if (ep->has_transfer || !ep->is_tx) {
    return -1;
  }

  return pio_usb_ll_transfer_start(ep, (uint8_t *)buffer, len) ? 0 : -1;
}

//--------------------------------------------------------------------+
// Low Level Function
//--------------------------------------------------------------------+

void __no_inline_not_in_flash_func(pio_usb_ll_configure_endpoint)(
    endpoint_t *ep, uint8_t const *desc_endpoint) {
  const endpoint_descriptor_t *d = (const endpoint_descriptor_t *)desc_endpoint;
  ep->size = d->max_size[0] | (d->max_size[1] << 8);
  ep->ep_num = d->epaddr;
  ep->attr = d->attr;
  ep->interval = d->interval;
  ep->interval_counter = 0;
  ep->data_id = 0;
}

// Encode transfer data to 2bit sequence represents TX PIO instruction address
/* PICO-SPEC PATCH (from murr f5da1c85): for size - at the file's -O3 this loop was
 * 3.7 KB of SRAM in three clones; it runs before a transaction, not inside a bus
 * turnaround */
__attribute__((optimize("Os"), noclone))
uint8_t __no_inline_not_in_flash_func(pio_usb_ll_encode_tx_data)(
    uint8_t const *buffer, uint8_t buffer_len, uint8_t *encoded_data) {
  uint16_t bit_idx = 0;
  int current_state = 1;
  int bit_stuffing = 6;
  for (int idx = 0; idx < buffer_len; idx++) {
    uint8_t data_byte = buffer[idx];
    for (int b = 0; b < 8; b++) {
      uint8_t byte_idx = bit_idx >> 2;
      encoded_data[byte_idx] <<= 2;
      if (data_byte & (1 << b)) {
        if (current_state) {
          encoded_data[byte_idx] |= PIO_USB_TX_ENCODED_DATA_K;
        } else {
          encoded_data[byte_idx] |= PIO_USB_TX_ENCODED_DATA_J;
        }
        bit_stuffing--;
      } else {
        if (current_state) {
          encoded_data[byte_idx] |= PIO_USB_TX_ENCODED_DATA_J;
          current_state = 0;
        } else {
          encoded_data[byte_idx] |= PIO_USB_TX_ENCODED_DATA_K;
          current_state = 1;
        }
        bit_stuffing = 6;
      }

      bit_idx++;

      if (bit_stuffing == 0) {
        byte_idx = bit_idx >> 2;
        encoded_data[byte_idx] <<= 2;

        if (current_state) {
          encoded_data[byte_idx] |= PIO_USB_TX_ENCODED_DATA_J;
          current_state = 0;
        } else {
          encoded_data[byte_idx] |= PIO_USB_TX_ENCODED_DATA_K;
          current_state = 1;
        }
        bit_stuffing = 6;
        bit_idx++;
      }
    }
  }

  uint8_t byte_idx = bit_idx >> 2;
  encoded_data[byte_idx] <<= 2;
  encoded_data[byte_idx] |= PIO_USB_TX_ENCODED_DATA_SE0;
  bit_idx++;

  byte_idx = bit_idx >> 2;
  encoded_data[byte_idx] <<= 2;
  encoded_data[byte_idx] |= PIO_USB_TX_ENCODED_DATA_COMP;
  bit_idx++;

  // terminate buffers with K
  do {
    byte_idx = bit_idx >> 2;
    encoded_data[byte_idx] <<= 2;
    encoded_data[byte_idx] |= PIO_USB_TX_ENCODED_DATA_K;
    bit_idx++;
  } while (bit_idx & 0x03);

  byte_idx = bit_idx >> 2;
  return byte_idx;
}

#if PIO_USB_TX_BUF_CNT
// PICO-SPEC PATCH (from murr f5da1c85): see PIO_USB_TX_BUF_CNT in
// pio_usb_configuration.h
static uint8_t tx_buf[PIO_USB_TX_BUF_CNT][PIO_USB_TX_BUF_SIZE];
static uint32_t tx_buf_used; // a bit a slot

static bool __no_inline_not_in_flash_func(tx_buf_take)(endpoint_t *ep) {
  if (ep->buffer) {
    return true;
  }
  bool ok = false;
  const uint32_t irq = save_and_disable_interrupts();
  for (unsigned i = 0; i < PIO_USB_TX_BUF_CNT; i++) {
    if (!(tx_buf_used & (1u << i))) {
      tx_buf_used |= 1u << i;
      ep->buffer = tx_buf[i];
      ok = true;
      break;
    }
  }
  restore_interrupts(irq);
  return ok;
}

void __no_inline_not_in_flash_func(pio_usb_ll_tx_buf_release)(endpoint_t *ep) {
  const uint32_t irq = save_and_disable_interrupts();
  if (ep->buffer) {
    tx_buf_used &= ~(1u << ((unsigned)(ep->buffer - tx_buf[0]) / PIO_USB_TX_BUF_SIZE));
    ep->buffer = NULL;
  }
  restore_interrupts(irq);
}
#endif

static inline __force_inline void prepare_tx_data(endpoint_t *ep) {
  uint16_t const xact_len = pio_usb_ll_get_transaction_len(ep);
  uint8_t buffer[PIO_USB_EP_SIZE + 4];
  buffer[0] = USB_SYNC;
  buffer[1] = (ep->data_id == 1) ? USB_PID_DATA1
                                 : USB_PID_DATA0; // USB_PID_SETUP also DATA0
  memcpy(buffer + 2, ep->app_buf, xact_len);

  uint16_t const crc16 = calc_usb_crc16(ep->app_buf, xact_len);
  buffer[2 + xact_len] = crc16 & 0xff;
  buffer[2 + xact_len + 1] = crc16 >> 8;

  ep->encoded_data_len =
      pio_usb_ll_encode_tx_data(buffer, xact_len + 4, ep->buffer);
}

bool __no_inline_not_in_flash_func(pio_usb_ll_transfer_start)(endpoint_t *ep,
                                                              uint8_t *buffer,
                                                              uint16_t buflen) {
  if (ep->has_transfer) {
    return false;
  }
#if PIO_USB_TX_BUF_CNT
  if (ep->is_tx && !tx_buf_take(ep)) {
    return false; // every transmit buffer is in a pending transfer
  }
#endif

  ep->app_buf = buffer;
  ep->total_len = buflen;
  ep->actual_len = 0;
  ep->failed_count = 0;

  if (ep->is_tx) {
    prepare_tx_data(ep);
  } else {
    ep->new_data_flag = false;
  }

  ep->transfer_started = false;
  ep->transfer_aborted = false;
  ep->has_transfer = true;

  return true;
}

bool __no_inline_not_in_flash_func(pio_usb_ll_transfer_continue)(
    endpoint_t *ep, uint16_t xferred_bytes) {
  ep->app_buf += xferred_bytes;
  ep->actual_len += xferred_bytes;
  ep->data_id ^= 1;

  if ((xferred_bytes < ep->size) || (ep->actual_len >= ep->total_len)) {
    // complete if all bytes transferred or short packet
    pio_usb_ll_transfer_complete(ep, PIO_USB_INTS_ENDPOINT_COMPLETE_BITS);
    return false;
  } else {
    if (ep->is_tx) {
      prepare_tx_data(ep);
    }

    return true;
  }
}

void __no_inline_not_in_flash_func(pio_usb_ll_transfer_complete)(
    endpoint_t *ep, uint32_t flag) {
  root_port_t *rport = PIO_USB_ROOT_PORT(ep->root_idx);
  uint32_t const ep_mask = (1u << (ep - pio_usb_ep_pool));

  rport->ints |= flag;

  if (flag == PIO_USB_INTS_ENDPOINT_COMPLETE_BITS) {
    rport->ep_complete |= ep_mask;
    if (!ep->is_tx) {
      ep->new_data_flag = true;
    }
  } else if (flag == PIO_USB_INTS_ENDPOINT_ERROR_BITS) {
    rport->ep_error |= ep_mask;
  } else if (flag == PIO_USB_INTS_ENDPOINT_STALLED_BITS) {
    rport->ep_stalled |= ep_mask;
  } else {
    // something wrong
  }

  ep->has_transfer = false;
#if PIO_USB_TX_BUF_CNT
  pio_usb_ll_tx_buf_release(ep);
#endif
}

int pio_usb_host_add_port(uint8_t pin_dp, PIO_USB_PINOUT pinout) {
  for (int idx = 0; idx < PIO_USB_ROOT_PORT_CNT; idx++) {
    root_port_t *root = PIO_USB_ROOT_PORT(idx);
    if (!root->initialized) {
      root->pin_dp = pin_dp;

      if (pinout == PIO_USB_PINOUT_DPDM) {
        root->pin_dm = pin_dp + 1;
      } else {
        root->pin_dm = pin_dp - 1;
      }
      root->pinout = pinout;

      gpio_pull_down(pin_dp);
      gpio_pull_down(root->pin_dm);
      pio_gpio_init(pio_port[0].pio_usb_tx, pin_dp);
      pio_gpio_init(pio_port[0].pio_usb_tx, root->pin_dm);
      gpio_set_inover(pin_dp, GPIO_OVERRIDE_INVERT);
      gpio_set_inover(root->pin_dm, GPIO_OVERRIDE_INVERT);
      pio_sm_set_pindirs_with_mask64(pio_port[0].pio_usb_tx, pio_port[0].sm_tx, 0,
                                   (1ull << pin_dp) | (1ull << root->pin_dm));
      port_pin_drive_setting(root);
      root->initialized = true;

      return 0;
    }
  }

  return -1;
}

#pragma GCC pop_options
