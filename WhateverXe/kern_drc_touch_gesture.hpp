//
//  kern_drc_touch_gesture.hpp
//  WhateverXe
//
//  Pure C++17 (host-testable, no kernel header dependencies) multi finger
//  gesture engine of the touch panel. Ported from the hybrid touchscreen
//  engine of the Huawei MateBook E 2023 project, reduced to the multi finger
//  part: the single finger behaviour stays the absolute mouse of 0.8.11, and
//  two to five contacts are handed to VoodooInput as an Apple Magic Trackpad 2
//  so the system provides the multi finger gestures.
//
//  Copyright © 2026 DRC-WXX Hackintosh project.
//

#ifndef kern_drc_touch_gesture_hpp
#define kern_drc_touch_gesture_hpp

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace DRCTouchGesture {

// Logical maximums of the touch panel.
static constexpr uint32_t kPanelMaxX = 25600U;
static constexpr uint32_t kPanelMaxY = 16000U;

// Binary verified VoodooInput 1.1.7 ABI (Apple Magic Trackpad 2 simulator).
static constexpr uint32_t kVoodooMessage = 0x3039U;
static constexpr uint8_t kVoodooMaxTransducers = 10U;

enum VoodooMt2FingerType : uint32_t {
    kMt2FingerUndef = 0,
    kMt2FingerThumb = 1,
    kMt2FingerIndex = 2,
    kMt2FingerMiddle = 3,
    kMt2FingerRing = 4,
    kMt2FingerLittle = 5,
};

enum VoodooTransducerType : uint32_t {
    kVoodooTransducerNone = 0,
    kVoodooTransducerFinger = 1,
};

struct VoodooInputCoordinates {
    uint32_t x;
    uint32_t y;
    uint8_t pressure;
    uint8_t width;
    uint8_t pad[2];
};

struct VoodooInputTransducer {
    uint64_t timestamp;
    uint32_t fingerType;
    uint32_t secondaryId;
    uint32_t type;
    bool isValid;
    bool isPhysicalButtonDown;
    bool isTransducerActive;
    bool supportsPressure;
    VoodooInputCoordinates currentCoordinates;
    VoodooInputCoordinates previousCoordinates;
    uint64_t reserved;
};

struct VoodooInputEvent {
    uint8_t contact_count;
    uint8_t pad[7];
    uint64_t timestamp;
    VoodooInputTransducer transducers[kVoodooMaxTransducers];
};

#ifdef __cplusplus
static_assert(sizeof(VoodooInputCoordinates) == 12, "VoodooInputCoordinates size mismatch");
static_assert(sizeof(VoodooInputTransducer) == 0x38, "VoodooInputTransducer size mismatch");
static_assert(sizeof(VoodooInputEvent) == 576, "VoodooInputEvent size mismatch");
#endif

static inline uint32_t defaultMt2FingerType(unsigned index) {
    static constexpr uint32_t kCycle[5] = {
        kMt2FingerIndex, kMt2FingerMiddle, kMt2FingerRing, kMt2FingerLittle, kMt2FingerThumb
    };
    return kCycle[index % 5U];
}

static inline uint32_t clampU32(uint32_t v, uint32_t lo, uint32_t hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

// One tracked finger of the previous frame, so a lifted finger is reported
// cleanly and the movement of a finger is measured from its own last
// position.
struct TrackedMt2Finger {
    uint8_t id;
    uint32_t fingerType;
    uint32_t x;
    uint32_t y;
};

/**
 *  Multi finger state of the touch panel.
 *
 *  The single finger behaviour stays outside of this engine, it is the
 *  absolute mouse. The engine only tracks a gesture while two or more
 *  contacts are down, and it emits the VoodooInput events of that gesture:
 *
 *    - while two or more contacts are down, one event per frame that carries
 *      the current position of every finger and marks the fingers that lifted
 *      since the last frame as inactive,
 *    - a final lift off event when the last finger of the gesture left the
 *      surface.
 *
 *  While a gesture runs, the caller suppresses the absolute mouse frames,
 *  so the pointer does not jump and the scroll of the fingers is interpreted
 *  by VoodooInput instead of the mouse wheel.
 */
class MultiFingerEngine {
public:
    TrackedMt2Finger prev[kVoodooMaxTransducers] {};
    uint8_t prevCount = 0;
    bool gestureActive = false;

    // Gesture telemetry.
    uint32_t gestureCount = 0;
    uint32_t mt2Events = 0;

    void reset() {
        prevCount = 0;
        gestureActive = false;
    }

    bool hasActive() const { return prevCount > 0; }

    /**
     *  Feed one frame with two or more contacts.
     *
     *  fx / fy carry the panel coordinates of the contacts, cid their
     *  contact identifiers. The rotation is already applied by the caller.
     *
     *  Returns true when an event was written to out, and it must be
     *  dispatched to the VoodooInput nub.
     */
    bool processGesture(int n, const uint16_t *fx, const uint16_t *fy, const uint8_t *cid,
        uint64_t nowAbs, VoodooInputEvent *out) {
        if (!out || n < 2)
            return false;

        const bool hadGesture = gestureActive;
        if (!hadGesture) {
            gestureActive = true;
            ++gestureCount;
            prevCount = 0;
        }

        memset(out, 0, sizeof(*out));
        out->timestamp = nowAbs;

        const uint8_t curCount = static_cast<uint8_t>(n < kVoodooMaxTransducers ? n : kVoodooMaxTransducers);
        TrackedMt2Finger nextPrev[kVoodooMaxTransducers] {};
        uint8_t nextPrevCount = 0;
        uint8_t outIdx = 0;

        for (uint8_t i = 0; i < curCount; ++i) {
            const uint32_t x = fx[i];
            const uint32_t y = fy[i];
            uint32_t prevX = x;
            uint32_t prevY = y;
            uint32_t ftype = defaultMt2FingerType(i);
            for (uint8_t p = 0; p < prevCount; ++p) {
                if (prev[p].id == cid[i]) {
                    prevX = prev[p].x;
                    prevY = prev[p].y;
                    ftype = prev[p].fingerType;
                    break;
                }
            }

            VoodooInputTransducer &t = out->transducers[outIdx++];
            t.timestamp = nowAbs;
            t.fingerType = ftype;
            t.secondaryId = cid[i];
            t.type = kVoodooTransducerFinger;
            t.isValid = true;
            t.isPhysicalButtonDown = false;
            t.isTransducerActive = true;
            t.supportsPressure = false;
            t.currentCoordinates.x = x;
            t.currentCoordinates.y = y;
            t.previousCoordinates.x = prevX;
            t.previousCoordinates.y = prevY;

            nextPrev[nextPrevCount++] = { cid[i], ftype, x, y };
        }

        // A finger that lifted since the last frame is reported once, marked
        // inactive, so VoodooInput sees the lift instead of a vanished
        // finger.
        for (uint8_t p = 0; p < prevCount && outIdx < kVoodooMaxTransducers; ++p) {
            bool stillDown = false;
            for (uint8_t i = 0; i < curCount; ++i) {
                if (cid[i] == prev[p].id) {
                    stillDown = true;
                    break;
                }
            }
            if (!stillDown) {
                VoodooInputTransducer &t = out->transducers[outIdx++];
                t.timestamp = nowAbs;
                t.fingerType = prev[p].fingerType;
                t.secondaryId = prev[p].id;
                t.type = kVoodooTransducerFinger;
                t.isValid = true;
                t.isPhysicalButtonDown = false;
                t.isTransducerActive = false;
                t.supportsPressure = false;
                t.currentCoordinates.x = prev[p].x;
                t.currentCoordinates.y = prev[p].y;
                t.previousCoordinates = t.currentCoordinates;
            }
        }

        out->contact_count = outIdx;
        for (uint8_t i = 0; i < nextPrevCount; ++i)
            prev[i] = nextPrev[i];
        prevCount = nextPrevCount;
        if (outIdx > 0)
            ++mt2Events;
        return outIdx > 0;
    }

    /**
     *  Build the final lift off event of a gesture. Returns true when an
     *  event was written, false when no gesture was running.
     */
    bool buildLiftOff(uint64_t nowAbs, VoodooInputEvent *out) {
        if (!out || prevCount == 0)
            return false;
        memset(out, 0, sizeof(*out));
        out->timestamp = nowAbs;
        out->contact_count = prevCount;
        for (uint8_t i = 0; i < prevCount; ++i) {
            VoodooInputTransducer &t = out->transducers[i];
            t.timestamp = nowAbs;
            t.fingerType = prev[i].fingerType;
            t.secondaryId = prev[i].id;
            t.type = kVoodooTransducerFinger;
            t.isValid = true;
            t.isPhysicalButtonDown = false;
            t.isTransducerActive = false;
            t.supportsPressure = false;
            t.currentCoordinates.x = prev[i].x;
            t.currentCoordinates.y = prev[i].y;
            t.previousCoordinates = t.currentCoordinates;
        }
        ++mt2Events;
        prevCount = 0;
        gestureActive = false;
        return true;
    }
};

} // namespace DRCTouchGesture

#endif /* kern_drc_touch_gesture_hpp */
