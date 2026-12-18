//
//  kern_drc_installer.inc
//  WhateverXe
//
//  The DRC-WXX display patch set adds three installers to the upstream
//  kext load path: the boot register snapshot, the accelerator transaction
//  routes and the framebuffer transaction routes.
//
//  Each of them lives in its own noinline helper. The upstream installers
//  already carry a large reviewed stack frame, and the debug build does not
//  let the optimiser drop the route tables, so keeping the tables in the
//  caller pushed processTGLAccelerator past its frame budget.
//
//  The helpers take their inputs as ordinary arguments. On x86_64 the
//  arguments travel in registers, so the caller frame does not grow with
//  the argument count. The helpers are therefore reentrant and do not need
//  file scope scratch registers.
//
//  The content is included from kern_xe.cpp, after the DRC wrappers and
//  the original function pointers they use are defined.
//

// The boot snapshot and the diagnostic readout of the DSI port.
//
// The snapshot is taken once, while the MMIO map of the display pipe is
// still writable. The diagnostic properties are published so the panel
// state can be read back after boot.
static __attribute__((noinline)) void drcPublishBootState(IOPCIDevice *pci, volatile uint8_t *base) {
	static const uint32_t drcRegs[] {
		0x70008, 0x6001C, 0x70040, 0x70180, 0x70188, 0x7018C, 0x70190, 0x7019C, 0x701A4, 0x701AC, 0x7017C,
		0x7B008, 0x7B808, 0x6B000, 0x6B00C, 0x6B030, 0x6B034, 0x6B0D4, 0x6B0D8, 0x6B400, 0x6B404,
		0x6B800, 0x6B80C, 0x6B830, 0x6B834, 0x6B8D4, 0x6B8D8, 0x6BC00, 0x6BC04,
		0x45400, 0x45404, 0x45450, 0x45454, 0x46000, 0x46010, 0x46014, 0x46070,
		0xC8250, 0xC8254, 0xC8258
	};
	auto snap = static_cast<uint32_t *>(IOMalloc(sizeof(drcRegs) * 2));
	if (snap) {
		for (unsigned i = 0; i < arrsize(drcRegs); ++i) {
			snap[2 * i] = drcRegs[i];
			snap[2 * i + 1] = *reinterpret_cast<volatile uint32_t *>(base + drcRegs[i]);
		}
		pci->setProperty("DRCBootDSISnapshot", snap, sizeof(drcRegs) * 2);
		IOFree(snap, sizeof(drcRegs) * 2);
	}
	const uint32_t transDsi0 = *reinterpret_cast<volatile uint32_t *>(base + 0x7B008);
	const uint32_t pipeSrcA = *reinterpret_cast<volatile uint32_t *>(base + 0x6001C);
	drcBootDDI = *reinterpret_cast<volatile uint32_t *>(base + 0x45454);
	drcBootDPCLKA = *reinterpret_cast<volatile uint32_t *>(base + 0x164280);
	drcDsiLive = ((transDsi0 & 0xC0000000U) == 0xC0000000U && pipeSrcA == 0x09FF063FU);
	IORegistryEntry::getRegistryRoot()->setProperty("DRCDSILive", drcDsiLive);
	if (auto tr = OSSerializer::forTarget(nullptr, drcStage2TraceSerialize)) {
		IORegistryEntry::getRegistryRoot()->setProperty("DRCStage2Trace", tr);
		tr->release();
	}
	if (auto fd = OSSerializer::forTarget(nullptr, drcFlipDiagSerialize)) {
		IORegistryEntry::getRegistryRoot()->setProperty("DRCFlipDiag", fd);
		fd->release();
	}
	if (auto igd = OSSerializer::forTarget(nullptr, drcIGPipeDiagSerialize)) {
		IORegistryEntry::getRegistryRoot()->setProperty("DRCIGPipeDiag", igd);
		igd->release();
	}
	if (auto ecs = OSSerializer::forTarget(nullptr, drcECStatsSerialize)) {
		IORegistryEntry::getRegistryRoot()->setProperty("DRCECUnlock", ecs);
		ecs->release();
	}
	if (auto pt = OSSerializer::forTarget(nullptr, drcPowerTelemetrySerialize)) {
		IORegistryEntry::getRegistryRoot()->setProperty("DRCPowerTelemetry", pt);
		pt->release();
	}
	if (auto ecd = OSSerializer::forTarget(nullptr, drcECDumpSerialize)) {
		IORegistryEntry::getRegistryRoot()->setProperty("DRCECDump", ecd);
		ecd->release();
	}
	if (auto bld = OSSerializer::forTarget(nullptr, drcBLDiagSerialize)) {
		IORegistryEntry::getRegistryRoot()->setProperty("DRCBacklightDiag", bld);
		bld->release();
	}
	if (auto hidd = OSSerializer::forTarget(nullptr, drcHIDDiagSerialize)) {
		IORegistryEntry::getRegistryRoot()->setProperty("DRCHIDFix", hidd);
		hidd->release();
	}
	if (auto usbp = OSSerializer::forTarget(nullptr, drcUSBPipeSerialize)) {
		IORegistryEntry::getRegistryRoot()->setProperty("DRCUSBPipe", usbp);
		usbp->release();
	}
	if (auto pcomp = OSSerializer::forTarget(nullptr, drcPipeCompSerialize)) {
		IORegistryEntry::getRegistryRoot()->setProperty("DRCPipeComp", pcomp);
		pcomp->release();
	}
	if (auto urst = OSSerializer::forTarget(nullptr, drcUSBResetSerialize)) {
		IORegistryEntry::getRegistryRoot()->setProperty("DRCUSBReset", urst);
		urst->release();
	}
	if (auto cfgd = OSSerializer::forTarget(nullptr, drcCfgDescSerialize)) {
		IORegistryEntry::getRegistryRoot()->setProperty("DRCUSBCfgDesc", cfgd);
		cfgd->release();
	}
	if (auto pprb = OSSerializer::forTarget(nullptr, drcPipeProbeSerialize)) {
		IORegistryEntry::getRegistryRoot()->setProperty("DRCPipeProbe", pprb);
		pprb->release();
	}
	if (auto xhd = OSSerializer::forTarget(nullptr, drcXHCIDumpSerialize)) {
		IORegistryEntry::getRegistryRoot()->setProperty("DRCXHCIDump", xhd);
		xhd->release();
	}
	if (auto audd = OSSerializer::forTarget(nullptr, drcAudioDiagSerialize)) {
		IORegistryEntry::getRegistryRoot()->setProperty("DRCAudioRemap", audd);
		audd->release();
	}
	if (auto pwrd = OSSerializer::forTarget(nullptr, drcPowerDiagSerialize)) {
		IORegistryEntry::getRegistryRoot()->setProperty("DRCPowerDiag", pwrd);
		pwrd->release();
	}
	// Stage 4V: disable xHCI periodic dump timer (forensics complete)
	(void)drcXHCIDumpTick;
	// Stage 4T: disable automatic port reset timer (already captured full XHC20 enum)
	(void)drcPortResetTick;
	if (!drcECTimer && !checkKernelArgument("-wex-no-ec")) {
		drcECTimer = thread_call_allocate(drcECWatchdogTick, nullptr);
		if (drcECTimer) {
			uint64_t deadline = 0;
			clock_interval_to_deadline(2000, kMillisecondScale, &deadline);
			thread_call_enter_delayed(drcECTimer, deadline);
		}
	}
	// Stage 1C: 100% read-only live HPD + DSI MMIO serializer (uses retained tglTCBootstrap.base)
	if (auto liveHpd = OSSerializer::forTarget(nullptr, drcLiveHPDSerialize)) {
		IORegistryEntry::getRegistryRoot()->setProperty("DRCLiveHPD", liveHpd);
		liveHpd->release();
	}
	if (auto liveIomr = OSSerializer::forTarget(nullptr, drcLiveIOMRSerialize)) {
		IORegistryEntry::getRegistryRoot()->setProperty("DRCLiveIOMR", liveIomr);
		liveIomr->release();
	}
	if (auto live = OSSerializer::forTarget(nullptr, [](void *, void *, OSSerialize *s) -> bool {
		extern uint32_t drcDSIWLog[130];
		auto d = OSData::withBytes(drcDSIWLog, sizeof(drcDSIWLog));
		if (!d) return false;
		const bool ok = d->serialize(s);
		d->release();
		return ok;
	})) {
		IORegistryEntry::getRegistryRoot()->setProperty("DRCDSIWriteLog", live);
		live->release();
	}
	if (auto ew = OSSerializer::forTarget(nullptr, [](void *, void *, OSSerialize *s) -> bool {
		extern uint32_t drcEarlyW[260];
		auto d = OSData::withBytes(drcEarlyW, sizeof(drcEarlyW));
		if (!d) return false;
		const bool ok = d->serialize(s);
		d->release();
		return ok;
	})) {
		IORegistryEntry::getRegistryRoot()->setProperty("DRCEarlyWrites", ew);
		ew->release();
	}
}

// The transaction routes of the display pipe.
//
// The pipe rejects and stalls the flips of a second DSI link, so the
// transaction entry points are routed into the DRC policy.
static __attribute__((noinline)) void drcRouteIGTransactions(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {
	KernelPatcher::RouteRequest igRoutes[] {
		{"__ZN18IGAccelDisplayPipe19validateTransactionEP30IOAccelDisplayPipeTransaction2", drcWrapIGValidate, drcOrgIGValidate},
		{"__ZN18IGAccelDisplayPipe17submitTransactionEP30IOAccelDisplayPipeTransaction2", drcWrapIGSubmit, drcOrgIGSubmit},
		{"__ZN18IGAccelDisplayPipe18performTransactionEP30IOAccelDisplayPipeTransaction2", drcWrapIGPerform, drcOrgIGPerform},
	};
	const bool igOk = patcher.routeMultiple(index, igRoutes, arrsize(igRoutes), address, size);
	IORegistryEntry::getRegistryRoot()->setProperty("DRCIGPipeRouted", igOk);
	patcher.clearError();
}

// The framebuffer transaction routes.
//
// The upstream framebuffer rejects the panel timing of the DSI port and
// never completes the boot pipe probe. The DRC policy repairs both.
static __attribute__((noinline)) void drcRouteFramebufferHooks(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {
	drcFnComputeGeo = patcher.solveSymbol<mach_vm_address_t>(index, "__ZN21AppleIntelFramebuffer32computeTransformAndSetDimensionsEPK29IODetailedTimingInformationV2", address, size);
	patcher.clearError();
	drcFnAllocLogical = patcher.solveSymbol<mach_vm_address_t>(index, "__ZN21AppleIntelFramebuffer21allocateLogicalBufferEv", address, size);
	patcher.clearError();
	drcFnSetupTx = patcher.solveSymbol<mach_vm_address_t>(index, "__ZN21AppleIntelFramebuffer28setupInitialTransactionStateEj", address, size);
	patcher.clearError();
	drcFnSetTxCaps = patcher.solveSymbol<mach_vm_address_t>(index, "__ZN21AppleIntelFramebuffer18setTransactionCapsEv", address, size);
	patcher.clearError();
	KernelPatcher::RouteRequest drcRoutes[] {
		{"__ZN31AppleIntelFramebufferController13probeBootPipeEPbPN17AppleIntelPortHAL3DDIE", drcWrapProbeBootPipe, drcOrgProbeBootPipe},
		{"__ZN31AppleIntelFramebufferController16hwUpdateRegCacheEP21AppleIntelFramebufferP21AppleIntelDisplayPath", drcWrapUpdateCache, drcOrgUpdateCache},
		{"__ZN31AppleIntelFramebufferController9hwGetCRTCEP21AppleIntelFramebufferP21AppleIntelDisplayPath", drcWrapGetCRTC, drcOrgGetCRTC},
		{"__ZN21AppleIntelFramebuffer13getOnlineInfoEP21AppleIntelDisplayPathPhS2_", drcWrapGetOnlineInfo, drcOrgGetOnlineInfo},
		{"__ZN31AppleIntelFramebufferController11hwSetStreamEP21AppleIntelFramebufferP21AppleIntelDisplayPathPK29IODetailedTimingInformationV2", drcWrapSetStream, drcOrgSetStream},
		{"__ZN21AppleIntelFramebuffer18setDetailedTimingsEP7OSArray", drcWrapSetDetailedTimings, drcOrgSetDetailedTimings},
		{"__ZN21AppleIntelFramebuffer19validateDisplayModeEiPPKNS_15ModeDescriptionEPPK29IODetailedTimingInformationV2", drcWrapValidateMode, drcOrgValidateMode},
		{"__ZN21AppleIntelFramebuffer15getDisplayModesEPi", drcWrapGetModes, drcOrgGetModes},
		{"__ZN21AppleIntelFramebuffer19getDisplayModeCountEv", drcWrapGetModeCount, drcOrgGetModeCount},
		{"__ZN21AppleIntelFramebuffer28getInformationForDisplayModeEiP24IODisplayModeInformation", drcWrapGetModeInfo, drcOrgGetModeInfo},
		{"__ZN21AppleIntelFramebuffer14setDisplayModeEii", drcWrapSetDisplayMode, drcOrgSetDisplayMode},
		{"__ZN21AppleIntelFramebuffer21getCurrentDisplayModeEPiS0_", drcWrapGetCurrentMode, drcOrgGetCurrentMode},
		{"__ZN21AppleIntelFramebuffer25setAttributeForConnectionEijm", drcWrapSetConnAttr, drcOrgSetConnAttr},
		{"__ZN21AppleIntelFramebuffer24setFramebufferPowerStateEj", drcWrapSetFBPower, drcOrgSetFBPower},
		{"__ZN21AppleIntelFramebuffer22PerformFlipTransactionEP30IOAccelDisplayPipeTransaction2yP21FlipTransactionParams", drcWrapPerformFlip, drcOrgPerformFlip},
		{"__ZN21AppleIntelFramebuffer19ValidateTransactionEP30IOAccelDisplayPipeTransaction2y", drcWrapValidateTx, drcOrgValidateTx},
		{"__ZN31AppleIntelFramebufferController9hwSetModeEP21AppleIntelFramebufferPK29IODetailedTimingInformationV2", drcWrapHwSetMode, drcOrgHwSetMode},
		{"__ZN21AppleIntelFramebuffer14setCursorStateEiib", drcWrapSetCursorState, drcOrgSetCursorState},
		{"__ZN21AppleIntelFramebuffer14setCursorImageEPv", drcWrapSetCursorImage, drcOrgSetCursorImage},
	};
	const bool drcOk = patcher.routeMultiple(index, drcRoutes, arrsize(drcRoutes), address, size);
	IORegistryEntry::getRegistryRoot()->setProperty("DRCStage2Routed", drcOk);
	patcher.clearError();
}
