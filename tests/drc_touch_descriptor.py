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

static uint32_t drcTouchDiag[16] {};
static uint8_t drcTouchMouseRID = 0;

BODY

// The descriptor of the touch panel, taken from the device.
static const char *kPanelHex =
#include "panel_hex.inc"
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

	// The descriptor is extended with an absolute mouse collection, the
	// original descriptor is preserved. The production caller hands the
	// repair a buffer with room for the appended collection, so the replay
	// reserves the same headroom here.
	std::vector<uint8_t> extended(panel.size() + 96, 0);
	std::memcpy(extended.data(), panel.data(), panel.size());
	size_t newLen = panel.size();
	assert(drcRebuildTouchDescriptor(extended.data(), panel.size(), newLen));
	assert(newLen > panel.size());
	assert(std::equal(panel.begin(), panel.end(), extended.begin()));
	// The new collection uses a report id the device does not use yet.
	assert(drcTouchMouseRID == 0x0D);
	// The digitizer input report is unchanged by the repair.
	const auto after = drcSurveyDescriptor(extended.data(), newLen);
	assert(after.found && after.hasMaxX && after.hasMaxY);
	assert(after.reportBits == 248);
	// The appended collection describes the synthesised mouse report.
	assert(drcInputBits(extended.data() + panel.size(), newLen - panel.size()) == 248);
	assert(drcTouchDiag[15] == 248);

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

	printf("PASS magnet input suite descriptor repair\n");
	return 0;
}
'''
    with tempfile.TemporaryDirectory(prefix='wex-touch-') as tmp:
        directory = Path(tmp)
        (directory/'panel_hex.inc').write_text('"' + ''.join(PANEL) + '"')
        cpp = directory/'test.cpp'
        cpp.write_text(code.replace('BODY', body))
        exe = directory/'test'
        subprocess.run(['clang++', '-std=c++17', '-O1', '-g',
                        '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
                        '-I'+str(directory), str(cpp), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == '__main__':
    main()
