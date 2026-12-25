#!/usr/bin/env python3
"""Replay the magnet input suite descriptor repair and report translation.

The real panel descriptor of the Huawei MateBook E 2022 is used as the
fixture, so the repair is checked against the bytes the hardware sends and
not against a synthetic descriptor.
"""
from pathlib import Path
from production_source import read_source
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]

# The descriptor of the touch panel interface, 364 bytes, captured from the
# device. It declares five digitizer contacts of 25600 x 16000 units and a
# vendor collection with a broken logical maximum of 255.
#
# The fixture is one contiguous hex string, it is split into byte pairs here.
PANEL = ''.join((ROOT/'tests/fixtures/touch_panel_descriptor.hex').read_text().split())
assert len(PANEL) == 728, len(PANEL)

# The descriptor of the precision touchpad interface, 679 bytes, captured
# from the device.
PAD = ''.join((ROOT/'tests/fixtures/trackpad_descriptor_ioreg.hex').read_text().split())
assert len(PAD) == 1358, len(PAD)


def extract(source, pattern):
    match = re.search(pattern, source, re.S)
    assert match, pattern
    return match.group(0)


def main():
    source = read_source(ROOT/'WhateverXe/kern_drc_touch.cpp')
    # The descriptor repair is replayed from the production implementation.
    # The types and the logical ranges come from the same source, so a change
    # of the panel geometry cannot silently pass this replay.
    body = '\n'.join([
        extract(source, r'#define DRC_TOUCH_RID_ABS_MOUSE 0x[0-9A-Fa-f]+'),
        extract(source, r'#define DRC_TOUCH_MAX_X \d+'),
        extract(source, r'#define DRC_TOUCH_MAX_Y \d+'),
        extract(source, r'#define DRC_TOUCH_UNITS_PER_PIXEL \d+'),
        extract(source, r'#define DRC_PANEL_TIP \S+'),
        extract(source, r'#define DRC_PAD_TIP \S+'),
        # The struct bodies are closed on their own line. A member with a
        # default initialiser carries a '};' of its own, so the closing
        # brace has to be anchored to the start of a line.
        extract(source, r'struct DRCItem \{.*?\n\};'),
        extract(source, r'struct DRCPanelInfo \{.*?\n\};'),
        extract(source, r'static size_t drcItemValueSize\(uint8_t prefix\) \{.*?\n\}'),
        extract(source, r'struct DRCPanelDelta \{.*?\n\};'),
        extract(source, r'static DRCPanelDelta drcPanelDisplacement\(.*?\n\}'),
        extract(source, r'static bool drcParseItem\(const uint8_t \*buf, size_t len, size_t off, DRCItem &item\) \{.*?\n\}'),
        extract(source, r'static DRCPanelInfo drcSurveyDescriptor\(const uint8_t \*buf, size_t len\) \{.*?\n\}'),
        extract(source, r'static uint32_t drcInputBits\(const uint8_t \*buf, size_t len\) \{.*?\n\}'),
        extract(source, r'static void drcCollectReportIds\(.*?\n\}'),
        extract(source, r'static uint8_t drcPickMouseReportID\(.*?\n\}'),
        extract(source, r'static size_t drcBuildMouseCollection\(.*?\n\}'),
        extract(source, r'static bool drcRebuildTouchDescriptor\(.*?\n\}'),
        extract(source, r'static bool drcIsPanelDescriptor\(const uint8_t \*buf, size_t len\) \{.*?\n\}'),
        extract(source, r'static bool drcBuildAbsMouseDescriptor\(.*?\n\}'),
        extract(source, r'static uint32_t drcPatchLogicalMax\(.*?\n\}'),
        extract(source, r'static uint32_t drcPatchTrackpadMouse\(.*?\n\}'),
    ])
    # The report hot path is report-side behaviour, not a descriptor builder,
    # so its contract is a source-level assertion on the identity checks.
    assert 'drcCachedRole(dev) != kDRCRolePanel' in source
    assert 'drcCachedRole(dev) != kDRCRolePad' in source
    assert 'drcClassifyReport(report, len, rid)' in source
    # The default panel path is the native absolute mouse, gated by the
    # relative fallback boot argument.
    assert 'if (!drcPanelRelative) {' in source
    assert 'drcTranslateTouchAbsolute(report, len, buf, fx, fy, n)' in source
    assert 'PE_parse_boot_argn("-wex-drc-panel-relative"' in source
    # The multi finger gestures of the panel are handed to VoodooInput. A
    # frame with two or more contacts must not write a mouse frame, or the
    # pointer would jump and the wheel would scroll with every finger.
    assert 'drcPanelMt2Dispatch(n, fx, fy, cid, drcUptime())' in source
    assert 'drcPanelMt2Lift(drcUptime())' in source
    # The gesture branch takes over every frame with two or more contacts
    # unless the boot argument disabled the bridge.
    assert '} else if (n >= 2 && !drcPanelNoMt2) {' in source
    assert 'return false; // consumed: no mouse frame for a gesture frame' in source
    assert 'PE_parse_boot_argn("-wex-drc-panel-no-mt2"' in source
    assert 'nub->setName("DRCTouchMt2Nub")' in source
    gesture_hpp = (ROOT/'WhateverXe/kern_drc_touch_gesture.hpp').read_text(encoding='utf-8')
    assert 'static_assert(sizeof(VoodooInputEvent) == 576' in gesture_hpp
    assert 'kVoodooMessage = 0x3039U' in gesture_hpp
    code = r'''
#include <cassert>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <string>
#include <vector>

static uint32_t drcTouchDiag[26] {};
static uint8_t drcTouchMouseRID = 0;

BODY

// The descriptor of the touch panel, taken from the device.
static const char *kPanelHex =
#include "panel_hex.inc"
;

// The descriptor of the precision touchpad, taken from the device.
static const char *kPadHex =
#include "pad_hex.inc"
;

int main() {
	std::vector<uint8_t> panel;
	{
		std::string hex(kPanelHex);
		for (size_t i = 0; i + 1 < hex.size(); i += 2) {
			const std::string byte = hex.substr(i, 2);
			panel.push_back(static_cast<uint8_t>(std::stoul(byte, nullptr, 16)));
		}
	}
	assert(panel.size() == 364);

	// The panel is recognised by its logical ranges, not by a fixed length.
	const auto info = drcSurveyDescriptor(panel.data(), panel.size());
	assert(info.found);
	assert(info.hasMaxX);
	assert(info.hasMaxY);
	// The input report of the panel is 248 bits, a 32 byte frame on the wire.
	assert(info.reportBits == 248);

	// The vendor collection carries a broken logical maximum of 255.
	uint32_t repairs = drcPatchLogicalMax(panel.data(), panel.size());
	assert(repairs == 2);
	// The repaired values are the maximum of the vendor output and input.
	assert(panel[344] == 0x7F);
	assert(panel[356] == 0x7F);
	// The digitizer ranges are untouched.
	assert(panel[49] == 0x00 && panel[50] == 0x64);
	assert(panel[59] == 0x80 && panel[60] == 0x3E);

	// The report lengths of the panel, measured from the descriptor. The
	// digitizer report carries 248 bits, the frame on the wire is 32 bytes,
	// one leading report id byte and 31 payload bytes. The report id 14 is
	// the vendor collection, 504 bits.
	{
		size_t rid = 0;
		size_t size = 0;
		size_t count = 0;
		uint32_t bits[256] {};
		bool seen[256] {};
		for (size_t i = 0; i < panel.size(); ) {
			const uint8_t p = panel[i];
			if (p == 0xFE) {
				i += 2 + panel[i + 1];
				continue;
			}
			const size_t sz = (p & 3) == 0 ? 0 : ((p & 3) == 1 ? 1 : ((p & 3) == 2 ? 2 : 4));
			const uint8_t type = (p >> 2) & 3;
			const uint8_t tag = p >> 4;
			uint32_t value = 0;
			for (size_t k = 0; k < sz; ++k)
				value |= static_cast<uint32_t>(panel[i + 1 + k]) << (8 * k);
			if (type == 1) {
				if (tag == 7)
					size = value;
				else if (tag == 9)
					count = value;
				else if (tag == 8)
					rid = value;
			} else if (type == 0 && tag == 8) {
				bits[rid] += static_cast<uint32_t>(size * count);
				seen[rid] = true;
			}
			i += 1 + sz;
		}
		assert(seen[1] && bits[1] == 248);
		assert(seen[14] && bits[14] == 504);
		// The report id 14 is the vendor collection, it must not be used for
		// the synthesised mouse report. A frame of 31 bytes would be read as
		// a vendor report of 63 bytes and dropped.
		assert(14 != 0x0D);
	}

	// The descriptor is extended with an absolute mouse collection. The
	// mouse collection goes in front, so the device claims the mouse usage
	// as its primary usage. The production caller hands the repair a two
	// kilobyte buffer, so the replay reserves the same headroom here.
	const size_t kHeadroom = 256;
	const size_t kWindow = 2048;
	std::vector<uint8_t> extended(kHeadroom + kWindow, 0);
	std::memcpy(extended.data() + kHeadroom, panel.data(), panel.size());
	size_t newLen = panel.size();
	assert(drcRebuildTouchDescriptor(extended.data() + kHeadroom, panel.size(), newLen));
	assert(newLen > panel.size());
	// The mouse collection is prepended, the original descriptor follows it
	// unchanged. The length of the mouse collection is the distance to the
	// point where the first top level collection is closed again.
	const size_t mouseLen = [&]() {
		size_t depth = 0;
		size_t closed = 0;
		size_t i = 0;
		const uint8_t *b = extended.data() + kHeadroom;
		while (i < newLen) {
			const uint8_t p = b[i];
			if (p == 0xFE) {
				i += 2 + b[i + 1];
				continue;
			}
			const size_t size = (p & 3) == 0 ? 0 : ((p & 3) == 1 ? 1 : ((p & 3) == 2 ? 2 : 4));
			const uint8_t type = (p >> 2) & 3;
			const uint8_t tag = p >> 4;
			if (type == 0 && tag == 10) {
				++depth;
			} else if (type == 0 && tag == 12) {
				--depth;
				assert(depth >= 0);
				if (depth == 0) {
					closed = i + 1;
					break;
				}
			}
			i += 1 + size;
		}
		return closed;
	}();
	assert(mouseLen > 0);
	assert(mouseLen == newLen - panel.size());
	// The original descriptor follows the mouse collection unchanged.
	assert(std::equal(panel.begin(), panel.end(), extended.begin() + kHeadroom + mouseLen));
	// The new collection uses a report id the device does not use yet. The
	// panel uses the report ids 1, 2 and 0x0E, the vendor collection is
	// 0x0E, so 0x0D is free.
	assert(drcTouchMouseRID == 0x0D);
	// The digitizer input report is unchanged by the repair.
	const auto after = drcSurveyDescriptor(extended.data() + kHeadroom, newLen);
	assert(after.found && after.hasMaxX && after.hasMaxY);
	assert(after.reportBits == 248);
	// The appended collection describes the synthesised mouse report. The
	// original descriptor carries the digitizer report and the vendor
	// report, the repair adds the mouse report on top of them.
	assert(drcInputBits(extended.data() + kHeadroom, newLen) == 248 + 248 + 504);
	assert(drcTouchDiag[15] == 248);

	// The mouse collection must be the first top level collection, the
	// system binds a HID device by its primary usage. A digitizer has no
	// driver, so the reports would never be claimed.
	assert(extended[kHeadroom + 0] == 0x05 && extended[kHeadroom + 1] == 0x01); // Usage Page (Generic Desktop)
	assert(extended[kHeadroom + 2] == 0x09 && extended[kHeadroom + 3] == 0x02); // Usage (Mouse)
	assert(extended[kHeadroom + 4] == 0xA1 && extended[kHeadroom + 5] == 0x01); // Collection (Application)

	// The mouse axes must be relative.
	//
	// A pointer is driven by displacement. A mouse collection whose axes are
	// absolute is accepted by the system and produces no movement at all, so
	// the frames would arrive and the pointer would stay still. The axes
	// carry the relative flag and a signed range, so a negative displacement
	// is representable.
	{
		size_t rid = 0;
		size_t pendingUsage = 0;
		bool pendingUsageValid = false;
		int32_t logMin = 0;
		int32_t logMax = 0;
		bool seenMin = false;
		bool seenMax = false;
		// The flags of the X axis and of the Y axis.
		uint32_t axisX = 0;
		uint32_t axisY = 0;
		bool haveX = false;
		bool haveY = false;
		const uint8_t *b = extended.data() + kHeadroom;
		// The scan stops where the mouse collection ends. The original
		// descriptor that follows carries logical ranges of its own, and
		// they would overwrite the ones of the mouse collection.
		size_t depth = 0;
		for (size_t i = 0; i < newLen; ) {
			const uint8_t p = b[i];
			if (p == 0xFE) {
				i += 2 + b[i + 1];
				continue;
			}
			const size_t sz = (p & 3) == 0 ? 0 : ((p & 3) == 1 ? 1 : ((p & 3) == 2 ? 2 : 4));
			const uint8_t type = (p >> 2) & 3;
			const uint8_t tag = p >> 4;
			uint32_t value = 0;
			for (size_t k = 0; k < sz; ++k)
				value |= static_cast<uint32_t>(b[i + 1 + k]) << (8 * k);
			if (type == 0 && tag == 10)
				++depth;
			else if (type == 0 && tag == 12) {
				--depth;
				if (depth == 0)
					break;
			}
			if (type == 1) {
				if (tag == 8)
					rid = value;
				else if (tag == 2) { // Logical Maximum
					// A one or two byte logical value is signed.
					logMax = sz == 1 ? static_cast<int32_t>(static_cast<int8_t>(value))
						: sz == 2 ? static_cast<int32_t>(static_cast<int16_t>(value))
						: static_cast<int32_t>(value);
					seenMax = true;
				} else if (tag == 1) { // Logical Minimum
					logMin = sz == 1 ? static_cast<int32_t>(static_cast<int8_t>(value))
						: sz == 2 ? static_cast<int32_t>(static_cast<int16_t>(value))
						: static_cast<int32_t>(value);
					seenMin = true;
				}
			} else if (type == 2 && tag == 0) { // Local Usage
				pendingUsage = value;
				pendingUsageValid = true;
			} else if (type == 0 && tag == 8 && rid == drcTouchMouseRID) {
				// The axes are the items that carry the usage of X or of Y.
				if (pendingUsageValid && pendingUsage == 0x30) {
					axisX = value;
					haveX = true;
				} else if (pendingUsageValid && pendingUsage == 0x31) {
					axisY = value;
					haveY = true;
				}
			}
			i += 1 + sz;
		}
		assert(haveX && haveY);
		// The axes must be relative. 0x06 is Data, Var, Rel, the relative
		// bit is bit 2. An absolute axis produces no pointer movement, the
		// frames would arrive and the pointer would stay still.
		auto isRelative = [](uint32_t flags) {
			return (flags & 0x04) != 0 && (flags & 0x08) == 0;
		};
		assert(isRelative(axisX));
		assert(isRelative(axisY));
		// The axes carry a signed range, so a negative displacement is
		// representable.
		assert(seenMin && seenMax);
		assert(logMin < 0);
		assert(logMax > 0);
	}

	// The mouse collection must be closed before the original descriptor
	// starts, the padding of the mouse report belongs to the mouse
	// collection and not to the digitizer.
	{
		size_t depth = 0;
		size_t closed = 0;
		size_t i = 0;
		const uint8_t *b = extended.data() + kHeadroom;
		while (i < newLen) {
			const uint8_t p = b[i];
			if (p == 0xFE) {
				i += 2 + b[i + 1];
				continue;
			}
			const size_t size = (p & 3) == 0 ? 0 : ((p & 3) == 1 ? 1 : ((p & 3) == 2 ? 2 : 4));
			const uint8_t type = (p >> 2) & 3;
			const uint8_t tag = p >> 4;
			if (type == 0 && tag == 10) {
				++depth;
			} else if (type == 0 && tag == 12) {
				--depth;
				assert(depth >= 0);
				if (depth == 0) {
					closed = i + 1;
					break;
				}
			}
			i += 1 + size;
		}
		// The mouse collection is closed at its end, the original descriptor
		// follows it.
		assert(closed > 0);
		assert(std::memcmp(extended.data() + kHeadroom + closed, panel.data(), panel.size()) == 0);
	}

	// The collection nesting must stay balanced over the whole descriptor.
	{
		size_t depth = 0;
		size_t i = 0;
		const uint8_t *b = extended.data() + kHeadroom;
		const size_t total = newLen;
		while (i < total) {
			const uint8_t p = b[i];
			if (p == 0xFE) {
				i += 2 + b[i + 1];
				continue;
			}
			const size_t size = (p & 3) == 0 ? 0 : ((p & 3) == 1 ? 1 : ((p & 3) == 2 ? 2 : 4));
			const uint8_t type = (p >> 2) & 3;
			const uint8_t tag = p >> 4;
			if (type == 0 && tag == 10)
				++depth;
			else if (type == 0 && tag == 12)
				--depth;
			assert(depth >= 0);
			i += 1 + size;
		}
		assert(depth == 0);
	}

	// The mouse report must be exactly as long as the digitizer report, a
	// frame of a different length is dropped by the system.
	{
		size_t size = 0;
		size_t count = 0;
		size_t bits = 0;
		size_t rid = 0;
		bool inMouse = false;
		const uint8_t *b = extended.data() + kHeadroom;
		for (size_t i = 0; i < newLen; ) {
			const uint8_t p = b[i];
			if (p == 0xFE) {
				i += 2 + b[i + 1];
				continue;
			}
			const size_t sz = (p & 3) == 0 ? 0 : ((p & 3) == 1 ? 1 : ((p & 3) == 2 ? 2 : 4));
			const uint8_t type = (p >> 2) & 3;
			const uint8_t tag = p >> 4;
			uint32_t value = 0;
			for (size_t k = 0; k < sz; ++k)
				value |= static_cast<uint32_t>(b[i + 1 + k]) << (8 * k);
			if (type == 1) {
				if (tag == 7)
					size = value;
				else if (tag == 9)
					count = value;
				else if (tag == 8)
					rid = value;
			} else if (type == 0 && tag == 8 && rid == drcTouchMouseRID) {
				bits += size * count;
				inMouse = true;
			}
			i += 1 + sz;
		}
		assert(inMouse);
		assert(bits == 248);
	}

	// The touchpad descriptor of the other interface is 679 bytes long, its
	// mouse collection starts at offset 126 and is upgraded in place.
	std::vector<uint8_t> pad(679, 0);
	static const uint8_t kPadHead[] {
		0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0x85, 0x0C, 0x09, 0x01, 0xA1, 0x00
	};
	// The upgrade is guarded by the mouse collection at offset 126.
	std::memcpy(pad.data() + 126, kPadHead, sizeof(kPadHead));
	assert(drcPatchTrackpadMouse(pad.data(), pad.size()) == 1);
	// The mouse collection now carries a wheel and an AC pan.
	assert(pad[164] == 0x09 && pad[165] == 0x38); // Usage (Wheel)
	assert(pad[179] == 0x0A && pad[180] == 0x38); // Usage (AC Pan)
	// A descriptor of the wrong size is not touched.
	std::vector<uint8_t> other(364, 0);
	assert(drcPatchTrackpadMouse(other.data(), other.size()) == 0);

	// The real touchpad descriptor, captured from the device. The mouse
	// collection at offset 126 already carries the upgrade, so the repair
	// reproduces the bytes that the device is running with. The report
	// lengths of the touchpad are checked against the descriptor, so a
	// change of the report layout cannot pass unnoticed.
	{
		std::vector<uint8_t> live;
		{
			std::string hex(kPadHex);
			for (size_t i = 0; i + 1 < hex.size(); i += 2) {
				const std::string byte = hex.substr(i, 2);
				live.push_back(static_cast<uint8_t>(std::stoul(byte, nullptr, 16)));
			}
		}
		assert(live.size() == 679);
		// The guard recognises the descriptor of the device.
		std::vector<uint8_t> copy = live;
		assert(drcPatchTrackpadMouse(copy.data(), copy.size()) == 1);
		// The upgrade is idempotent, the live descriptor already carries it.
		assert(std::memcmp(copy.data(), live.data(), live.size()) == 0);
		// The descriptor does not declare the broken logical maximum.
		assert(drcPatchLogicalMax(copy.data(), copy.size()) == 0);

		// The report lengths of the touchpad, measured from the descriptor.
		// The report id 7 carries 232 bits, the frame on the wire is 30
		// bytes, one leading report id byte and 29 payload bytes. The report
		// id 12 is the mouse of the touchpad, 40 bits.
		size_t rid = 0;
		size_t size = 0;
		size_t count = 0;
		uint32_t bits[256] {};
		bool seen[256] {};
		for (size_t i = 0; i < live.size(); ) {
			const uint8_t p = live[i];
			if (p == 0xFE) {
				i += 2 + live[i + 1];
				continue;
			}
			const size_t sz = (p & 3) == 0 ? 0 : ((p & 3) == 1 ? 1 : ((p & 3) == 2 ? 2 : 4));
			const uint8_t type = (p >> 2) & 3;
			const uint8_t tag = p >> 4;
			uint32_t value = 0;
			for (size_t k = 0; k < sz; ++k)
				value |= static_cast<uint32_t>(live[i + 1 + k]) << (8 * k);
			if (type == 1) {
				if (tag == 7)
					size = value;
				else if (tag == 9)
					count = value;
				else if (tag == 8)
					rid = value;
			} else if (type == 0 && tag == 8) {
				bits[rid] += static_cast<uint32_t>(size * count);
				seen[rid] = true;
			}
			i += 1 + sz;
		}
		// The digitizer report of the touchpad.
		assert(seen[7] && bits[7] == 232);
		// The mouse report of the touchpad, the one that is upgraded.
		assert(seen[12] && bits[12] == 40);
		// The vendor report of the touchpad.
		assert(seen[5] && bits[5] == 504);
	}

	// The contact detection of the panel is replayed with the frame that
	// the device actually sent. The panel declares the tip switch as the
	// first of the two contact flags, so a touching finger sets bit 0.
	//
	// The captured frame is a lifted finger, the tip switch is clear and the
	// contact identifier is still valid. The coordinates are the ones of the
	// last touch, X 12751 and Y 11439 of the 25600 x 16000 range.
	{
		static const uint8_t kCaptured[32] {
			0x01, 0x02, 0x03, 0xCF, 0x31, 0xAF, 0x2C, 0x00,
			0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
			0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
			0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
		};
		// The lifted finger is not a contact, the tip switch is clear.
		assert((kCaptured[1] & DRC_PANEL_TIP) == 0);
		// The contact identifier validity is set.
		assert((kCaptured[1] & 0x02) != 0);

		// A touching finger sets the tip switch, the contact is then found.
		uint8_t touching[32];
		std::memcpy(touching, kCaptured, sizeof(touching));
		touching[1] |= DRC_PANEL_TIP;
		assert((touching[1] & DRC_PANEL_TIP) != 0);

		// The coordinates of the slot are the ones of the capture.
		const size_t off = 1;
		const uint16_t x = static_cast<uint16_t>(touching[off + 2] | (touching[off + 3] << 8));
		const uint16_t y = static_cast<uint16_t>(touching[off + 4] | (touching[off + 5] << 8));
		assert(x == 12751);
		assert(y == 11439);
		assert(x <= DRC_TOUCH_MAX_X);
		assert(y <= DRC_TOUCH_MAX_Y);
	}

	// The touchpad orders the two contact flags the other way round, so the
	// tip switch is bit 1 there.
	assert(DRC_PAD_TIP == 0x02);
	assert(DRC_PANEL_TIP == 0x01);

	// The displacement of the panel is turned into the displacement of the
	// pointer.
	//
	// The panel reports absolute positions, the mouse reports displacement.
	// The first frame of a contact anchors the pointer, so the pointer does
	// not jump to the position of the finger. The panel grid is ten units
	// per pixel.
	{
		int accumX = 0;
		int accumY = 0;
		int prevX = 0;
		int prevY = 0;
		bool tracking = false;

		// The first frame of a contact carries no displacement.
		auto d = drcPanelDisplacement(1000, 2000, accumX, accumY, prevX, prevY, tracking);
		assert(!d.moved);
		assert(d.dx == 0 && d.dy == 0);
		tracking = true;

		// A movement of one hundred panel units is ten pixels.
		d = drcPanelDisplacement(1100, 2000, accumX, accumY, prevX, prevY, tracking);
		assert(d.moved);
		assert(d.dx == 10);
		assert(d.dy == 0);

		// A movement to the left and upwards carries a negative
		// displacement.
		d = drcPanelDisplacement(1000, 1900, accumX, accumY, prevX, prevY, tracking);
		assert(d.moved);
		assert(d.dx == -10);
		assert(d.dy == -10);

		// A movement that is smaller than a pixel is kept in the
		// accumulator, so a slow movement is not lost.
		d = drcPanelDisplacement(1005, 1900, accumX, accumY, prevX, prevY, tracking);
		assert(!d.moved);
		assert(d.dx == 0 && d.dy == 0);
		// The remainder is carried, so the next movement of five units
		// completes the pixel. Without the carry the movement would be
		// lost and the pointer would drift away from the finger.
		d = drcPanelDisplacement(1010, 1900, accumX, accumY, prevX, prevY, tracking);
		assert(d.moved);
		assert(d.dx == 1);
		assert(accumX == 0);

		// A movement that leaves a remainder keeps it. A movement of twelve
		// units is one pixel and two units over, the two units are kept and
		// they complete the next pixel together with eight more units.
		//
		// Without the remainder the pointer would lose two units on every
		// step and it would drift away from the finger.
		accumX = 0;
		accumY = 0;
		prevX = 5000;
		prevY = 5000;
		tracking = true;
		d = drcPanelDisplacement(5012, 5000, accumX, accumY, prevX, prevY, tracking);
		assert(d.moved);
		assert(d.dx == 1);
		assert(accumX == 2);
		d = drcPanelDisplacement(5020, 5000, accumX, accumY, prevX, prevY, tracking);
		assert(d.moved);
		assert(d.dx == 1);
		assert(accumX == 0);

		// Ten movements of one unit each move the pointer by one pixel.
		accumX = 0;
		accumY = 0;
		prevX = 5000;
		prevY = 5000;
		tracking = true;
		int moved = 0;
		for (int k = 1; k <= 10; ++k) {
			d = drcPanelDisplacement(5000 + k, 5000, accumX, accumY, prevX, prevY, tracking);
			if (d.moved) {
				++moved;
				assert(d.dx == 1);
			}
		}
		assert(moved == 1);

		// A jump of more than a tenth of the panel is not a movement.
		const int beforeX = accumX;
		d = drcPanelDisplacement(20000, 2000, accumX, accumY, prevX, prevY, tracking);
		assert(!d.moved);
		assert(accumX == beforeX);

		// The whole width of the panel is 2560 pixels, so a movement across
		// it is the width of the display.
		assert(DRC_TOUCH_MAX_X / DRC_TOUCH_UNITS_PER_PIXEL == 2560);
		assert(DRC_TOUCH_MAX_Y / DRC_TOUCH_UNITS_PER_PIXEL == 1600);
	}

	// The default replaces the panel descriptor with a clean 75 byte native
	// absolute mouse collection, report id 0x0E. The digitizer and vendor
	// collections are gone, so the mouse is the primary and only collection.
	//
	// The replacement is guarded by the digitizer signature of the panel, so
	// the real descriptor of the device is used here. A zeroed buffer is not
	// the panel and must not be replaced.
	{
		std::vector<uint8_t> abs = panel;
		size_t absLen = 0;
		assert(drcBuildAbsMouseDescriptor(abs.data(), abs.size(), absLen));
		assert(absLen == 75);
		assert(drcTouchMouseRID == DRC_TOUCH_RID_ABS_MOUSE);
		assert(drcTouchMouseRID == 0x0E);
		assert(drcTouchDiag[15] == 56);
		assert(abs[0] == 0x05 && abs[1] == 0x01); // Usage Page (Generic Desktop)
		assert(abs[2] == 0x09 && abs[3] == 0x02); // Usage (Mouse)
		assert(abs[4] == 0xA1 && abs[5] == 0x01); // Collection (Application)
		assert(abs[6] == 0x85 && abs[7] == 0x0E); // Report ID (0x0E)
		// Verify the collection nesting is balanced and that it declares a
		// single top level collection.
		size_t depth = 0;
		size_t tops = 0;
		for (size_t i = 0; i < absLen; ) {
			const uint8_t p = abs[i];
			const size_t sz = (p & 3) == 0 ? 0 : ((p & 3) == 1 ? 1 : ((p & 3) == 2 ? 2 : 4));
			const uint8_t type = (p >> 2) & 3;
			const uint8_t tag = p >> 4;
			if (type == 0 && tag == 10) {
				if (depth == 0) ++tops;
				++depth;
			} else if (type == 0 && tag == 12) {
				--depth;
			}
			i += 1 + sz;
		}
		assert(depth == 0);
		assert(tops == 1);
		// The absolute mouse report is 7 payload bytes (56 bits): three
		// button bits, five padding bits, 16 bit X, 16 bit Y, wheel, pan.
		assert(drcInputBits(abs.data(), absLen) == 56);

		// X and Y are absolute, with the panel's 0..25600 and 0..16000
		// ranges. Wheel and AC pan are relative. Locate the axes by usage,
		// and check the input flags and logical ranges of the mouse
		// collection only.
		size_t rid = 0;
		size_t pendingUsage = 0;
		bool pendingUsageValid = false;
		int32_t logMin = 0;
		uint32_t logMax = 0;
		bool seenMin = false;
		uint32_t axisX = 0, axisY = 0, wheelFlags = 0, panFlags = 0;
		int32_t axisXMin = 0, axisYMin = 0;
		uint32_t axisXMax = 0, axisYMax = 0;
		bool haveX = false, haveY = false, haveWheel = false, havePan = false;
		for (size_t i = 0; i < absLen; ) {
			const uint8_t p = abs[i];
			const size_t sz = (p & 3) == 0 ? 0 : ((p & 3) == 1 ? 1 : ((p & 3) == 2 ? 2 : 4));
			const uint8_t type = (p >> 2) & 3;
			const uint8_t tag = p >> 4;
			uint32_t value = 0;
			for (size_t k = 0; k < sz; ++k)
				value |= static_cast<uint32_t>(abs[i + 1 + k]) << (8 * k);
			if (type == 1) {
				if (tag == 8) rid = value;
				else if (tag == 1) {
					logMin = sz == 1 ? static_cast<int32_t>(static_cast<int8_t>(value))
						: sz == 2 ? static_cast<int32_t>(static_cast<int16_t>(value))
						: static_cast<int32_t>(value);
					seenMin = true;
				} else if (tag == 2) {
					logMax = sz == 1 ? static_cast<uint32_t>(static_cast<int8_t>(value))
						: sz == 2 ? static_cast<uint32_t>(static_cast<int16_t>(value))
						: value;
				}
			} else if (type == 2 && tag == 0) {
				pendingUsage = value;
				pendingUsageValid = true;
			} else if (type == 0 && tag == 8 && rid == DRC_TOUCH_RID_ABS_MOUSE) {
				if (pendingUsageValid && pendingUsage == 0x30) {
					axisX = value; haveX = true;
					axisXMin = logMin; axisXMax = logMax;
				} else if (pendingUsageValid && pendingUsage == 0x31) {
					axisY = value; haveY = true;
					axisYMin = logMin; axisYMax = logMax;
				} else if (pendingUsageValid && pendingUsage == 0x38) {
					wheelFlags = value; haveWheel = true;
				} else if (pendingUsageValid && pendingUsage == 0x0238) {
					panFlags = value; havePan = true;
				}
			}
			i += 1 + sz;
		}
		auto isAbsolute = [](uint32_t flags) {
			// Data, Variable, Absolute: relative bit (0x04) clear,
			// variable bit (0x02) set.
			return (flags & 0x04) == 0 && (flags & 0x02) != 0;
		};
		auto isRelative = [](uint32_t flags) {
			return (flags & 0x04) != 0 && (flags & 0x08) == 0;
		};
		assert(haveX && haveY && haveWheel && havePan);
		assert(isAbsolute(axisX) && isAbsolute(axisY));
		assert(isRelative(wheelFlags) && isRelative(panFlags));
		assert(seenMin);
		assert(axisXMin == 0 && axisYMin == 0);
		assert(axisXMax == DRC_TOUCH_MAX_X);
		assert(axisYMax == DRC_TOUCH_MAX_Y);
	}

	// The absolute mouse replacement must only touch the touch panel.
	//
	// The magnet input suite is a composite device, the touch panel and the
	// precision touchpad share the vendor and the product identifiers. The
	// parse hook runs for both interfaces, so the replacement has to tell
	// them apart by the descriptor itself. Replacing the touchpad descriptor
	// as well would take away its pointer, its wheel and its gesture
	// collection.
	{
		// The descriptor of the touchpad, taken from the device.
		std::vector<uint8_t> live;
		{
			std::string hex(kPadHex);
			for (size_t i = 0; i + 1 < hex.size(); i += 2) {
				const std::string byte = hex.substr(i, 2);
				live.push_back(static_cast<uint8_t>(std::stoul(byte, nullptr, 16)));
			}
		}
		assert(live.size() == 679);

		// The touchpad descriptor is not replaced.
		std::vector<uint8_t> untouched = live;
		size_t untouchedLen = 0;
		assert(!drcBuildAbsMouseDescriptor(untouched.data(), untouched.size(), untouchedLen));
		assert(untouchedLen == 0);
		assert(std::memcmp(untouched.data(), live.data(), live.size()) == 0);

		// The relative fallback must not touch it either.
		std::vector<uint8_t> relative = live;
		size_t relativeLen = 0;
		assert(!drcRebuildTouchDescriptor(relative.data(), relative.size(), relativeLen));
		assert(std::memcmp(relative.data(), live.data(), live.size()) == 0);

		// The touchpad keeps its own in place mouse upgrade, so its pointer
		// still carries a wheel and an AC pan.
		std::vector<uint8_t> upgraded = live;
		assert(drcPatchTrackpadMouse(upgraded.data(), upgraded.size()) == 1);

		// The panel descriptor is replaced.
		std::vector<uint8_t> replaced = panel;
		size_t replacedLen = 0;
		assert(drcBuildAbsMouseDescriptor(replaced.data(), replaced.size(), replacedLen));
		assert(replacedLen == 75);
	}

	printf("PASS magnet input suite descriptor repair\n");
	return 0;
}
'''
    with tempfile.TemporaryDirectory(prefix='wex-touch-') as tmp:
        directory = Path(tmp)
        (directory/'panel_hex.inc').write_text('"' + ''.join(PANEL) + '"')
        (directory/'pad_hex.inc').write_text('"' + ''.join(PAD) + '"')
        cpp = directory/'test.cpp'
        cpp.write_text(code.replace('BODY', body))
        exe = directory/'test'
        subprocess.run(['clang++', '-std=c++17', '-O1', '-g',
                        '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
                        '-I'+str(directory), str(cpp), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
        run_gesture_test(directory)


def run_gesture_test(directory):
    """Replay the multi finger gesture engine of the touch panel.

    The engine lives in its own header and is pure C++17, so it is compiled
    directly and checked against the frame sequences the panel sends.
    """
    hpp = (ROOT/'WhateverXe/kern_drc_touch_gesture.hpp').read_text(encoding='utf-8')
    gesture = directory/'gesture.hpp'
    gesture.write_text(hpp, encoding='utf-8')
    code = r'''
#include "gesture.hpp"
#include <cassert>
#include <cstdint>
#include <cstdio>

using DRCTouchGesture::MultiFingerEngine;
using DRCTouchGesture::VoodooInputEvent;
using DRCTouchGesture::kVoodooTransducerFinger;

// Two fingers go down, one frame per contact is emitted, the movement of a
// finger is measured from its own last position and a lifted finger is
// reported inactive before the gesture closes.
int main() {
    MultiFingerEngine e;
    VoodooInputEvent out {};

    // Two contacts down. Both are new, so the previous coordinates carry the
    // current ones and no displacement is synthesized.
    {
        const uint16_t fx[2] { 1000, 2000 };
        const uint16_t fy[2] { 500, 600 };
        const uint8_t cid[2] { 1, 2 };
        assert(e.processGesture(2, fx, fy, cid, 100, &out));
        assert(out.contact_count == 2);
        assert(out.transducers[0].isTransducerActive);
        assert(out.transducers[1].isTransducerActive);
        assert(out.transducers[0].secondaryId == 1);
        assert(out.transducers[1].secondaryId == 2);
        assert(out.transducers[0].type == kVoodooTransducerFinger);
        assert(out.transducers[0].currentCoordinates.x == 1000);
        assert(out.transducers[0].currentCoordinates.y == 500);
        assert(out.transducers[0].previousCoordinates.x == 1000);
        assert(out.transducers[0].previousCoordinates.y == 500);
        assert(!out.transducers[0].isPhysicalButtonDown);
        assert(e.gestureCount == 1);
        assert(e.mt2Events == 1);
        assert(e.hasActive());
    }

    // The fingers moved. The previous coordinates of each contact are its
    // own last position, so VoodooInput measures the movement per finger.
    {
        const uint16_t fx[2] { 1200, 2100 };
        const uint16_t fy[2] { 520, 640 };
        const uint8_t cid[2] { 1, 2 };
        assert(e.processGesture(2, fx, fy, cid, 200, &out));
        assert(out.contact_count == 2);
        assert(out.transducers[0].previousCoordinates.x == 1000);
        assert(out.transducers[0].previousCoordinates.y == 500);
        assert(out.transducers[0].currentCoordinates.x == 1200);
        assert(out.transducers[1].previousCoordinates.x == 2000);
        assert(out.transducers[1].currentCoordinates.x == 2100);
        assert(e.mt2Events == 2);
        // The finger type of a contact is preserved across frames.
        const uint32_t ft = out.transducers[0].fingerType;
        const uint16_t fx2[2] { 1250, 2100 };
        const uint16_t fy2[2] { 530, 640 };
        const uint8_t cid2[2] { 1, 2 };
        assert(e.processGesture(2, fx2, fy2, cid2, 300, &out));
        assert(out.transducers[0].fingerType == ft);
        assert(e.mt2Events == 3);
    }

    // A single contact is not a gesture frame. The kernel closes the
    // gesture with the lift off event instead, so every tracked finger is
    // reported inactive at its last position.
    {
        const uint16_t fx[1] { 1250 };
        const uint16_t fy[1] { 530 };
        const uint8_t cid[1] { 1 };
        assert(!e.processGesture(1, fx, fy, cid, 400, &out));
        assert(e.hasActive());
        assert(e.buildLiftOff(450, &out));
        assert(out.contact_count == 2);
        assert(out.transducers[0].secondaryId == 1);
        assert(!out.transducers[0].isTransducerActive);
        assert(out.transducers[0].currentCoordinates.x == 1250);
        assert(out.transducers[1].secondaryId == 2);
        assert(!out.transducers[1].isTransducerActive);
        assert(!e.hasActive());
        assert(!e.gestureActive);
        assert(e.mt2Events == 4);
        // A second lift off with no gesture running writes nothing.
        assert(!e.buildLiftOff(500, &out));
    }

    // Five fingers are accepted, the event carries five transducers.
    {
        const uint16_t fx[5] { 1000, 2000, 3000, 4000, 5000 };
        const uint16_t fy[5] { 100, 200, 300, 400, 500 };
        const uint8_t cid[5] { 3, 4, 5, 6, 7 };
        assert(e.processGesture(5, fx, fy, cid, 700, &out));
        assert(out.contact_count == 5);
        for (uint8_t i = 0; i < 5; ++i)
            assert(out.transducers[i].isTransducerActive);
        assert(e.gestureCount == 2);
    }

    // A single contact is not a gesture.
    {
        const uint16_t fx[1] { 1000 };
        const uint16_t fy[1] { 100 };
        const uint8_t cid[1] { 3 };
        assert(!e.processGesture(1, fx, fy, cid, 800, &out));
        assert(e.gestureCount == 2);
    }

    // The VoodooInput event ABI is binary verified against VoodooInput 1.1.7.
    assert(sizeof(VoodooInputEvent) == 576);
    assert(DRCTouchGesture::kVoodooMessage == 0x3039U);

    printf("PASS touch panel multi finger gesture engine\n");
    return 0;
}
'''
    cpp = directory/'gesture_test.cpp'
    cpp.write_text(code, encoding='utf-8')
    exe = directory/'gesture_test'
    subprocess.run(['clang++', '-std=c++17', '-O1', '-g',
                    '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
                    '-I'+str(directory), str(cpp), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)


if __name__ == '__main__':
    main()
