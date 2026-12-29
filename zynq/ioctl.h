#pragma once

#include <linux/types.h>

/*-------------------------------------------------------------------------------------------------------------------------------------*/

#define AD8370_SET _IOW('Z', 0, __u32)

// 0 - HF Mode, 1 - Airmmode
#define MODE_SET _IOW('Z', 1, __u32)

// 0 - EXT CLK, 1 - INT CLK
#define CLK_SET _IOW('Z', 2, __u32)

// get FPGA DNA
#define GET_DNA _IOR('Z', 3, __u64)

// start RX, u16 is decimate
#define RX_START _IOW('Z', 4, __u32)

// set RX_parameter
struct rx_param_op {
    __u32 channel;
    __u64 freq;
} __attribute__((packed));
#define RX_PARAM _IOW('Z', 5, struct rx_param_op)

// read RX data
struct rx_read_op {
    __u32 address; // base address
    __u32 length;  // length in bytes
    __u32 readed;
} __attribute__((packed));
#define RX_READ _IOWR('Z', 6, struct rx_read_op)

// get/set GPIO mask
#define SET_GPIO_MASK _IOW('Z', 7, __u32)
#define GET_GPIO_MASK _IOR('Z', 8, __u32)

// get FPGA Signature
#define GET_SIGNATURE _IOR('Z', 9, __u32)

// The signature byte [23:16] says which status layout the loaded bitstream
// implements: 0x55 ends the status block at the interrupt word, 0x56 appends the
// RX sample clock anchor words read by RX_GET_STAMP. The anchor is part of the HF
// bitstream only -- the 13 channel VHF build has no room for it -- so a reader
// may not assume those words are there. [11:8] and [7:0] stay the waterfall and
// RX channel counts, which the driver sizes its channel arrays from.
#define RX_SIGNATURE_LAYOUT(sig) (((sig) >> 16) & 0xff)
#define RX_SIGNATURE_LAYOUT_ANCHOR 0x56

// _u32 low-bit is the channel, high bits are flag
#define WF_READ_CONTINUES 0x00010000

#define WF_START _IOW('Z', 10, __u32)

// set wf frequency and decimate
struct wf_param_op {
    __u16 channel;
    __u16 decimate;
    __u64 freq;
} __attribute__((packed));
#define WF_PARAM _IOW('Z', 11, struct wf_param_op)

// read wf data oneshot or continues
struct wf_read_op {
    __u16 channel;
    __u32 address; // base address
    __u32 length;  // length in bytes
    __u32 readed;
} __attribute__((packed));
#define WF_READ _IOWR('Z', 12, struct wf_read_op)

#define PPS_START _IOW('Z', 20, __u32)
// read PPS
#define PPS_READ _IOR('Z', 21, __u32)

// RX sample clock anchor: the (ADC clock, frame, word) triple the FPGA latched
// at the most recent PPS edge, plus the counters a reader needs to place the
// samples it has already copied on that grid.
//
//   tick(frame) = lat_tick - delta + (frame - (lat_frames - 1)) * 256 * decimate
//
// lat_frames == 0 means no frame had completed at the edge, so the anchor cannot
// be used. lost != 0 means the DMA FIFO refused RX words, which breaks the
// frame -> buffer position relation as well as the sample stream.
//
// The FPGA counters are 32 bits: live_words wraps in about 4 h and live_tick in
// 35 s, so only differences to a recently read value are meaningful.
struct rx_stamp_op {
    __u64 read_words;  // RX words copied to this file since RX_START
    __u32 seq;         // anchor sequence number, one per PPS edge
    __u32 lat_tick;
    __u32 lat_frames;
    __u32 lat_words;
    __u32 delta;
    __u32 phase;
    __u32 lost;
    __u32 live_tick;
    __u32 live_frames;
    __u32 live_words;
    __u32 write_words; // words written by the DMA (its ring position)
    __u32 lag_words;   // live_words - read_words, i.e. unread samples in the ring
    __u32 unstable;    // the snapshot straddled a PPS edge: retry
} __attribute__((packed));
#define RX_GET_STAMP _IOR('Z', 22, struct rx_stamp_op)

// Mirrors the RX DMA geometry in the kernel driver: DMA_BUFFER_SIZE / 4 words of
// ring, plus the FIFO in front of it and the AXI burst being written. A reader
// that leaves more than all of this unread has had samples overwritten.
#define RX_DMA_RING_WORDS (511 * 1024 / 4)
#define RX_DMA_FIFO_WORDS 128
#define RX_DMA_BURST_WORDS 32

/*-------------------------------------------------------------------------------------------------------------------------------------*/
