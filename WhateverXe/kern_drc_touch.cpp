//
//  kern_drc_touch.cpp
//  WhateverXe
//
//  Huawei MateBook E 2022 (DRC-WXX) magnetically attached touch panel support.
//
//  See kern_drc_touch.hpp for the module overview.
//
//  Copyright © 2026 DRC-WXX Hackintosh project.
//

#include "kern_drc_touch.hpp"
#include <Headers/kern_util.hpp>
#include <Headers/kern_api.hpp>
#include <Headers/kern_iokit.hpp>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOMessage.h>
#include <IOKit/graphics/IOGraphicsTypes.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSNumber.h>
#include <mach/clock.h>
#include <string.h>

// Device identifiers of the magnet keyboard / touchpad / touch panel combo.
#define DRC_TOUCH_VID 0x12d1
#define DRC_TOUCH_PID 0x10b8

// Report identifier of the raw touch panel report.
#define DRC_TOUCH_RID_RAW 0x01

// Logical maximums of the touch panel.
#define DRC_TOUCH_MAX_X 25600
#define DRC_TOUCH_MAX_Y 16000

// Diagnostic counters, published in the IORegistry root.
// [0]=hidHooked [1]=parseCalls [2]=descriptorRebuilt [3]=descriptorLen
// [4]=rebuiltLen [5]=mouseReportID [6]=touchReports [7]=touchConverted
// [8]=lastTouchX [9]=lastTouchY [10]=lastTouchCount [11]=lastFlags
// [12]=releaseEvents [13]=scrollEvents [14]=tapEvents [15]=panelReportBits
static uint32_t drcTouchDiag[16] {};

// Raw bytes of the most recent touch panel report, for offline inspection.
static uint32_t drcTouchRaw[32] {};

static mach_vm_address_t drcOrgParseReportDesc = 0;
static mach_vm_address_t drcOrgHandleRepTime = 0;
static mach_vm_address_t drcOrgHandleRepAsync = 0;
static mach_vm_address_t drcOrgIfaceHandleRep = 0;

static bool drcTouchArmed = false;

// The report id that carries the synthesised absolute mouse report.
static uint8_t drcTouchMouseRID = 0;

// Touch panel gesture state.
static int drcTouchPrevCount = 0;
static bool drcTouchWasMulti = false;
static uint16_t drcTouchLastX = 0;
static uint16_t drcTouchLastY = 0;
static int drcTouchPrevCx = 0;
static int drcTouchPrevCy = 0;
static int drcTouchScrollAccX = 0;
static int drcTouchScrollAccY = 0;

static inline int8_t drcClampI8(int v) {
	return static_cast<int8_t>(v < -127 ? -127 : (v > 127 ? 127 : v));
}

static bool drcIsTouchHIDService(void *obj) {
	if (!obj)
		return false;
	auto svc = static_cast<IOService *>(obj);
	auto vid = OSDynamicCast(OSNumber, svc->getProperty("VendorID"));
	auto pid = OSDynamicCast(OSNumber, svc->getProperty("ProductID"));
	return vid && pid && vid->unsigned32BitValue() == DRC_TOUCH_VID &&
		   pid->unsigned32BitValue() == DRC_TOUCH_PID;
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
// Only the input report size of the panel is collected, the descriptor
// itself is left untouched.
static DRCPanelInfo drcSurveyDescriptor(const uint8_t *buf, size_t len) {
	DRCPanelInfo info;
	size_t i = 0;
	int depth = 0;
	size_t pendingUsagePage = 0;
	bool pendingUsagePageValid = false;
	bool panelFound = false;
	size_t reportSize = 0;
	size_t reportCount = 0;
	uint32_t panelBits = 0;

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
		} else if (item.type == 0) { // Main
			if (item.tag == 10) { // Collection
				if (depth == 0 && pendingUsagePageValid && pendingUsagePage == 0x0D) {
					panelFound = true;
					info.hasMaxX = false;
					info.hasMaxY = false;
					panelBits = 0;
				}
				++depth;
			} else if (item.tag == 12) { // End Collection
				if (depth > 0)
					--depth;
				if (depth == 0 && panelFound) {
					info.reportBits = panelBits;
					info.found = true;
					break;
				}
			} else if (item.tag == 8) { // Input
				if (panelFound)
					panelBits += static_cast<uint32_t>(reportSize * reportCount);
			}
		}
		i += item.length;
	}
	return info;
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

// Build the absolute mouse collection.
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
		0x15, 0x00, 0x26, 0x00, 0x64, // Logical Min 0, Logical Max 25600
		0x75, 0x10, 0x95, 0x01, 0x09, 0x30, 0x81, 0x02, // X, 16 bit absolute
		0x26, 0x80, 0x3E, 0x09, 0x31, 0x81, 0x02, // Logical Max 16000, Y
		0x09, 0x38, // Usage (Wheel)
		0x15, 0x81, 0x25, 0x7F, // Logical Min -127, Logical Max 127
		0x75, 0x08, 0x95, 0x01, 0x81, 0x06, // Wheel, 8 bit relative
		0x05, 0x0C, 0x0A, 0x38, 0x02, 0x81, 0x06, // Consumer, AC pan
		0xC0, 0xC0 // End Collection, End Collection
	};
	// The fixed part occupies seven payload bytes, the rest is padding.
	const size_t used = 7;
	if (payloadLen < used)
		return 0;
	const size_t pad = payloadLen - used;
	size_t need = sizeof(kHead) + sizeof(kBody);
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
	return n;
}

// Extend a touch panel report descriptor with an absolute mouse collection.
//
// The original digitizer collection is kept intact, so the device feature
// report stays available, and an additional mouse collection describes the
// reports that this module synthesises.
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

	memcpy(buf + len, mouse, mouseLen);
	outLen = len + mouseLen;
	drcTouchMouseRID = rid;
	drcTouchDiag[15] = info.reportBits;
	return true;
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
				size_t newLen = len;
				if (drcRebuildTouchDescriptor(tmp, len, newLen)) {
					drcTouchDiag[2] = 1;
					drcTouchDiag[4] = static_cast<uint32_t>(newLen);
					drcTouchDiag[5] = drcTouchMouseRID;
					// Publish the repaired descriptor for offline inspection.
					if (auto osd = OSData::withBytes(tmp, static_cast<unsigned int>(newLen))) {
						static_cast<IOService *>(dev)->setProperty("DRCTouchReportDescriptor", osd);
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

#pragma mark - Report translation

/**
 *  Rewrite one touch panel report into an absolute mouse report.
 *
 *  The raw report carries five contacts of six bytes each:
 *
 *    byte 0  contact flags, bit 0 marks an active contact
 *    byte 1  contact identifier
 *    byte 2  X low,  byte 3 X high
 *    byte 4  Y low,  byte 5 Y high
 *
 *  The report id is replaced by the one of the appended mouse collection and
 *  the first payload bytes carry the mouse data. The report length stays
 *  the same, so the frame is accepted by the system.
 *
 *  Returns true when the report was rewritten. The caller decides how the
 *  report is delivered.
 */
static bool drcTranslateTouchReport(void *dev, uint64_t ts, IOMemoryDescriptor *report,
	uint32_t rtype, uint32_t opts, IOReturn &outRet) {
	if (!dev || !report || rtype != 0)
		return false;
	if (!drcIsTouchHIDService(dev))
		return false;
	if (!drcTouchMouseRID)
		return false;

	const size_t len = report->getLength();
	if (len < 32 || len > 64)
		return false;

	uint8_t buf[64] {};
	if (report->readBytes(0, buf, len) != len)
		return false;
	if (buf[0] != DRC_TOUCH_RID_RAW)
		return false;

	int n = 0;
	uint16_t fx[5] {}, fy[5] {};
	for (int k = 0; k < 5; ++k) {
		const size_t off = 1 + static_cast<size_t>(k) * 6;
		if (buf[off] & 0x01) {
			uint16_t x = static_cast<uint16_t>(buf[off + 2] | (uint16_t(buf[off + 3]) << 8));
			uint16_t y = static_cast<uint16_t>(buf[off + 4] | (uint16_t(buf[off + 5]) << 8));
			if (x > DRC_TOUCH_MAX_X)
				x = DRC_TOUCH_MAX_X;
			if (y > DRC_TOUCH_MAX_Y)
				y = DRC_TOUCH_MAX_Y;
			fx[n] = x;
			fy[n] = y;
			++n;
		}
	}

	__atomic_fetch_add(&drcTouchDiag[6], 1, __ATOMIC_RELAXED);
	drcTouchDiag[10] = static_cast<uint32_t>(n);
	drcTouchDiag[11] = buf[1];
	for (size_t k = 0; k < 32 && k < len; ++k)
		drcTouchRaw[k] = buf[k];

	bool emit = false;
	uint8_t btn = 0;
	uint16_t ox = drcTouchLastX, oy = drcTouchLastY;
	int wheel = 0, pan = 0;

	if (n == 1) {
		ox = fx[0];
		oy = fy[0];
		drcTouchLastX = ox;
		drcTouchLastY = oy;
		// One finger taps and drags. Do not click right after a two finger
		// scroll, the user is scrolling, not tapping.
		btn = drcTouchWasMulti ? 0 : 1;
		emit = true;
		__atomic_fetch_add(&drcTouchDiag[14], 1, __ATOMIC_RELAXED);
	} else if (n >= 2) {
		drcTouchWasMulti = true;
		const int cx = (static_cast<int>(fx[0]) + static_cast<int>(fx[1])) / 2;
		const int cy = (static_cast<int>(fy[0]) + static_cast<int>(fy[1])) / 2;
		ox = static_cast<uint16_t>(cx);
		oy = static_cast<uint16_t>(cy);
		drcTouchLastX = ox;
		drcTouchLastY = oy;
		btn = 0; // release the button while scrolling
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
		if (wheel != 0 || pan != 0)
			__atomic_fetch_add(&drcTouchDiag[13], 1, __ATOMIC_RELAXED);
	} else if (drcTouchPrevCount > 0) {
		// All contacts lifted, release the button cleanly.
		btn = 0;
		drcTouchWasMulti = false;
		drcTouchScrollAccX = 0;
		drcTouchScrollAccY = 0;
		emit = true;
		__atomic_fetch_add(&drcTouchDiag[12], 1, __ATOMIC_RELAXED);
	}
	drcTouchPrevCount = n;
	drcTouchDiag[8] = ox;
	drcTouchDiag[9] = oy;

	// The report id selects the appended mouse collection, the remaining
	// bytes carry the mouse data. The trailing bytes are declared as
	// constant padding in the descriptor.
	buf[0] = drcTouchMouseRID;
	buf[1] = btn;
	buf[2] = static_cast<uint8_t>(ox & 0xFF);
	buf[3] = static_cast<uint8_t>((ox >> 8) & 0xFF);
	buf[4] = static_cast<uint8_t>(oy & 0xFF);
	buf[5] = static_cast<uint8_t>((oy >> 8) & 0xFF);
	buf[6] = static_cast<uint8_t>(drcClampI8(wheel));
	buf[7] = static_cast<uint8_t>(drcClampI8(pan));

	report->writeBytes(0, buf, len);
	__atomic_fetch_add(&drcTouchDiag[7], 1, __ATOMIC_RELAXED);
	outRet = kIOReturnSuccess;
	(void)ts;
	(void)opts;
	(void)emit;
	return true;
}

static IOReturn drcWrapHandleRepTime(void *dev, uint64_t ts, IOMemoryDescriptor *report, uint32_t rtype, uint32_t opts) {
	IOReturn tr = kIOReturnSuccess;
	if (drcTranslateTouchReport(dev, ts, report, rtype, opts, tr))
		return FunctionCast(drcWrapHandleRepTime, drcOrgHandleRepTime)(dev, ts, report, rtype, opts);
	return FunctionCast(drcWrapHandleRepTime, drcOrgHandleRepTime)(dev, ts, report, rtype, opts);
}

// The asynchronous path cannot drop a report, the completion would stall.
// The payload is rewritten in place and the report is passed on.
static IOReturn drcWrapHandleRepAsync(void *dev, uint64_t ts, IOMemoryDescriptor *report, uint32_t rtype,
	uint32_t opts, uint32_t timeout, void *comp) {
	IOReturn tr = kIOReturnSuccess;
	drcTranslateTouchReport(dev, ts, report, rtype, opts, tr);
	return FunctionCast(drcWrapHandleRepAsync, drcOrgHandleRepAsync)(dev, ts, report, rtype, opts, timeout, comp);
}

// The interface path delivers the reports of the individual interfaces.
static void drcWrapIfaceHandleRep(void *iface, uint64_t ts, IOMemoryDescriptor *report, uint32_t rtype, uint32_t opts) {
	IOReturn tr = kIOReturnSuccess;
	drcTranslateTouchReport(iface, ts, report, rtype, opts, tr);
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
}
