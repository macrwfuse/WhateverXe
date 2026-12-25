//
//  kern_drc_touch.hpp
//  WhateverXe
//
//  Huawei MateBook E 2022 (DRC-WXX) magnetically attached input suite support.
//
//  The magnet keyboard / 5-finger PTP touchpad / touch panel share one USB
//  composite device (12d1:10b8). This module owns every IOHIDFamily hook that
//  the device needs:
//
//    1. HID report descriptor repair. The panel descriptor is replaced with a
//       native absolute Mouse collection (or extended with a relative Mouse
//       collection when -wex-drc-panel-relative is set); the trackpad descriptor
//       gets its 255 logical maximum clamped and its mouse collection upgraded
//       to six buttons plus wheel and AC pan.
//    2. Report translation. The panel reports are rewritten in place into an
//       absolute mouse report, the trackpad reports are forwarded to
//       VoodooInput 1.1.7 as an Apple Magic Trackpad 2. With two or more
//       fingers on the panel, the frames are forwarded to a second
//       VoodooInput nub instead, so the panel provides the multi finger
//       gestures of a trackpad.
//    3. Two VoodooInput nubs, one for the trackpad and one for the multi
//       finger gestures of the panel, so the system provides the multi finger
//       gestures.
//
//  The four IOHIDFamily symbols are routed here and nowhere else. Lilu cannot
//  route the same symbol from two modules, the second route would chain the
//  trampoline and hand out a wrong original pointer.
//
//  Copyright © 2026 DRC-WXX Hackintosh project.
//

#ifndef kern_drc_touch_hpp
#define kern_drc_touch_hpp

#include <Headers/kern_patcher.hpp>
#include <Headers/kern_api.hpp>
#include <IOKit/IOService.h>

/**
 *  Huawei magnet input suite (12d1:10b8) touch and touchpad support.
 *
 *  The module is self contained, it only hooks IOHIDFamily, so it can be
 *  dropped into any WhateverXe build.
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

	/**
	 *  Repair a HID report descriptor of the magnet input suite.
	 *
	 *  Two repairs are applied:
	 *
	 *    1. The byte sized vendor fields declare a logical minimum of zero
	 *       and a logical maximum of 255, which the system reads as a
	 *       signed range. The maximum is lowered to 127.
	 *    2. The mouse collection of the precision touchpad is upgraded to
	 *       six buttons plus a vertical wheel and an AC pan.
	 *
	 *  The buffer is modified in place. Returns the number of repairs.
	 *
	 *  This is called from the USB request path, before the HID stack
	 *  parses the descriptor, and again from the descriptor hook.
	 */
	static uint32_t patchDescriptor(uint8_t *buf, size_t len);
};

#endif /* kern_drc_touch_hpp */
