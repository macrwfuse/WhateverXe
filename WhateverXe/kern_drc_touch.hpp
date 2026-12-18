//
//  kern_drc_touch.hpp
//  WhateverXe
//
//  Huawei MateBook E 2022 (DRC-WXX) magnetically attached input suite support.
//
//  The magnet keyboard / 5-finger PTP touchpad / touch panel share one USB
//  composite device (12d1:10b8). This module provides:
//
//    1. USB request rewriting that keeps the device's MCU out of the silent
//       state macOS otherwise triggers with SET_FEATURE(DEVICE_REMOTE_WAKEUP).
//    2. A replay of the Linux usbhid + hid-multitouch initialisation
//       sequence (the device only produces reports after that sequence).
//    3. HID report descriptor repair. The IF0 (touch panel) descriptor is
//       rebuilt into a native Absolute Mouse collection so the translated
//       reports are actually described to the system.
//    4. Report translation. IF0 (touch panel) reports are rewritten in place
//       into an absolute mouse report; IF2 (touchpad) reports are forwarded
//       to VoodooInput 1.1.7 as an Apple Magic Trackpad 2.
//
//  Device matching is done on VendorID/ProductID (0x12d1:0x10b8) for HID
//  services and idVendor/idProduct for USB interfaces.
//
//  Copyright © 2026 DRC-WXX Hackintosh project.
//

#ifndef kern_drc_touch_hpp
#define kern_drc_touch_hpp

#include <Headers/kern_patcher.hpp>
#include <Headers/kern_api.hpp>
#include <IOKit/IOService.h>

/**
 *  Huawei magnet input suite (12d1:10b8) touch/touchpad support.
 *
 *  The module registers its own Lilu kext hooks for IOHIDFamily and
 *  IOUSBHostFamily. It is entirely self contained and does not depend on any
 *  GPU or display code, so it can be dropped into any WhateverXe build.
 */
class DRCTouch {
public:
	/**
	 *  Register the kext hooks. Must be called during plugin start.
	 */
	static void init();

	/**
	 *  Whether the module is armed. The hooks are only installed when the
	 *  matching hardware is present.
	 */
	static bool armed();
};

#endif /* kern_drc_touch_hpp */
