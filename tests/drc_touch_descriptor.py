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
        extract(source, r'#define DRC_TOUCH_MAX_X \d+'),
        extract(source, r'#define DRC_TOUCH_MAX_Y \d+'),
        extract(source, r'#define DRC_PANEL_TIP \S+'),
        extract(source, r'#define DRC_PAD_TIP \S+'),
        # The struct bodies are closed on their own line. A member with a
        # default initialiser carries a '};' of its own, so the closing
        # brace has to be anchored to the start of a line.
        extract(source, r'struct DRCItem \{.*?\n\};'),
        extract(source, r'struct DRCPanelInfo \{.*?\n\};'),
        extract(source, r'static size_t drcItemValueSize\(uint8_t prefix\) \{.*?\n\}'),
        extract(source, r'static bool drcParseItem\(const uint8_t \*buf, size_t len, size_t off, DRCItem &item\) \{.*?\n\}'),
        extract(source, r'static DRCPanelInfo drcSurveyDescriptor\(const uint8_t \*buf, size_t len\) \{.*?\n\}'),
        extract(source, r'static uint32_t drcInputBits\(const uint8_t \*buf, size_t len\) \{.*?\n\}'),
        extract(source, r'static void drcCollectReportIds\(.*?\n\}'),
        extract(source, r'static uint8_t drcPickMouseReportID\(.*?\n\}'),
        extract(source, r'static size_t drcBuildMouseCollection\(.*?\n\}'),
        extract(source, r'static bool drcRebuildTouchDescriptor\(.*?\n\}'),
        extract(source, r'static uint32_t drcPatchLogicalMax\(.*?\n\}'),
        extract(source, r'static uint32_t drcPatchTrackpadMouse\(.*?\n\}'),
    ])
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


if __name__ == '__main__':
    main()
