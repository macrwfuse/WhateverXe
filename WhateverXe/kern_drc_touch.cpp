//
//  kern_drc_touch.cpp
//  WhateverXe
//
//  Huawei MateBook E 2022 (DRC-WXX) magnetically attached input suite.
//
//  The magnet keyboard, the five finger precision touchpad and the touch
//  panel share one USB composite device (12d1:10b8). This module owns every
//  IOHIDFamily hook the device needs.
//
//  See kern_drc_touch.hpp for the module overview.
//
//  Copyright © 2026 DRC-WXX Hackintosh project.
//

#include "kern_drc_touch.hpp"
#include "kern_drc_touch_gesture.hpp"
#include <Headers/kern_util.hpp>
#include <Headers/kern_api.hpp>
#include <Headers/kern_iokit.hpp>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IOService.h>
// IOService::getPlatform() returns an IOPlatformExpert. The full class
// definition is needed to attach a nub to it, the forward declaration in
// IOService.h is not enough.
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/graphics/IOGraphicsTypes.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <pexpert/pexpert.h>
#include <libkern/c++/OSSerialize.h>
#include <libkern/c++/OSString.h>
#include <mach/clock.h>
#include <libkern/libkern.h>
#include <string.h>

// Device identifiers of the magnet keyboard / touchpad / touch panel combo.
#define DRC_TOUCH_VID 0x12d1
#define DRC_TOUCH_PID 0x10b8

// Report identifier of the raw touch panel report.
#define DRC_TOUCH_RID_RAW 0x01

// Report identifier of the native absolute mouse collection that replaces the
// panel descriptor. The panel's original descriptor uses 0x0E for a vendor
// collection, which is removed when the descriptor is replaced.
#define DRC_TOUCH_RID_ABS_MOUSE 0x0E

// Report identifier of the raw precision touchpad report.
#define DRC_TOUCH_RID_PAD 0x07

// Report identifier of the fallback relative mouse report of the touchpad.
#define DRC_TOUCH_RID_FALLBACK 0x0C

// Logical maximums of the touch panel.
#define DRC_TOUCH_MAX_X 25600
#define DRC_TOUCH_MAX_Y 16000

// Number of panel units per pixel.
//
// The panel reports a 25600 x 16000 grid, the display is 2560 x 1600 pixels,
// so ten units of the panel are one pixel of the pointer.
#define DRC_TOUCH_UNITS_PER_PIXEL 10

// Logical maximums of the precision touchpad.
#define DRC_PAD_MAX_X 1480
#define DRC_PAD_MAX_Y 800

// Number of touchpad reports that are held back before the relative mouse
// fallback takes over. VoodooInput attaches to the nub shortly after it is
// published, a second mouse must not appear next to the trackpad.
#define DRC_PAD_FALLBACK_AFTER 100

// The contact flags of a panel or touchpad contact.
//
// The two interfaces order the two flag bits differently, so the bit that
// carries the tip switch is not the same on both of them.
//
//   panel    09 42 09 47   bit 0 tip switch, bit 1 contact id valid
//   touchpad 09 47 09 42   bit 0 contact id valid, bit 1 tip switch
//
// A contact that touches the surface sets the tip switch, the panel uses
// bit 0 for it and the touchpad uses bit 1.
#define DRC_PANEL_TIP 0x01
#define DRC_PAD_TIP 0x02

// Diagnostic counters, published in the IORegistry root.
// [0]=hidHooked [1]=parseCalls [2]=descriptorRebuilt [3]=descriptorLen
// [4]=rebuiltLen [5]=mouseReportID [6]=touchReports [7]=touchConverted
// [8]=lastTouchX [9]=lastTouchY [10]=lastContactCount [11]=lastSlotFlags
// [12]=releaseEvents [13]=scrollEvents [14]=tapEvents [15]=panelReportBits
// [16]=panelParseHits [17]=padParseHits [18]=vidRejected [19]=panelReportsSeen
// [20]=lastContactCountByte [21]=firstSlotFlags [22]=secondSlotFlags
// [23]=coordClamped [24]=foreignRejected [25]=panelDeviceSeen
// [26]=lastDeltaX [27]=lastDeltaY [28]=lastButton [29]=tracking
// [30]=primaryUsage [31]=primaryUsagePage
// [32]=panelMt2Gestures [33]=panelMt2Events [34]=panelMt2NubState
// [35]=panelMt2LastContacts
static uint32_t drcTouchDiag[36] {};

// Raw bytes of the most recent touch panel report, for offline inspection.
static uint32_t drcTouchRaw[32] {};

// Diagnostic counters of the precision touchpad bridge.
// [0]=padReports [1]=voodooEvents [2]=nubPublished [3]=nubClient
// [4]=fallbackReports [5]=lastPadLen [6]=lastPadButtons [7]=lastPadContacts
static uint32_t drcPadDiag[8] {};

// Raw bytes of the most recent precision touchpad report.
static uint32_t drcPadRaw[32] {};

static mach_vm_address_t drcOrgParseReportDesc = 0;
static mach_vm_address_t drcOrgHandleRepTime = 0;
static mach_vm_address_t drcOrgHandleRepAsync = 0;
static mach_vm_address_t drcOrgIfaceHandleRep = 0;

static bool drcTouchArmed = false;

// Boot argument to disable the touch panel translation entirely, useful to
// isolate a problem with the panel path.
//   -wex-no-panel  never translate the panel reports
static bool drcPanelDisabled = false;

// Boot argument to keep the old relative mouse behaviour of the touch panel.
//   -wex-drc-panel-relative  use the relative mouse fallback
static bool drcPanelRelative = false;

// Boot argument to disable the multi finger gesture bridge of the touch
// panel. The panel then behaves like in 0.8.11: two contacts scroll through
// the mouse wheel of the absolute mouse.
//   -wex-drc-panel-no-mt2  no VoodooInput gestures from the touch panel
static bool drcPanelNoMt2 = false;

// The report id that carries the synthesised absolute mouse report.
static uint8_t drcTouchMouseRID = 0;

// The HID services of the touch panel.
//
// The magnet keyboard shares the vendor and product identifiers with the
// touch panel, so the identifiers alone do not tell the two apart. The
// services whose report descriptor was rebuilt are remembered, and only the
// reports of those services are translated.
//
// The services are recorded while the report descriptor is parsed, before any
// report arrives. They are retained: the module lives for the whole boot and
// never releases them, so a recorded address cannot be recycled by a different
// service and mistaken for the panel or the touchpad. This lets the report hot
// path identify a device by pointer comparison alone, with no property lookup.
//
// The panel publishes more than one service that carries the descriptor, so
// a small list is kept.
static constexpr size_t kDRCTouchDeviceMax = 4;
static IOService *drcTouchPanelDevices[kDRCTouchDeviceMax] {};
static size_t drcTouchPanelDeviceCount = 0;

// The HID service of the precision touchpad, tracked the same way.
static IOService *drcTouchPadDevice = nullptr;

// One-shot record of the last touchpad report consumed by VoodooInput. The
// device hook and the interface hook see the same report; after the first hook
// consumed it the second must not forward it again.
struct DRCConsumedReport {
	IOMemoryDescriptor *report;
	uint64_t ts;
	size_t len;
};
static DRCConsumedReport drcLastConsumedPad {nullptr, 0, 0};

// One-shot record of the last touch panel report translated in absolute mode.
// A frame that needs no mouse event is not rewritten and keeps report id 1, so
// the interface hook would otherwise see it again and advance the gesture
// state a second time.
static DRCConsumedReport drcLastTranslatedTouch {nullptr, 0, 0};

// Remember a service whose report descriptor was rebuilt. The reference is
// kept for the lifetime of the module.
static void drcRememberDevice(IOService **list, size_t &count, IOService *svc) {
	if (!svc)
		return;
	for (size_t i = 0; i < count; ++i)
		if (list[i] == svc)
			return;
	if (count < kDRCTouchDeviceMax) {
		svc->retain();
		list[count++] = svc;
	}
}

enum DRCCachedRole { kDRCRoleNone = 0, kDRCRolePanel, kDRCRolePad };

// Identify a report source by pointer comparison against the services that
// were recorded during descriptor parsing. This is the identity guard on the
// report hot path: no getProperty, no property-table lock. The direct compare
// handles the device-level hooks without touching the registry; the parent
// walk handles the interface-level hook, whose object is a child of the
// service that carried the descriptor.
static DRCCachedRole drcCachedRole(void *obj) {
	if (!obj)
		return kDRCRoleNone;
	auto svc = static_cast<IOService *>(obj);
	// Fast path: the report arrived at a recorded service itself.
	for (size_t i = 0; i < drcTouchPanelDeviceCount; ++i)
		if (svc == drcTouchPanelDevices[i])
			return kDRCRolePanel;
	if (svc == drcTouchPadDevice)
		return kDRCRolePad;
	// Reports also arrive at the individual interface services, which are
	// children of the service whose descriptor was rebuilt.
	for (int depth = 0; depth < 4; ++depth) {
		svc = OSDynamicCast(IOService, svc->getParentEntry(gIOServicePlane));
		if (!svc)
			break;
		for (size_t i = 0; i < drcTouchPanelDeviceCount; ++i)
			if (svc == drcTouchPanelDevices[i])
				return kDRCRolePanel;
		if (svc == drcTouchPadDevice)
			return kDRCRolePad;
	}
	return kDRCRoleNone;
}

// Touch panel gesture state.
//
// The panel reports absolute positions, the mouse reports displacement. The
// state below keeps the last position of the tracked contact, so the next
// frame can carry the difference.
//
// The button is pressed when a contact starts and released when it ends. A
// contact that follows a scroll does not press the button.
static int drcTouchPrevCount = 0;
static bool drcTouchTracking = false;
static bool drcTouchButtonDown = false;
static bool drcTouchSuppressClick = false;
static uint16_t drcTouchLastX = 0;
static uint16_t drcTouchLastY = 0;
static int drcTouchPrevX = 0;
static int drcTouchPrevY = 0;
static int drcTouchAccumX = 0;
static int drcTouchAccumY = 0;
static int drcTouchPrevCx = 0;
static int drcTouchPrevCy = 0;
static int drcTouchScrollAccX = 0;
static int drcTouchScrollAccY = 0;
// Absolute mode: a single contact after a two finger scroll must not click.
static bool drcTouchWasMulti = false;

static inline int8_t drcClampI8(int v) {
	return static_cast<int8_t>(v < -127 ? -127 : (v > 127 ? 127 : v));
}

// The monotonic uptime of the system, the timestamp of the VoodooInput
// events.
static uint64_t drcUptime() {
	uint64_t t = 0;
	clock_get_uptime(&t);
	return t;
}

// Clamp a displacement to the signed 16 bit range of the mouse axes.
static inline int16_t drcClampI16(int v) {
	return static_cast<int16_t>(v < -32768 ? -32768 : (v > 32767 ? 32767 : v));
}

// Turn the displacement of the panel into the displacement of the pointer.
//
// The panel reports positions on a 25600 x 16000 grid, the display is
// 2560 x 1600 pixels, so ten units of the panel are one pixel.
//
// The remainder of the division is kept in the accumulator, so a slow
// movement is not lost. A movement of more than a tenth of the panel is a
// jump and not a movement, it is discarded.
struct DRCPanelDelta {
	int dx {0};
	int dy {0};
	bool moved {false};
};

static DRCPanelDelta drcPanelDisplacement(int x, int y, int &accumX, int &accumY,
	int &prevX, int &prevY, bool tracking) {
	DRCPanelDelta delta;
	if (!tracking) {
		// The first frame of a contact anchors the pointer. The pointer does
		// not jump to the position of the finger.
		prevX = x;
		prevY = y;
		return delta;
	}
	const int ddx = x - prevX;
	const int ddy = y - prevY;
	prevX = x;
	prevY = y;
	// A jump of more than a tenth of the panel is not a movement.
	if (ddx <= -2560 || ddx >= 2560 || ddy <= -1600 || ddy >= 1600)
		return delta;
	accumX += ddx;
	accumY += ddy;
	const int px = accumX / DRC_TOUCH_UNITS_PER_PIXEL;
	const int py = accumY / DRC_TOUCH_UNITS_PER_PIXEL;
	if (px == 0 && py == 0)
		return delta;
	accumX -= px * DRC_TOUCH_UNITS_PER_PIXEL;
	accumY -= py * DRC_TOUCH_UNITS_PER_PIXEL;
	delta.dx = px;
	delta.dy = py;
	delta.moved = true;
	return delta;
}

// Whether the object publishes the magnet input suite identifiers.
//
// The HID service publishes the identifiers as VendorID and ProductID, the
// USB interface publishes them as idVendor and idProduct. Both paths carry
// reports, so both are matched.
//
// The result is tri state. The identifiers are not published while the HID
// stack parses the report descriptor, so the absence of the properties is
// not a rejection, it only means that the object cannot be identified yet.
//
//   1  the object carries the identifiers of the magnet input suite
//   0  the object carries identifiers of another device
//  -1  the object does not publish any identifier
static int drcTouchVendorMatch(void *obj) {
	if (!obj)
		return -1;
	auto svc = static_cast<IOService *>(obj);
	auto vid = OSDynamicCast(OSNumber, svc->getProperty("VendorID"));
	auto pid = OSDynamicCast(OSNumber, svc->getProperty("ProductID"));
	if (vid && pid) {
		if (vid->unsigned32BitValue() == DRC_TOUCH_VID &&
		    pid->unsigned32BitValue() == DRC_TOUCH_PID)
			return 1;
		return 0;
	}
	auto uvid = OSDynamicCast(OSNumber, svc->getProperty("idVendor"));
	auto upid = OSDynamicCast(OSNumber, svc->getProperty("idProduct"));
	if (uvid && upid) {
		if (uvid->unsigned32BitValue() == DRC_TOUCH_VID &&
		    upid->unsigned32BitValue() == DRC_TOUCH_PID)
			return 1;
		return 0;
	}
	return -1;
}

// Read the primary usage of a service.
//
// The system binds a HID device by the usage of its first top level
// collection and publishes the result as PrimaryUsage and PrimaryUsagePage.
// The property is filled in after the descriptor was parsed, so it is only
// meaningful once reports arrive.
//
// The values are published for the diagnostics, they show whether the device
// was claimed as a mouse.
static void drcRecordPrimaryUsage(void *obj) {
	if (!obj)
		return;
	auto svc = static_cast<IOService *>(obj);
	if (auto n = OSDynamicCast(OSNumber, svc->getProperty("PrimaryUsage")))
		drcTouchDiag[30] = n->unsigned32BitValue();
	if (auto n = OSDynamicCast(OSNumber, svc->getProperty("PrimaryUsagePage")))
		drcTouchDiag[31] = n->unsigned32BitValue();
}

// Whether the object belongs to the magnet input suite.
//
// A device of another vendor is rejected. A device that does not publish any
// identifier is accepted, because the report descriptor itself identifies
// the panel and the touchpad of the magnet input suite, and the identifiers
// are not published yet while the descriptor is parsed.
static bool drcIsTouchHIDService(void *obj) {
	return drcTouchVendorMatch(obj) != 0;
}

#pragma mark - HID report descriptor handling

// A single HID report descriptor item.
//
// Item prefix byte: bits 0-1 size, bits 2-3 type (0=Main, 1=Global,
// 2=Local), bits 4-7 tag. Main items use the tags 8=Input, 9=Output,
// 10=Collection, 11=Feature, 12=End Collection.
struct DRCItem {
	uint8_t type;
	uint8_t tag;
	uint32_t value;
	size_t offset;
	size_t length;
};

static size_t drcItemValueSize(uint8_t prefix) {
	switch (prefix & 3) {
		case 0: return 0;
		case 1: return 1;
		case 2: return 2;
		default: return 4;
	}
}

// Parse one descriptor item at off. Returns false when off is out of range.
static bool drcParseItem(const uint8_t *buf, size_t len, size_t off, DRCItem &item) {
	if (off >= len)
		return false;
	const uint8_t b = buf[off];
	if (b == 0xFE) { // long item
		if (off + 1 >= len)
			return false;
		const size_t dataSize = buf[off + 1];
		item.type = 0xFF;
		item.tag = 0;
		item.value = 0;
		item.offset = off;
		item.length = off + 2 + dataSize <= len ? 2 + dataSize : (len - off);
		return true;
	}
	const size_t size = drcItemValueSize(b);
	if (off + 1 + size > len)
		return false;
	item.type = static_cast<uint8_t>((b >> 2) & 3);
	item.tag = static_cast<uint8_t>(b >> 4);
	item.value = 0;
	for (size_t k = 0; k < size; ++k)
		item.value |= static_cast<uint32_t>(buf[off + 1 + k]) << (8 * k);
	item.offset = off;
	item.length = 1 + size;
	return true;
}

// Result of the descriptor survey.
struct DRCPanelInfo {
	uint32_t reportBits {0}; // input report size of the panel in bits
	bool hasMaxX {false};
	bool hasMaxY {false};
	bool found {false};
};

// Survey a report descriptor and detect the touch panel.
//
// The panel is recognised by its logical ranges, 25600 x 16000, which are
// unique to the digitizer. The descriptor size and the byte offsets differ
// between firmware revisions, so nothing is matched by a fixed offset.
//
// The survey is keyed on the report id, not on the collection nesting. The
// descriptor of the panel opens more collections than it closes, so a
// nesting counter would lose the end of the digitizer.
//
// The report size is the sum of all input items of the report id, the
// collection the digitizer lives in does not matter. The sum stops at the
// next report id, so the following feature report is not counted.
//
// Only the input report size of the panel is collected, the descriptor
// itself is left untouched.
static DRCPanelInfo drcSurveyDescriptor(const uint8_t *buf, size_t len) {
	DRCPanelInfo info;
	size_t i = 0;
	size_t pendingUsagePage = 0;
	bool pendingUsagePageValid = false;
	bool panelFound = false;
	size_t reportSize = 0;
	size_t reportCount = 0;
	uint32_t panelBits = 0;

	// The report id of the panel is the one that carries the digitizer
	// ranges. It is found by the usage page of the collection.
	bool panelRIDValid = false;

	while (i < len) {
		DRCItem item;
		if (!drcParseItem(buf, len, i, item))
			break;
		if (item.type == 0xFF) { // long item
			i += item.length;
			continue;
		}
		if (item.type == 1) { // Global
			switch (item.tag) {
				case 0: // Usage Page
					pendingUsagePage = item.value;
					pendingUsagePageValid = true;
					break;
				case 7: // Report Size
					reportSize = item.value;
					break;
				case 9: // Report Count
					reportCount = item.value;
					break;
				case 8: // Report ID
					if (panelRIDValid) {
						// The panel report is closed, the following
						// report belongs to another collection.
						panelFound = false;
					} else if (pendingUsagePageValid && pendingUsagePage == 0x0D) {
						// The digitizer collection of the panel, it
						// carries the raw touch report id.
						panelRIDValid = true;
						panelFound = true;
						info.hasMaxX = false;
						info.hasMaxY = false;
						panelBits = 0;
					}
					break;
				case 2: // Logical Maximum
					if (panelFound) {
						if (item.value == DRC_TOUCH_MAX_X)
							info.hasMaxX = true;
						else if (item.value == DRC_TOUCH_MAX_Y)
							info.hasMaxY = true;
					}
					break;
				default:
					break;
			}
		} else if (item.type == 0 && item.tag == 8) { // Input
			if (panelFound)
				panelBits += static_cast<uint32_t>(reportSize * reportCount);
		}
		i += item.length;
	}

	info.reportBits = panelBits;
	info.found = info.hasMaxX && info.hasMaxY;
	return info;
}

// Sum the input bits of a descriptor, whatever collection they live in.
//
// Used to measure the appended mouse collection, which is described on its
// own after the panel descriptor.
static uint32_t drcInputBits(const uint8_t *buf, size_t len) {
	size_t i = 0;
	size_t reportSize = 0;
	size_t reportCount = 0;
	uint32_t bits = 0;

	while (i < len) {
		DRCItem item;
		if (!drcParseItem(buf, len, i, item))
			break;
		if (item.type == 0xFF) { // long item
			i += item.length;
			continue;
		}
		if (item.type == 1) {
			if (item.tag == 7)
				reportSize = item.value;
			else if (item.tag == 9)
				reportCount = item.value;
		} else if (item.type == 0 && item.tag == 8) {
			bits += static_cast<uint32_t>(reportSize * reportCount);
		}
		i += item.length;
	}
	return bits;
}

// Collect every report id used by the descriptor.
static void drcCollectReportIds(const uint8_t *buf, size_t len, size_t *ids, size_t &count, size_t cap) {
	size_t i = 0;
	count = 0;
	while (i < len) {
		DRCItem item;
		if (!drcParseItem(buf, len, i, item))
			break;
		if (item.type == 0xFF) {
			i += item.length;
			continue;
		}
		if (item.type == 1 && item.tag == 8 && count < cap)
			ids[count++] = item.value;
		i += item.length;
	}
}

// Pick a report id that the device does not use yet.
static uint8_t drcPickMouseReportID(const uint8_t *buf, size_t len) {
	size_t ids[64] {};
	size_t count = 0;
	drcCollectReportIds(buf, len, ids, count, sizeof(ids) / sizeof(ids[0]));
	for (uint8_t cand = 0x0D; cand < 0x40; ++cand) {
		bool used = false;
		for (size_t k = 0; k < count; ++k)
			if (ids[k] == cand)
				used = true;
		if (!used)
			return cand;
	}
	return 0x0D;
}

// Build the relative mouse collection.
//
// The report id is the one chosen by drcPickMouseReportID and the report
// length matches the raw panel report, so a rewritten frame is accepted by
// the system without any length mismatch. The payload layout is:
//
//   byte 0  report id
//   byte 1  buttons (bit 0 = left)
//   byte 2  X low, byte 3 X high
//   byte 4  Y low, byte 5 Y high
//   byte 6  wheel
//   byte 7  AC pan
//   bytes 8.. constant padding
//
// The axes are relative. The panel reports absolute positions on a
// 25600 x 16000 grid, but a pointer is driven by displacement. A mouse
// collection with absolute axes is accepted by the system and produces no
// movement at all, so the frames would arrive and the pointer would stay
// still. The displacement is computed from the panel grid and written as a
// signed delta.
//
// The collection opens with the Generic Desktop usage page and the Mouse
// usage, so it becomes the primary collection of the device.
//
// The padding is declared inside the collection. A padding item outside of
// any collection would not belong to the mouse report, so the report would
// be shorter than the frame that is sent.
static size_t drcBuildMouseCollection(uint8_t *out, size_t cap, uint8_t rid, size_t payloadLen) {
	static constexpr uint8_t kHead[] {
		0x05, 0x01, // Usage Page (Generic Desktop)
		0x09, 0x02, // Usage (Mouse)
		0xA1, 0x01, // Collection (Application)
	};
	static constexpr uint8_t kBody[] {
		0x85, 0x00, // Report ID, patched below
		0x09, 0x01, 0xA1, 0x00, // Usage (Pointer), Collection (Physical)
		0x05, 0x09, 0x19, 0x01, 0x29, 0x03, // Usage Page (Button), Min 1, Max 3
		0x15, 0x00, 0x25, 0x01, // Logical Min 0, Logical Max 1
		0x75, 0x01, 0x95, 0x03, 0x81, 0x02, // 3 bit buttons
		0x95, 0x05, 0x81, 0x01, // 5 bit padding
		0x05, 0x01, // Usage Page (Generic Desktop)
		0x16, 0x00, 0x80, // Logical Min -32768
		0x26, 0xFF, 0x7F, // Logical Max 32767
		0x75, 0x10, 0x95, 0x01, 0x09, 0x30, 0x81, 0x06, // X, 16 bit relative
		0x09, 0x31, 0x81, 0x06, // Y, 16 bit relative
		0x09, 0x38, // Usage (Wheel)
		0x15, 0x81, 0x25, 0x7F, // Logical Min -127, Logical Max 127
		0x75, 0x08, 0x95, 0x01, 0x81, 0x06, // Wheel, 8 bit relative
		0x05, 0x0C, 0x0A, 0x38, 0x02, 0x81, 0x06, // Consumer, AC pan
	};
	// The fixed part occupies seven payload bytes, the rest is padding.
	const size_t used = 7;
	if (payloadLen < used)
		return 0;
	const size_t pad = payloadLen - used;
	// The padding item is six bytes long, it needs a report size, a report
	// count and the input item itself. The two end collection items close the
	// physical and the application collection.
	size_t need = sizeof(kHead) + sizeof(kBody) + 2;
	if (pad > 0)
		need += 6; // Report Size, Report Count, Input and the padding byte
	if (need > cap)
		return 0;

	size_t n = 0;
	memcpy(out + n, kHead, sizeof(kHead));
	n += sizeof(kHead);
	memcpy(out + n, kBody, sizeof(kBody));
	n += sizeof(kBody);
	out[7] = rid; // the report id byte inside kBody
	if (pad > 0) {
		out[n++] = 0x75; // Report Size
		out[n++] = 0x08;
		out[n++] = 0x95; // Report Count
		out[n++] = static_cast<uint8_t>(pad);
		out[n++] = 0x81; // Input, constant
		out[n++] = 0x01;
	}
	// The two end collection items close the physical and the application
	// collection. The padding sits inside the physical collection, so the
	// end collections come last.
	out[n++] = 0xC0; // End Collection (Physical)
	out[n++] = 0xC0; // End Collection (Application)
	return n;
}

// Extend a touch panel report descriptor with an absolute mouse collection.
//
// The mouse collection is placed in front of the descriptor, so it becomes
// the primary collection of the device.
//
// The order matters. The system binds a HID device by its primary usage,
// which is the usage of the first top level collection. The panel declares
// itself as Digitizer, Touch Screen, and the system has no driver for a
// touch screen, so a mouse collection that is appended behind the digitizer
// is never claimed and the synthesised reports are dropped.
//
// The digitizer collection and the trailing vendor collection are kept, so
// the feature report of the panel stays available. The mouse report is 248
// bits, the same length as the digitizer report, so a rewritten frame is
// accepted without a length mismatch.
//
// The original digitizer collection is located by its usage page and its
// logical ranges, so a firmware revision with a different descriptor size is
// handled as well.
static bool drcRebuildTouchDescriptor(uint8_t *buf, size_t len, size_t &outLen) {
	if (!buf || len < 16)
		return false;

	const auto info = drcSurveyDescriptor(buf, len);
	if (!info.found)
		return false;
	// The digitizer ranges are the only reliable signature of the panel.
	if (!info.hasMaxX || !info.hasMaxY)
		return false;

	// The panel input report is 248 bits, 31 bytes. The frame on the wire
	// carries one leading report id byte, so the frame is 32 bytes.
	size_t payloadLen = (info.reportBits + 7) / 8;
	if (payloadLen < 7) {
		// Fall back to the known geometry of the raw report.
		payloadLen = 31;
	}

	const uint8_t rid = drcPickMouseReportID(buf, len);
	uint8_t mouse[96] {};
	const size_t mouseLen = drcBuildMouseCollection(mouse, sizeof(mouse), rid, payloadLen);
	if (mouseLen == 0)
		return false;
	if (len + mouseLen > 2048)
		return false;

	// The mouse collection goes in front, the original descriptor follows.
	// The buffer is written from the back, so the original bytes survive the
	// move.
	memmove(buf + mouseLen, buf, len);
	memcpy(buf, mouse, mouseLen);
	outLen = len + mouseLen;
	drcTouchMouseRID = rid;
	drcTouchDiag[15] = info.reportBits;
	return true;
}

// Whether a descriptor is the one of the touch panel.
//
// The magnet input suite is a composite device. Its touch panel interface
// declares a Windows Touch Screen digitizer, and its precision touchpad
// interface declares a touch pad. Both interfaces belong to the same vendor
// and product, so the vendor identifiers alone do not tell them apart.
//
// The panel descriptor starts with the digitizer signature:
//
//   05 0D  Usage Page (Digitizer)
//   09 04  Usage (Touch Screen)
//   A1 01  Collection (Application)
//
// The touchpad descriptor starts with 05 01 09 06 (Generic Desktop, Touch
// Pad) and is never mistaken for the panel.
static bool drcIsPanelDescriptor(const uint8_t *buf, size_t len) {
	return buf && len >= 6 &&
	       buf[0] == 0x05 && buf[1] == 0x0D &&
	       buf[2] == 0x09 && buf[3] == 0x04 &&
	       buf[4] == 0xA1 && buf[5] == 0x01;
}

// Replace the touch panel report descriptor with a native absolute mouse.
//
// The panel's original descriptor declares a Windows Touch Screen digitizer
// followed by a vendor collection. The system has no driver for a touch
// screen, so a descriptor that keeps it as its primary collection never gets
// claimed. Replacing the whole descriptor with a clean mouse collection makes
// the device a native absolute pointer:
//
//   byte 0  report id (0x0E)
//   byte 1  buttons (bit 0 = left)
//   byte 2  X low,  byte 3 X high  (0 .. 25600, absolute)
//   byte 4  Y low,  byte 5 Y high  (0 .. 16000, absolute)
//   byte 6  wheel (relative)
//   byte 7  AC pan (relative)
//
// A single contact reports its absolute position and presses the left button,
// so the pointer moves to the finger and a tap clicks there. Two contacts
// report the centre of the pair and produce wheel and pan from the movement
// of the centre without pressing the button.
//
// The descriptor is 75 bytes, shorter than the 364 byte original, so it fits
// in the caller's buffer without moving any data.
//
// Only the descriptor of the touch panel is replaced. The touchpad interface
// of the same composite device carries its own descriptor, and replacing it
// as well would take away its pointer, its wheel and its gesture collection.
static bool drcBuildAbsMouseDescriptor(uint8_t *buf, size_t cap, size_t &outLen) {
	static constexpr uint8_t kIf0AbsMouse[75] {
		0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, // Usage Page (GD), Usage (Mouse), Collection (Application)
		0x85, DRC_TOUCH_RID_ABS_MOUSE,      // Report ID (0x0E)
		0x09, 0x01, 0xA1, 0x00,             // Usage (Pointer), Collection (Physical)
		0x05, 0x09, 0x19, 0x01, 0x29, 0x03, // Usage Page (Button), Min 1, Max 3
		0x15, 0x00, 0x25, 0x01,             // Logical Min 0, Max 1
		0x75, 0x01, 0x95, 0x03, 0x81, 0x02, // 3 x 1 bit buttons
		0x95, 0x05, 0x81, 0x01,             // 5 bit padding
		0x05, 0x01,                         // Usage Page (Generic Desktop)
		0x15, 0x00, 0x26, 0x00, 0x64,       // Logical Min 0, Max 25600
		0x75, 0x10, 0x95, 0x01, 0x09, 0x30, 0x81, 0x02, // X, 16 bit absolute
		0x26, 0x80, 0x3E, 0x09, 0x31, 0x81, 0x02,       // Y, Logical Max 16000, 16 bit absolute
		0x09, 0x38,                         // Usage (Wheel)
		0x15, 0x81, 0x25, 0x7F,             // Logical Min -127, Max 127
		0x75, 0x08, 0x95, 0x01, 0x81, 0x06, // Wheel, 8 bit relative
		0x05, 0x0C, 0x0A, 0x38, 0x02, 0x81, 0x06, // Consumer, AC Pan, 8 bit relative
		0xC0, 0xC0                          // End Collection, End Collection
	};
	if (!buf || cap < sizeof(kIf0AbsMouse))
		return false;
	if (!drcIsPanelDescriptor(buf, cap))
		return false;
	memcpy(buf, kIf0AbsMouse, sizeof(kIf0AbsMouse));
	outLen = sizeof(kIf0AbsMouse);
	drcTouchMouseRID = DRC_TOUCH_RID_ABS_MOUSE;
	drcTouchDiag[15] = 56; // the absolute mouse report is 7 payload bytes
	return true;
}

// Clamp the invalid 255 logical maximum of a HID report descriptor.
//
// The magnet input suite declares byte sized vendor fields with a logical
// minimum of zero and a logical maximum of 255. The system reads such a
// field as a signed range and misinterprets the report, so the maximum is
// lowered to 127.
//
// The pattern is the pair of a logical minimum of zero and a logical maximum
// of 255. The value byte follows the two byte prefix of the maximum, so the
// repair is a single byte change and the descriptor keeps its length.
//
//   15 00    Logical Minimum (0)
//   25 FF    Logical Maximum (255)  ->  25 7F
static uint32_t drcPatchLogicalMax(uint8_t *buf, size_t len) {
	if (!buf || len < 4)
		return 0;

	uint32_t repairs = 0;
	for (size_t i = 0; i + 3 < len; ++i) {
		if (buf[i] != 0x15 || buf[i + 1] != 0x00)
			continue;
		if (buf[i + 2] != 0x25 || buf[i + 3] != 0xFF)
			continue;
		buf[i + 3] = 0x7F;
		++repairs;
	}
	return repairs;
}

// Upgrade the mouse collection of the precision touchpad descriptor.
//
// The touchpad declares a four button mouse without wheel and without
// horizontal scroll. The collection is replaced with a six button mouse that
// carries a vertical wheel and an AC pan, so the system provides the
// scrolling behaviour of a real trackpad.
//
// The report descriptor of the touchpad is 679 bytes long and the mouse
// collection starts at offset 126.
static uint32_t drcPatchTrackpadMouse(uint8_t *buf, size_t len) {
	if (!buf || len != 679)
		return 0;
	if (!(buf[126] == 0x05 && buf[127] == 0x01 && buf[128] == 0x09 && buf[129] == 0x02 &&
	      buf[130] == 0xA1 && buf[131] == 0x01 && buf[132] == 0x85 && buf[133] == 0x0C))
		return 0;

	static constexpr uint8_t kRid0cPatch[62] {
		0x05, 0x01, 0x09, 0x02, 0xA1, 0x01,       // UsagePage(GD), Usage(Mouse), Coll(App)
		0x85, 0x0C,                               // ReportID(0x0C)
		0x09, 0x01, 0xA1, 0x00,                   // Usage(Pointer), Coll(Phys)
		0x05, 0x09, 0x19, 0x01, 0x29, 0x05,       // UsagePage(Button), Min(1), Max(5)
		0x15, 0x00, 0x25, 0x01,                   // LogMin(0), LogMax(1)
		0x75, 0x01, 0x95, 0x05, 0x81, 0x02,       // 5x1b Data,Var,Abs (Buttons)
		0x95, 0x03, 0x81, 0x01,                   // 3x1b Const (Pad)
		0x05, 0x01,                               // UsagePage(GD)
		0x09, 0x30, 0x09, 0x31, 0x09, 0x38,       // Usage(X), Usage(Y), Usage(Wheel)
		0x16, 0x81, 0xFF, 0x25, 0x7F,             // LogMin(-127), LogMax(127)
		0x75, 0x08, 0x95, 0x03, 0x81, 0x06,       // 3x8b Data,Var,Rel (dx, dy, wheel)
		0x05, 0x0C, 0x0A, 0x38, 0x02,             // UsagePage(Consumer), Usage(AC Pan)
		0x95, 0x01, 0x81, 0x06,                   // 1x8b Data,Var,Rel (ac_pan)
		0xC0, 0xC0                                // EndColl, EndColl
	};
	memcpy(buf + 126, kRid0cPatch, sizeof(kRid0cPatch));
	return 1;
}

// Repair a descriptor of the magnet input suite.
//
// Both repairs are applied in place, the descriptor keeps its length.
uint32_t DRCTouch::patchDescriptor(uint8_t *buf, size_t len) {
	uint32_t repairs = drcPatchLogicalMax(buf, len);
	repairs += drcPatchTrackpadMouse(buf, len);
	return repairs;
}

static IOReturn drcWrapParseReportDesc(void *dev, IOMemoryDescriptor *report, uint32_t options) {
	__atomic_fetch_add(&drcTouchDiag[1], 1, __ATOMIC_RELAXED);

	if (report && dev && drcIsTouchHIDService(dev)) {
		const auto len = report->getLength();
		if (len >= 16 && len <= 2048) {
			// The descriptor buffer is static storage, the kernel stack budget
			// of this project does not allow a two kilobyte frame.
			static uint8_t tmp[2048];
			if (report->readBytes(0, tmp, len) == len) {
				drcTouchDiag[3] = static_cast<uint32_t>(len);

				// The vendor fields of both interfaces carry a broken
				// logical maximum, repair it before the system parses it.
				drcPatchLogicalMax(tmp, len);
				// The touchpad mouse collection is upgraded in place.
				if (drcPatchTrackpadMouse(tmp, len)) {
					__atomic_fetch_add(&drcTouchDiag[17], 1, __ATOMIC_RELAXED);
					// Remember the service of the touchpad, so the reports
					// of the panel are not read as touchpad reports. It is
					// retained so the cached pointer cannot go stale.
					if (!drcTouchPadDevice) {
						drcTouchPadDevice = static_cast<IOService *>(dev);
						drcTouchPadDevice->retain();
					}
				}

				size_t newLen = len;
				// The default replaces the panel descriptor with a clean native
				// absolute mouse collection. The boot argument keeps the old
				// relative mouse fallback, which prepends to the original
				// descriptor instead.
				const bool rebuilt = drcPanelRelative
					? drcRebuildTouchDescriptor(tmp, len, newLen)
					: drcBuildAbsMouseDescriptor(tmp, len, newLen);
				if (rebuilt) {
					drcTouchDiag[2] = 1;
					drcTouchDiag[4] = static_cast<uint32_t>(newLen);
					drcTouchDiag[5] = drcTouchMouseRID;
					__atomic_fetch_add(&drcTouchDiag[16], 1, __ATOMIC_RELAXED);
					// Remember the service, so the reports of the panel are
					// told apart from the reports of the magnet keyboard,
					// which shares the vendor and product identifiers.
					drcRememberDevice(drcTouchPanelDevices, drcTouchPanelDeviceCount,
						static_cast<IOService *>(dev));
					__atomic_fetch_add(&drcTouchDiag[25], 1, __ATOMIC_RELAXED);
					// Publish the repaired descriptor for offline inspection.
					if (auto osd = OSData::withBytes(tmp, static_cast<unsigned int>(newLen))) {
						static_cast<IOService *>(dev)->setProperty("DRCTouchReportDescriptor", osd);
						osd->release();
					}
					// The device publishes its own descriptor as a property. A
					// consumer that reads the property instead of the parsed
					// descriptor would still see the original one, without the
					// mouse collection, so the property is updated as well.
					if (auto osd = OSData::withBytes(tmp, static_cast<unsigned int>(newLen))) {
						static_cast<IOService *>(dev)->setProperty("ReportDescriptor", osd);
						osd->release();
					}
					if (auto md = IOBufferMemoryDescriptor::withBytes(tmp, newLen, kIODirectionOut)) {
						md->prepare(kIODirectionOut);
						const IOReturn r =
							FunctionCast(drcWrapParseReportDesc, drcOrgParseReportDesc)(dev, md, options);
						md->complete(kIODirectionOut);
						md->release();
						return r;
					}
				}
			}
		}
	}
	return FunctionCast(drcWrapParseReportDesc, drcOrgParseReportDesc)(dev, report, options);
}

#pragma mark - Precision touchpad bridge

// Binary verified VoodooInput 1.1.7 ABI (Apple Magic Trackpad 2 simulator).
static constexpr uint32_t kDRCVoodooTrackpadMsg = 0x3039U;
struct DRCVoodooDims {
	uint32_t x;
	uint32_t y;
	uint8_t pressure;
	uint8_t width;
	uint8_t pad[2];
};
struct DRCVoodooTransducer {
	uint64_t timestamp;
	uint32_t fingerType;         // 2=Index, 3=Middle, 4=Ring, 5=Little, 1=Thumb
	uint32_t secondaryId;        // Contact ID (0..14)
	uint32_t type;               // 1 = Finger
	bool isValid;
	bool isPhysicalButtonDown;
	bool isTransducerActive;
	bool supportsPressure;
	DRCVoodooDims currentCoordinates;
	DRCVoodooDims previousCoordinates;
	uint32_t padTail[2];
};
static_assert(sizeof(DRCVoodooTransducer) == 0x38, "VoodooInputTransducer must be 0x38 bytes");
struct DRCVoodooEvent {
	uint8_t contact_count;
	uint8_t pad[7];
	uint64_t timestamp;
	DRCVoodooTransducer transducers[10];
};
static_assert(offsetof(DRCVoodooEvent, timestamp) == 0x08, "VoodooInputEvent timestamp offset");
static_assert(offsetof(DRCVoodooEvent, transducers) == 0x10, "VoodooInputEvent transducers offset");

// Previous frame finger tracker, so a lifted finger is reported cleanly.
struct DRCViFinger { bool active; uint8_t cid; uint32_t x; uint32_t y; uint32_t ftype; };
static DRCViFinger drcViPrev[5] {};
static bool drcViPrevPhysBtn = false;

static IOService *drcTrackpadNub = nullptr;

// Number of touchpad reports that are held back while VoodooInput attaches.
static uint32_t drcPadWaiting = 0;

// Fallback relative mouse state, used when VoodooInput did not attach.
static int drcPadPrevN = 0;
static uint8_t drcPadPrevCid = 0xFF;
static int drcPadPrevX = 0;
static int drcPadPrevY = 0;
static int drcPadPrevCx = 0;
static int drcPadPrevCy = 0;
static int drcPadAccX = 0;
static int drcPadAccY = 0;
static int drcPadScrollAccX = 0;
static int drcPadScrollAccY = 0;
static uint8_t drcPadHeldBtn = 0;
static uint8_t drcPadLastSentBtn = 0;
static bool drcPadPrevPhysBtn = false;

// Publish the nub VoodooInput attaches to.
//
// The nub is created when the first touchpad report arrives, so VoodooInput
// has been loaded already and matches the service on publication.
static void drcPublishTrackpadNub() {
	if (drcTrackpadNub)
		return;
	auto plat = IOService::getPlatform();
	if (!plat)
		return;
	auto dict = OSDictionary::withCapacity(8);
	if (!dict)
		return;
	dict->setObject("VoodooInputSupported", kOSBooleanTrue);
	auto setU32 = [&](const char *k, uint32_t v) {
		if (auto n = OSNumber::withNumber(static_cast<unsigned long long>(v), 32)) {
			dict->setObject(k, n);
			n->release();
		}
	};
	setU32("IOFBTransform", 0);
	setU32("Logical Max X", DRC_PAD_MAX_X);
	setU32("Logical Max Y", DRC_PAD_MAX_Y);
	setU32("Physical Max X", 11250); // 112.50 mm
	setU32("Physical Max Y", 5510);  //  55.10 mm
	if (auto s = OSString::withCString("Huawei MateBook E Trackpad")) {
		dict->setObject("Product", s);
		s->release();
	}
	auto nub = new IOService;
	if (nub) {
		if (nub->init(dict)) {
			nub->setName("DRCTrackpadNub");
			if (nub->attach(plat)) {
				nub->registerService();
				drcTrackpadNub = nub;
				__atomic_fetch_add(&drcPadDiag[2], 1, __ATOMIC_RELAXED);
			} else {
				nub->release();
			}
		} else {
			nub->release();
		}
	}
	dict->release();
}

// Forward a touchpad report to VoodooInput as a Magic Trackpad 2.
//
// Returns true when the report was consumed by the bridge.
static bool drcForwardToVoodooInput(int n, const uint8_t *cids, const int *fx, const int *fy, bool physBtn) {
	if (!drcTrackpadNub) {
		drcPublishTrackpadNub();
		return false;
	}
	// The nub exists but VoodooInput has not attached yet. The report is
	// handled by the fallback path until the client shows up.
	if (drcTrackpadNub->getClient() == nullptr)
		return false;

	DRCVoodooEvent evt {};
	clock_get_uptime(&evt.timestamp);
	uint8_t cnt = 0;
	static constexpr uint32_t kFtypes[5] { 2, 3, 4, 5, 1 }; // Index, Middle, Ring, Little, Thumb
	DRCViFinger cur[5] {};
	for (int i = 0; i < n && cnt < 10; ++i) {
		uint32_t ft = kFtypes[i];
		// Preserve the previous finger type of the same contact.
		for (int p = 0; p < 5; ++p) {
			if (drcViPrev[p].active && drcViPrev[p].cid == cids[i]) {
				ft = drcViPrev[p].ftype;
				break;
			}
		}
		cur[i] = { true, cids[i], static_cast<uint32_t>(fx[i]), static_cast<uint32_t>(fy[i]), ft };
		auto &t = evt.transducers[cnt++];
		t.timestamp = evt.timestamp;
		t.fingerType = ft;
		t.secondaryId = cids[i];
		t.type = 1; // DigitizerTransducerType::Finger
		t.isValid = true;
		t.isPhysicalButtonDown = physBtn;
		t.isTransducerActive = true;
		t.supportsPressure = false;
		t.currentCoordinates.x = static_cast<uint32_t>(fx[i]);
		t.currentCoordinates.y = static_cast<uint32_t>(fy[i]);
	}
	// Include a finger that just lifted this frame, marked inactive.
	for (int p = 0; p < 5 && cnt < 10; ++p) {
		if (!drcViPrev[p].active)
			continue;
		bool stillHere = false;
		for (int i = 0; i < n; ++i) {
			if (cids[i] == drcViPrev[p].cid) {
				stillHere = true;
				break;
			}
		}
		if (!stillHere) {
			auto &t = evt.transducers[cnt++];
			t.timestamp = evt.timestamp;
			t.fingerType = drcViPrev[p].ftype;
			t.secondaryId = drcViPrev[p].cid;
			t.type = 1;
			t.isValid = true;
			t.isPhysicalButtonDown = physBtn;
			t.isTransducerActive = false;
			t.supportsPressure = false;
			t.currentCoordinates.x = drcViPrev[p].x;
			t.currentCoordinates.y = drcViPrev[p].y;
		}
	}
	for (int i = 0; i < 5; ++i)
		drcViPrev[i] = cur[i];
	evt.contact_count = cnt;
	if (cnt == 0)
		evt.transducers[0].isPhysicalButtonDown = physBtn;
	if (cnt > 0 || physBtn != drcViPrevPhysBtn) {
		drcViPrevPhysBtn = physBtn;
		drcTrackpadNub->messageClients(kDRCVoodooTrackpadMsg, &evt);
		__atomic_fetch_add(&drcPadDiag[1], 1, __ATOMIC_RELAXED);
	}
	return true;
}

// Translate a touchpad report into a relative mouse report.
//
// Used when VoodooInput did not attach, so the touchpad still moves the
// pointer. The report id becomes the fallback mouse id and the payload
// carries the relative movement, the wheel and the AC pan.
static void drcTranslatePadFallback(int n, const uint8_t *cids, const int *fx, const int *fy, bool physBtn,
	uint8_t *out) {
	if (physBtn && !drcPadPrevPhysBtn) {
		// Two fingers or the lower right corner are the right button.
		if (n >= 2 || (n == 1 && fx[0] > 1050 && fy[0] > 550))
			drcPadHeldBtn = 2;
		else
			drcPadHeldBtn = 1;
	} else if (!physBtn && drcPadPrevPhysBtn) {
		drcPadHeldBtn = 0;
	}
	drcPadPrevPhysBtn = physBtn;

	int outDx = 0, outDy = 0, outWheel = 0, outPan = 0;
	if (drcPadPrevN == 0 && n > 0) {
		drcPadAccX = 0;
		drcPadAccY = 0;
		drcPadScrollAccX = 0;
		drcPadScrollAccY = 0;
	}
	if (n == 1) {
		if (drcPadPrevN == 1 && cids[0] == drcPadPrevCid) {
			const int rdx = fx[0] - drcPadPrevX;
			const int rdy = fy[0] - drcPadPrevY;
			// A jump is not a movement.
			if (rdx > -260 && rdx < 260 && rdy > -260 && rdy < 260) {
				drcPadAccX += rdx * 14;
				drcPadAccY += rdy * 14;
				outDx = drcPadAccX / 10;
				outDy = drcPadAccY / 10;
				drcPadAccX -= outDx * 10;
				drcPadAccY -= outDy * 10;
			}
		}
		drcPadPrevCid = cids[0];
		drcPadPrevX = fx[0];
		drcPadPrevY = fy[0];
	} else if (n == 2) {
		const int cx = (fx[0] + fx[1]) / 2;
		const int cy = (fy[0] + fy[1]) / 2;
		if (drcPadPrevN == 2) {
			const int dcx = cx - drcPadPrevCx;
			const int dcy = cy - drcPadPrevCy;
			if (dcx > -200 && dcx < 200 && dcy > -200 && dcy < 200) {
				drcPadScrollAccY += dcy;
				drcPadScrollAccX += dcx;
				while (drcPadScrollAccY >= 14) {
					++outWheel;
					drcPadScrollAccY -= 14;
				}
				while (drcPadScrollAccY <= -14) {
					--outWheel;
					drcPadScrollAccY += 14;
				}
				while (drcPadScrollAccX >= 18) {
					--outPan;
					drcPadScrollAccX -= 18;
				}
				while (drcPadScrollAccX <= -18) {
					++outPan;
					drcPadScrollAccX += 18;
				}
			}
		} else {
			drcPadScrollAccX = 0;
			drcPadScrollAccY = 0;
		}
		drcPadPrevCx = cx;
		drcPadPrevCy = cy;
	} else if (n == 0) {
		drcPadPrevCid = 0xFF;
	}
	drcPadPrevN = n;

	out[0] = DRC_TOUCH_RID_FALLBACK;
	out[1] = drcPadHeldBtn;
	out[2] = static_cast<uint8_t>(drcClampI8(outDx));
	out[3] = static_cast<uint8_t>(drcClampI8(outDy));
	out[4] = static_cast<uint8_t>(drcClampI8(outWheel));
	out[5] = static_cast<uint8_t>(drcClampI8(outPan));
	drcPadLastSentBtn = drcPadHeldBtn;
}

// How a touchpad report was handled.
enum DRCPadResult {
	DRCPadUnhandled,   // the report does not belong to the touchpad
	DRCPadForwarded,   // rewritten in place, the report is passed on
	DRCPadConsumed,    // handed to VoodooInput, the report is not passed on
};

// Handle a precision touchpad report.
//
// The report carries five contacts of five bytes each:
//
//   byte 0  contact flags, bit 0 marks the contact identifier validity,
//            bit 1 marks the tip switch
//   byte 1  contact identifier in bits 2 to 5
//   byte 2  X low,  byte 3 X high
//   byte 4  Y low,  byte 5 Y high
//
// and the physical button state in byte 29.
static DRCPadResult drcTranslatePadReport(void *dev, uint64_t ts, IOMemoryDescriptor *report,
	uint32_t rtype, uint32_t opts, size_t len, uint8_t rid) {
	if (!dev || !report || rtype != 0)
		return DRCPadUnhandled;
	if (rid != DRC_TOUCH_RID_PAD || len < 30 || len > 64)
		return DRCPadUnhandled;
	if (drcLastConsumedPad.report == report && drcLastConsumedPad.ts == ts &&
	    drcLastConsumedPad.len == len)
		return DRCPadUnhandled;
	if (drcCachedRole(dev) != kDRCRolePad)
		return DRCPadUnhandled;

	uint8_t buf[64] {};
	if (report->readBytes(0, buf, len) != len)
		return DRCPadUnhandled;

	int n = 0;
	uint8_t cids[5] {};
	int fx[5] {}, fy[5] {};
	for (int k = 0; k < 5; ++k) {
		const size_t off = 1 + static_cast<size_t>(k) * 5;
		// The touchpad declares the contact identifier validity as the first
		// of the two contact flags, so bit 1 marks the tip switch.
		const bool conf = (buf[off] & 0x01) != 0;
		const bool tip = (buf[off] & DRC_PAD_TIP) != 0;
		if (tip && conf) {
			cids[n] = (buf[off] >> 2) & 0x0F;
			fx[n] = static_cast<int>(buf[off + 1] | (uint16_t(buf[off + 2]) << 8));
			fy[n] = static_cast<int>(buf[off + 3] | (uint16_t(buf[off + 4]) << 8));
			if (fx[n] < 0)
				fx[n] = 0;
			else if (fx[n] > DRC_PAD_MAX_X)
				fx[n] = DRC_PAD_MAX_X;
			if (fy[n] < 0)
				fy[n] = 0;
			else if (fy[n] > DRC_PAD_MAX_Y)
				fy[n] = DRC_PAD_MAX_Y;
			++n;
		}
	}
	const bool physBtn = (buf[29] & 0x01) != 0;

	__atomic_fetch_add(&drcPadDiag[0], 1, __ATOMIC_RELAXED);
	drcPadDiag[5] = static_cast<uint32_t>(len);
	drcPadDiag[6] = buf[29];
	drcPadDiag[7] = static_cast<uint32_t>(n);
	for (size_t k = 0; k < 32 && k < len; ++k)
		drcPadRaw[k] = buf[k];

	// Primary path, a native Apple Magic Trackpad 2 through VoodooInput.
	// The report is consumed, the system must not see the raw multitouch
	// report a second time.
	if (drcForwardToVoodooInput(n, cids, fx, fy, physBtn)) {
		drcPadDiag[3] = 1;
		drcLastConsumedPad = {report, ts, len};
		return DRCPadConsumed;
	}
	drcPadDiag[3] = 0;

	// The nub exists but VoodooInput has not attached yet. The report is
	// held back, the fallback must not run before the native path is
	// available, it would create a second mouse next to the trackpad.
	if (drcTrackpadNub && ++drcPadWaiting < DRC_PAD_FALLBACK_AFTER) {
		drcLastConsumedPad = {report, ts, len};
		return DRCPadConsumed;
	}
	drcPadWaiting = 0;

	// Fallback path, a relative mouse without VoodooInput. The report id
	// becomes the fallback mouse id and the payload carries the relative
	// movement, the wheel and the AC pan.
	uint8_t out[64] {};
	drcTranslatePadFallback(n, cids, fx, fy, physBtn, out);
	report->writeBytes(0, out, len);
	__atomic_fetch_add(&drcPadDiag[4], 1, __ATOMIC_RELAXED);
	(void)ts;
	(void)opts;
	return DRCPadForwarded;
}

#pragma mark - Touch panel multi finger gestures

// The VoodooInput nub of the touch panel.
//
// While two or more fingers are on the panel, the frames are handed to
// VoodooInput as an Apple Magic Trackpad 2, so the system provides the same
// multi finger gestures as for the precision touchpad: two finger scroll,
// pinch, Mission Control, Spaces and Show Desktop. The single finger
// behaviour stays the absolute mouse.
//
// The panel is 257 x 160 mm and reports a 25600 x 16000 grid, so the nub
// declares the physical size of the panel, not the size of a trackpad. The
// gestures are scale invariant, so the larger surface only changes how far a
// finger has to travel.
static IOService *drcPanelMt2Nub = nullptr;

// The multi finger state of the touch panel.
static DRCTouchGesture::MultiFingerEngine drcPanelMt2 {};

// Publish the nub VoodooInput attaches to for the touch panel gestures.
//
// The nub is created when the first multi finger frame arrives, so
// VoodooInput has been loaded already and matches the service on
// publication.
static void drcPublishPanelMt2Nub() {
	if (drcPanelMt2Nub)
		return;
	auto plat = IOService::getPlatform();
	if (!plat)
		return;
	auto dict = OSDictionary::withCapacity(8);
	if (!dict)
		return;
	dict->setObject("VoodooInputSupported", kOSBooleanTrue);
	auto setU32 = [&](const char *k, uint32_t v) {
		if (auto n = OSNumber::withNumber(static_cast<unsigned long long>(v), 32)) {
			dict->setObject(k, n);
			n->release();
		}
	};
	setU32("IOFBTransform", 0);
	setU32("Logical Max X", DRC_TOUCH_MAX_X);
	setU32("Logical Max Y", DRC_TOUCH_MAX_Y);
	// 257.00 mm x 160.00 mm, the physical surface of the panel in 0.01 mm.
	setU32("Physical Max X", 25700);
	setU32("Physical Max Y", 16000);
	if (auto s = OSString::withCString("Huawei MateBook E Touch Panel")) {
		dict->setObject("Product", s);
		s->release();
	}
	auto nub = new IOService;
	if (nub) {
		if (nub->init(dict)) {
			nub->setName("DRCTouchMt2Nub");
			if (nub->attach(plat)) {
				nub->registerService();
				drcPanelMt2Nub = nub;
				drcTouchDiag[34] = 1;
			} else {
				nub->release();
			}
		} else {
			nub->release();
		}
	}
	dict->release();
}

// Hand one multi finger frame of the touch panel to VoodooInput.
//
// The event is built by the gesture engine on the stack of this dedicated
// noinline function, so the hot path frame stays inside the stack budget.
__attribute__((noinline))
static bool drcPanelMt2Dispatch(int n, const uint16_t *fx, const uint16_t *fy, const uint8_t *cid,
	uint64_t nowAbs) {
	DRCTouchGesture::VoodooInputEvent evt {};
	if (!drcPanelMt2.processGesture(n, fx, fy, cid, nowAbs, &evt))
		return false;
	if (!drcPanelMt2Nub)
		drcPublishPanelMt2Nub();
	if (!drcPanelMt2Nub || drcPanelMt2Nub->getClient() == nullptr)
		return false;
	drcPanelMt2Nub->messageClients(DRCTouchGesture::kVoodooMessage, &evt);
	return true;
}

// Hand the final lift off of a gesture to VoodooInput, same shape as above.
__attribute__((noinline))
static bool drcPanelMt2Lift(uint64_t nowAbs) {
	DRCTouchGesture::VoodooInputEvent evt {};
	if (!drcPanelMt2.buildLiftOff(nowAbs, &evt))
		return false;
	if (!drcPanelMt2Nub || drcPanelMt2Nub->getClient() == nullptr)
		return false;
	drcPanelMt2Nub->messageClients(DRCTouchGesture::kVoodooMessage, &evt);
	return true;
}

// Extract the contact identifiers of a panel frame.
//
// The contact identifier is the second byte of the six byte contact slot.
static void drcPanelContactIds(const uint8_t *buf, int n, uint8_t *cid) {
	for (int k = 0; k < n; ++k) {
		const size_t off = 1 + static_cast<size_t>(k) * 6;
		cid[k] = buf[off + 1];
	}
}

#pragma mark - Report translation

// Cheap pre-filter shared by every hook, before any device identity check.
//
// The hooks are installed on IOHIDFamily globally: every HID report of the
// system passes through them. Most reports are not from the magnet input
// suite. Reject them by length and report id first, which costs one getLength
// and one byte read, instead of the property lookups the identity check needs.
//
// The panel report is 32 bytes with report id 1, the pad report is 30 bytes
// with report id 7. Other devices also use those ids, so a match here only
// admits the report to the real identity check; it never replaces it.
//
// Returns false when the report cannot be one of the suite reports. On true,
// len and rid carry the values already read, so the translation does not read
// them again.
static bool drcClassifyReport(IOMemoryDescriptor *report, size_t &len, uint8_t &rid) {
	if (!report)
		return false;
	len = report->getLength();
	if (len < 30 || len > 64)
		return false;
	uint8_t first = 0;
	if (report->readBytes(0, &first, 1) != 1)
		return false;
	rid = first;
	return rid == DRC_TOUCH_RID_RAW || rid == DRC_TOUCH_RID_PAD;
}

// Rewrite one touch panel report into the native absolute mouse report.
//
// A single contact reports its absolute position and presses the left button,
// so the pointer moves to the finger and a tap clicks at that position. Two
// or more contacts run a multi finger gesture through VoodooInput, the mouse
// sees no frame while the gesture runs, so the pointer does not jump and the
// fingers are not read as a scroll of the mouse wheel. When the gesture
// bridge is disabled, two contacts fall back to the behaviour of 0.8.11: the
// centre of the pair produces wheel and pan from the movement of the centre,
// without pressing the button. A contact that follows a two finger scroll
// does not click.
//
// The report is written back in the same buffer, so the caller passes it on to
// the original handleReportWithTime. The buffer of the frame is needed for
// the contact identifiers of the gesture, so it is passed in as well.
static bool drcTranslateTouchAbsolute(IOMemoryDescriptor *report, size_t len,
	const uint8_t *buf, const uint16_t *fx, const uint16_t *fy, int n) {
	uint8_t out[64] {};
	bool emit = false;
	uint8_t btn = 0;
	uint16_t ox = drcTouchLastX, oy = drcTouchLastY;
	int wheel = 0, pan = 0;

	if (n == 1) {
		// A single contact after a gesture is the trailing finger. The
		// gesture is closed with the lift off event, the trailing finger
		// drives the mouse again.
		if (drcPanelMt2.hasActive()) {
			drcPanelMt2Lift(drcUptime());
			drcTouchDiag[34] = drcPanelMt2Nub && drcPanelMt2Nub->getClient() ? 3U : 2U;
		}
		ox = fx[0];
		oy = fy[0];
		drcTouchLastX = ox;
		drcTouchLastY = oy;
		btn = drcTouchWasMulti ? 0 : 1;
		emit = true;
	} else if (n >= 2 && !drcPanelNoMt2) {
		// The gesture runs, VoodooInput owns the contacts. No mouse frame is
		// written, so the pointer stays still and the wheel is not driven.
		uint8_t cid[5] {};
		drcPanelContactIds(buf, n, cid);
		const bool sent = drcPanelMt2Dispatch(n, fx, fy, cid, drcUptime());
		drcTouchDiag[32] = drcPanelMt2.gestureCount;
		drcTouchDiag[33] = drcPanelMt2.mt2Events;
		drcTouchDiag[35] = static_cast<uint32_t>(n);
		drcTouchWasMulti = true;
		drcTouchPrevCount = n;
		if (drcTouchButtonDown) {
			// A drag that turned into a gesture releases the button with
			// one final mouse frame.
			drcTouchButtonDown = false;
			out[0] = DRC_TOUCH_RID_ABS_MOUSE;
			out[1] = 0;
			out[2] = static_cast<uint8_t>(drcTouchLastX & 0xFF);
			out[3] = static_cast<uint8_t>((drcTouchLastX >> 8) & 0xFF);
			out[4] = static_cast<uint8_t>(drcTouchLastY & 0xFF);
			out[5] = static_cast<uint8_t>((drcTouchLastY >> 8) & 0xFF);
			report->writeBytes(0, out, len);
			__atomic_fetch_add(&drcTouchDiag[7], 1, __ATOMIC_RELAXED);
			__atomic_fetch_add(&drcTouchDiag[12], 1, __ATOMIC_RELAXED);
		}
		(void)sent;
		return false; // consumed: no mouse frame for a gesture frame
	} else if (n >= 2) {
		drcTouchWasMulti = true;
		const int cx = (static_cast<int>(fx[0]) + static_cast<int>(fx[1])) / 2;
		const int cy = (static_cast<int>(fy[0]) + static_cast<int>(fy[1])) / 2;
		ox = static_cast<uint16_t>(cx);
		oy = static_cast<uint16_t>(cy);
		drcTouchLastX = ox;
		drcTouchLastY = oy;
		btn = 0;
		if (drcTouchPrevCount >= 2) {
			const int dcx = cx - drcTouchPrevCx;
			const int dcy = cy - drcTouchPrevCy;
			// Ignore jumps, they are not a scroll gesture.
			if (dcx > -3500 && dcx < 3500 && dcy > -3500 && dcy < 3500) {
				drcTouchScrollAccY += dcy;
				drcTouchScrollAccX += dcx;
				while (drcTouchScrollAccY >= 200) {
					++wheel;
					drcTouchScrollAccY -= 200;
				}
				while (drcTouchScrollAccY <= -200) {
					--wheel;
					drcTouchScrollAccY += 200;
				}
				while (drcTouchScrollAccX >= 240) {
					--pan;
					drcTouchScrollAccX -= 240;
				}
				while (drcTouchScrollAccX <= -240) {
					++pan;
					drcTouchScrollAccX += 240;
				}
			}
		} else {
			drcTouchScrollAccX = 0;
			drcTouchScrollAccY = 0;
		}
		drcTouchPrevCx = cx;
		drcTouchPrevCy = cy;
		emit = (drcTouchPrevCount < 2 || wheel != 0 || pan != 0);
	} else if (drcTouchPrevCount > 0) {
		// All fingers lifted, release the button at the last position.
		if (drcPanelMt2.hasActive()) {
			// The gesture ends, VoodooInput sees the lift off.
			drcPanelMt2Lift(drcUptime());
			drcTouchDiag[34] = drcPanelMt2Nub && drcPanelMt2Nub->getClient() ? 3U : 2U;
			drcTouchDiag[32] = drcPanelMt2.gestureCount;
			drcTouchDiag[33] = drcPanelMt2.mt2Events;
		}
		btn = 0;
		drcTouchWasMulti = false;
		drcTouchScrollAccX = 0;
		drcTouchScrollAccY = 0;
		emit = true;
	}
	drcTouchPrevCount = n;
	drcTouchDiag[8] = drcTouchLastX;
	drcTouchDiag[9] = drcTouchLastY;
	drcTouchDiag[28] = btn;
	if (emit) {
		out[0] = DRC_TOUCH_RID_ABS_MOUSE;
		out[1] = btn;
		out[2] = static_cast<uint8_t>(ox & 0xFF);
		out[3] = static_cast<uint8_t>((ox >> 8) & 0xFF);
		out[4] = static_cast<uint8_t>(oy & 0xFF);
		out[5] = static_cast<uint8_t>((oy >> 8) & 0xFF);
		out[6] = static_cast<uint8_t>(drcClampI8(wheel));
		out[7] = static_cast<uint8_t>(drcClampI8(pan));
		report->writeBytes(0, out, len);
		__atomic_fetch_add(&drcTouchDiag[7], 1, __ATOMIC_RELAXED);
		if (n == 1 && btn)
			__atomic_fetch_add(&drcTouchDiag[14], 1, __ATOMIC_RELAXED);
		if (n == 0)
			__atomic_fetch_add(&drcTouchDiag[12], 1, __ATOMIC_RELAXED);
		if (wheel != 0 || pan != 0)
			__atomic_fetch_add(&drcTouchDiag[13], 1, __ATOMIC_RELAXED);
	}
	return emit;
}

enum DRCTouchResult {
	DRCTouchUnhandled, // not from the panel, pass through
	DRCTouchForwarded, // rewritten, pass on to the original handler
	DRCTouchConsumed,  // handled, do not pass the raw report on
};

/**
 *  Rewrite one touch panel report into a mouse report.
 *
 *  The raw report carries five contacts of six bytes each:
 *
 *    byte 0  contact flags, bit 0 marks the tip switch
 *    byte 1  contact identifier
 *    byte 2  X low,  byte 3 X high
 *    byte 4  Y low,  byte 5 Y high
 *
 *  and the contact count of the panel in byte 30.
 *
 *  By default the report is rewritten into a native absolute mouse report:
 *  the pointer moves to the finger and a tap clicks at that position. With
 *  -wex-drc-panel-relative the report is rewritten into a relative mouse
 *  report instead, where the difference to the previous frame drives the
 *  pointer and the first frame anchors it.
 *
 *  A single contact presses the button and holds it until the contact ends,
 *  which turns a tap into a click and a movement into a drag. Two or more
 *  contacts scroll and do not press the button.
 *
 *  Returns how the caller should dispose of the report.
 */
static DRCTouchResult drcTranslateTouchReport(void *dev, uint64_t ts, IOMemoryDescriptor *report,
	uint32_t rtype, uint32_t opts, size_t len, uint8_t rid, IOReturn &outRet) {
	if (!dev || !report || rtype != 0)
		return DRCTouchUnhandled;
	if (rid != DRC_TOUCH_RID_RAW || len < 32 || len > 64)
		return DRCTouchUnhandled;
	if (drcPanelDisabled)
		return DRCTouchUnhandled;
	if (!drcPanelRelative &&
	    drcLastTranslatedTouch.report == report && drcLastTranslatedTouch.ts == ts &&
	    drcLastTranslatedTouch.len == len)
		return DRCTouchUnhandled;
	// The identity check is a pointer comparison against the services recorded
	// while their descriptors were parsed. It never touches the registry lock.
	if (drcCachedRole(dev) != kDRCRolePanel) {
		__atomic_fetch_add(&drcTouchDiag[24], 1, __ATOMIC_RELAXED);
		return DRCTouchUnhandled;
	}
	if (!drcTouchMouseRID)
		return DRCTouchUnhandled;

	uint8_t buf[64] {};
	if (report->readBytes(0, buf, len) != len)
		return DRCTouchUnhandled;

	int n = 0;
	uint16_t fx[5] {}, fy[5] {};
	for (int k = 0; k < 5; ++k) {
		const size_t off = 1 + static_cast<size_t>(k) * 6;
		// The panel declares the tip switch as the first of the two contact
		// flags, so bit 0 marks a contact that touches the surface.
		if (buf[off] & DRC_PANEL_TIP) {
			uint16_t x = static_cast<uint16_t>(buf[off + 2] | (uint16_t(buf[off + 3]) << 8));
			uint16_t y = static_cast<uint16_t>(buf[off + 4] | (uint16_t(buf[off + 5]) << 8));
			if (x > DRC_TOUCH_MAX_X) {
				x = DRC_TOUCH_MAX_X;
				__atomic_fetch_add(&drcTouchDiag[23], 1, __ATOMIC_RELAXED);
			}
			if (y > DRC_TOUCH_MAX_Y) {
				y = DRC_TOUCH_MAX_Y;
				__atomic_fetch_add(&drcTouchDiag[23], 1, __ATOMIC_RELAXED);
			}
			fx[n] = x;
			fy[n] = y;
			++n;
		}
	}

	__atomic_fetch_add(&drcTouchDiag[6], 1, __ATOMIC_RELAXED);
	__atomic_fetch_add(&drcTouchDiag[19], 1, __ATOMIC_RELAXED);
	// Read the primary usage only once, when the panel is first seen. The
	// global hooks see every report of the system, so a property lookup here
	// would take a lock on every frame.
	static bool usageRecorded = false;
	if (!usageRecorded) {
		drcRecordPrimaryUsage(dev);
		usageRecorded = true;
	}
	drcTouchDiag[10] = static_cast<uint32_t>(n);
	drcTouchDiag[11] = buf[1];
	// The contact count of the panel is the last byte of the payload, the
	// frame carries one leading report id byte, so it is at offset 31. The
	// flags of the first slot are at offset 1 and the flags of the second
	// slot are at offset 7.
	drcTouchDiag[20] = buf[31];
	drcTouchDiag[21] = buf[1];
	drcTouchDiag[22] = buf[7];
	for (size_t k = 0; k < 32 && k < len; ++k)
		drcTouchRaw[k] = buf[k];

	if (!drcPanelRelative) {
		drcLastTranslatedTouch = {report, ts, len};
		const bool emit = drcTranslateTouchAbsolute(report, len, buf, fx, fy, n);
		outRet = kIOReturnSuccess;
		(void)ts;
		(void)opts;
		return emit ? DRCTouchForwarded : DRCTouchConsumed;
	}

	bool emit = false;
	uint8_t btn = 0;
	int dx = 0, dy = 0;
	int wheel = 0, pan = 0;

	// The tracked contact is the first contact of the frame. A panel that
	// carries more than one contact scrolls, so only a single contact moves
	// the pointer.
	int tx = 0, ty = 0;
	bool haveTrack = false;

	if (n == 1) {
		tx = fx[0];
		ty = fy[0];
		haveTrack = true;
	} else if (n >= 2) {
		// Two or more contacts scroll, the pointer is not moved by them.
		const int cx = (static_cast<int>(fx[0]) + static_cast<int>(fx[1])) / 2;
		const int cy = (static_cast<int>(fy[0]) + static_cast<int>(fy[1])) / 2;
		if (drcTouchPrevCount >= 2) {
			const int dcx = cx - drcTouchPrevCx;
			const int dcy = cy - drcTouchPrevCy;
			// Ignore jumps, they are not a scroll gesture.
			if (dcx > -3500 && dcx < 3500 && dcy > -3500 && dcy < 3500) {
				drcTouchScrollAccY += dcy;
				drcTouchScrollAccX += dcx;
				while (drcTouchScrollAccY >= 200) {
					++wheel;
					drcTouchScrollAccY -= 200;
				}
				while (drcTouchScrollAccY <= -200) {
					--wheel;
					drcTouchScrollAccY += 200;
				}
				while (drcTouchScrollAccX >= 240) {
					--pan;
					drcTouchScrollAccX -= 240;
				}
				while (drcTouchScrollAccX <= -240) {
					++pan;
					drcTouchScrollAccX += 240;
				}
			}
		} else {
			drcTouchScrollAccX = 0;
			drcTouchScrollAccY = 0;
		}
		drcTouchPrevCx = cx;
		drcTouchPrevCy = cy;
	}

	if (haveTrack) {
		const bool wasTracking = drcTouchTracking;
		drcTouchTracking = true;
		const auto delta = drcPanelDisplacement(tx, ty, drcTouchAccumX, drcTouchAccumY,
			drcTouchPrevX, drcTouchPrevY, wasTracking);
		dx = delta.dx;
		dy = delta.dy;
		if (delta.moved)
			emit = true;
	} else {
		// No contact is tracked any more.
		drcTouchTracking = false;
	}

	// The button follows the contact.
	//
	// A contact that starts presses the button and holds it for as long as
	// the contact stays. A finger that travels while the button is held
	// drags the pointer. The button is released when the contact ends.
	//
	// A contact that follows a scroll does not press the button, the user
	// was scrolling and not clicking.
	if (drcTouchPrevCount == 0 && n == 1) {
		if (!drcTouchSuppressClick) {
			drcTouchButtonDown = true;
			emit = true;
			// The contact starts, this is the beginning of a click.
			__atomic_fetch_add(&drcTouchDiag[14], 1, __ATOMIC_RELAXED);
		}
	} else if (drcTouchPrevCount >= 1 && n == 0) {
		if (drcTouchButtonDown) {
			drcTouchButtonDown = false;
			emit = true;
			// The contact ends, the click is complete.
			__atomic_fetch_add(&drcTouchDiag[12], 1, __ATOMIC_RELAXED);
		}
		// The scroll accumulators are reset, the next scroll starts from
		// zero.
		drcTouchScrollAccX = 0;
		drcTouchScrollAccY = 0;
		// The suppression ends with the gesture, the next contact clicks.
		drcTouchSuppressClick = false;
	} else if (drcTouchPrevCount == 1 && n >= 2) {
		// The scroll starts, the button is released.
		if (drcTouchButtonDown) {
			drcTouchButtonDown = false;
			emit = true;
		}
		drcTouchSuppressClick = true;
	}
	if (n >= 2) {
		drcTouchSuppressClick = true;
		if (wheel != 0 || pan != 0)
			__atomic_fetch_add(&drcTouchDiag[13], 1, __ATOMIC_RELAXED);
	}

	drcTouchPrevCount = n;
	btn = drcTouchButtonDown ? 1 : 0;

	// The last position is kept for the diagnostics.
	if (haveTrack) {
		drcTouchLastX = static_cast<uint16_t>(tx);
		drcTouchLastY = static_cast<uint16_t>(ty);
	}
	drcTouchDiag[8] = drcTouchLastX;
	drcTouchDiag[9] = drcTouchLastY;
	drcTouchDiag[26] = static_cast<uint32_t>(dx);
	drcTouchDiag[27] = static_cast<uint32_t>(dy);
	drcTouchDiag[28] = btn;
	drcTouchDiag[29] = drcTouchTracking ? 1U : 0U;

	// The report id selects the mouse collection, the remaining bytes carry
	// the mouse data. The trailing bytes are declared as constant padding in
	// the descriptor.
	//
	// The displacement is a signed 16 bit value, the descriptor declares the
	// range -32768 to 32767. The value is clamped to the range, so a fast
	// movement cannot wrap around.
	const int16_t sdx = drcClampI16(dx);
	const int16_t sdy = drcClampI16(dy);
	buf[0] = drcTouchMouseRID;
	buf[1] = btn;
	buf[2] = static_cast<uint8_t>(sdx & 0xFF);
	buf[3] = static_cast<uint8_t>((sdx >> 8) & 0xFF);
	buf[4] = static_cast<uint8_t>(sdy & 0xFF);
	buf[5] = static_cast<uint8_t>((sdy >> 8) & 0xFF);
	buf[6] = static_cast<uint8_t>(drcClampI8(wheel));
	buf[7] = static_cast<uint8_t>(drcClampI8(pan));

	report->writeBytes(0, buf, len);
	__atomic_fetch_add(&drcTouchDiag[7], 1, __ATOMIC_RELAXED);
	outRet = kIOReturnSuccess;
	(void)ts;
	(void)opts;
	(void)emit;
	return DRCTouchForwarded;
}

static IOReturn drcWrapHandleRepTime(void *dev, uint64_t ts, IOMemoryDescriptor *report, uint32_t rtype, uint32_t opts) {
	size_t len = 0;
	uint8_t rid = 0;
	if (drcClassifyReport(report, len, rid)) {
		IOReturn tr = kIOReturnSuccess;
		switch (drcTranslateTouchReport(dev, ts, report, rtype, opts, len, rid, tr)) {
			case DRCTouchForwarded:
				return FunctionCast(drcWrapHandleRepTime, drcOrgHandleRepTime)(dev, ts, report, rtype, opts);
			case DRCTouchConsumed:
				return kIOReturnSuccess;
			case DRCTouchUnhandled:
				break;
		}
		switch (drcTranslatePadReport(dev, ts, report, rtype, opts, len, rid)) {
			case DRCPadForwarded:
				return FunctionCast(drcWrapHandleRepTime, drcOrgHandleRepTime)(dev, ts, report, rtype, opts);
			case DRCPadConsumed:
				return kIOReturnSuccess;
			case DRCPadUnhandled:
				break;
		}
	}
	return FunctionCast(drcWrapHandleRepTime, drcOrgHandleRepTime)(dev, ts, report, rtype, opts);
}

// The asynchronous path cannot drop a report, the completion would stall.
// The panel report is rewritten in place and the report is passed on.
static IOReturn drcWrapHandleRepAsync(void *dev, uint64_t ts, IOMemoryDescriptor *report, uint32_t rtype,
	uint32_t opts, uint32_t timeout, void *comp) {
	size_t len = 0;
	uint8_t rid = 0;
	if (drcClassifyReport(report, len, rid)) {
		IOReturn tr = kIOReturnSuccess;
		drcTranslateTouchReport(dev, ts, report, rtype, opts, len, rid, tr);
		drcTranslatePadReport(dev, ts, report, rtype, opts, len, rid);
	}
	return FunctionCast(drcWrapHandleRepAsync, drcOrgHandleRepAsync)(dev, ts, report, rtype, opts, timeout, comp);
}

// The interface path delivers the reports of the individual interfaces.
static void drcWrapIfaceHandleRep(void *iface, uint64_t ts, IOMemoryDescriptor *report, uint32_t rtype, uint32_t opts) {
	size_t len = 0;
	uint8_t rid = 0;
	if (drcClassifyReport(report, len, rid)) {
		IOReturn tr = kIOReturnSuccess;
		drcTranslateTouchReport(iface, ts, report, rtype, opts, len, rid, tr);
		drcTranslatePadReport(iface, ts, report, rtype, opts, len, rid);
	}
	FunctionCast(drcWrapIfaceHandleRep, drcOrgIfaceHandleRep)(iface, ts, report, rtype, opts);
}

#pragma mark - Diagnostics

static bool drcTouchDiagSerialize(void *, void *, OSSerialize *s) {
	auto d = OSData::withBytes(drcTouchDiag, sizeof(drcTouchDiag));
	if (!d)
		return false;
	const bool ok = d->serialize(s);
	d->release();
	return ok;
}

static bool drcTouchRawSerialize(void *, void *, OSSerialize *s) {
	auto d = OSData::withBytes(drcTouchRaw, sizeof(drcTouchRaw));
	if (!d)
		return false;
	const bool ok = d->serialize(s);
	d->release();
	return ok;
}

static bool drcPadDiagSerialize(void *, void *, OSSerialize *s) {
	auto d = OSData::withBytes(drcPadDiag, sizeof(drcPadDiag));
	if (!d)
		return false;
	const bool ok = d->serialize(s);
	d->release();
	return ok;
}

static bool drcPadRawSerialize(void *, void *, OSSerialize *s) {
	auto d = OSData::withBytes(drcPadRaw, sizeof(drcPadRaw));
	if (!d)
		return false;
	const bool ok = d->serialize(s);
	d->release();
	return ok;
}

#pragma mark - Registration

static const char *drcTouchHIDPaths[] { "/System/Library/Extensions/IOHIDFamily.kext/Contents/MacOS/IOHIDFamily" };

static KernelPatcher::KextInfo drcTouchKexts[] {
	{ "com.apple.iokit.IOHIDFamily", drcTouchHIDPaths, 1, { true }, {}, KernelPatcher::KextInfo::Unloaded },
};

static void drcProcessTouchKext(void *, KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {
	if (index != drcTouchKexts[0].loadIndex)
		return;

	KernelPatcher::RouteRequest req("__ZN11IOHIDDevice21parseReportDescriptorEP18IOMemoryDescriptorj",
		drcWrapParseReportDesc, drcOrgParseReportDesc);
	if (patcher.routeMultiple(index, &req, 1, address, size))
		drcTouchDiag[0] |= 1U;
	patcher.clearError();

	KernelPatcher::RouteRequest rht("__ZN11IOHIDDevice20handleReportWithTimeEyP18IOMemoryDescriptor15IOHIDReportTypej",
		drcWrapHandleRepTime, drcOrgHandleRepTime);
	if (patcher.routeMultiple(index, &rht, 1, address, size))
		drcTouchDiag[0] |= 2U;
	patcher.clearError();

	KernelPatcher::RouteRequest rha("__ZN11IOHIDDevice25handleReportWithTimeAsyncEyP18IOMemoryDescriptor15IOHIDReportTypejjP15IOHIDCompletion",
		drcWrapHandleRepAsync, drcOrgHandleRepAsync);
	if (patcher.routeMultiple(index, &rha, 1, address, size))
		drcTouchDiag[0] |= 4U;
	patcher.clearError();

	KernelPatcher::RouteRequest rih("__ZN14IOHIDInterface12handleReportEyP18IOMemoryDescriptor15IOHIDReportTypej",
		drcWrapIfaceHandleRep, drcOrgIfaceHandleRep);
	if (patcher.routeMultiple(index, &rih, 1, address, size))
		drcTouchDiag[0] |= 8U;
	patcher.clearError();
}

bool DRCTouch::armed() {
	return drcTouchArmed;
}

void DRCTouch::init() {
	if (drcTouchArmed)
		return;
	drcTouchArmed = true;
	PE_parse_boot_argn("-wex-no-panel", &drcPanelDisabled, sizeof(drcPanelDisabled));
	PE_parse_boot_argn("-wex-drc-panel-relative", &drcPanelRelative, sizeof(drcPanelRelative));
	PE_parse_boot_argn("-wex-drc-panel-no-mt2", &drcPanelNoMt2, sizeof(drcPanelNoMt2));

	// The module is harmless on other hardware, the hooks only act on the
	// matching vendor and product identifiers.
	lilu.onKextLoadForce(drcTouchKexts, arrsize(drcTouchKexts), drcProcessTouchKext, nullptr);

	if (auto d = OSSerializer::forTarget(nullptr, drcTouchDiagSerialize)) {
		IORegistryEntry::getRegistryRoot()->setProperty("DRCTouchDiag", d);
		d->release();
	}
	if (auto d = OSSerializer::forTarget(nullptr, drcTouchRawSerialize)) {
		IORegistryEntry::getRegistryRoot()->setProperty("DRCTouchRaw", d);
		d->release();
	}
	if (auto d = OSSerializer::forTarget(nullptr, drcPadDiagSerialize)) {
		IORegistryEntry::getRegistryRoot()->setProperty("DRCTrackpadDiag", d);
		d->release();
	}
	if (auto d = OSSerializer::forTarget(nullptr, drcPadRawSerialize)) {
		IORegistryEntry::getRegistryRoot()->setProperty("DRCTrackpadRaw", d);
		d->release();
	}
}
