/* SPDX-License-Identifier: MIT */
#ifndef OSRFX2_IOCTL_H
#define OSRFX2_IOCTL_H

#include <linux/ioctl.h>
#include <linux/types.h>

#define OSRFX2_GET_SWITCHES   _IOR('X', 0x00, __u8)
#define OSRFX2_GET_BARGRAPH   _IOR('X', 0x01, __u8)
#define OSRFX2_SET_BARGRAPH   _IOW('X', 0x02, __u8)
#define OSRFX2_GET_SEVEN_SEG  _IOR('X', 0x03, __u8)
#define OSRFX2_SET_SEVEN_SEG  _IOW('X', 0x04, __u8)
#define OSRFX2_WAIT_SWITCH_EVENT _IOR('X', 0x05, __u8)

#endif
