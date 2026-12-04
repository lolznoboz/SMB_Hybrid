# Xbox 360 imports used by default.xex

From the Ghidra export of `default.xex` (names Ghidra resolved; a few ordinals
may be missing). Each one needs a PS3 implementation or a stub in the runtime.

## Threads and timing (21)

Plan: sys_ppu_thread, TLS table, sys_time.

`ExCreateThread`, `ExTerminateThread`, `KeDelayExecutionThread`, `KeEnableFpuExceptions`, `KeGetCurrentProcessType`, `KeInitializeDpc`, `KeInsertQueueDpc`, `KeLockL2`, `KeQueryPerformanceFrequency`, `KeSetAffinityThread`, `KeSetBasePriorityThread`, `KeSetDisableBoostThread`, `KeTlsAlloc`, `KeTlsFree`, `KeTlsGetValue`, `KeTlsSetValue`, `KiApcNormalRoutineNop`, `NtQueueApcThread`, `NtResumeThread`, `NtSuspendThread`, `ObLookupThreadByThreadId`

## Synchronisation (19)

Plan: lv2 lwmutex / event flags / semaphores behind guest handle objects.

`KeResetEvent`, `KeSetEvent`, `KeWaitForSingleObject`, `KfAcquireSpinLock`, `KfReleaseSpinLock`, `NtClearEvent`, `NtCreateEvent`, `NtCreateSemaphore`, `NtPulseEvent`, `NtReleaseSemaphore`, `NtSetEvent`, `NtSignalAndWaitForSingleObjectEx`, `NtWaitForMultipleObjectsEx`, `NtWaitForSingleObjectEx`, `RtlEnterCriticalSection`, `RtlInitializeCriticalSection`, `RtlInitializeCriticalSectionAndSpinCount`, `RtlLeaveCriticalSection`, `RtlTryEnterCriticalSection`

## Memory (9)

Plan: guest heap inside the arena; nothing outside it.

`MmAllocatePhysicalMemoryEx`, `MmFreePhysicalMemory`, `MmGetPhysicalAddress`, `MmQueryAddressProtect`, `NtAllocateVirtualMemory`, `NtFreeVirtualMemory`, `NtQueryVirtualMemory`, `XamAlloc`, `XamFree`

## Files (14)

Plan: game:\ -> USRDIR, save data -> USRDIR/save.

`NtFlushBuffersFile`, `NtClose`, `NtCreateFile`, `NtOpenFile`, `NtQueryDirectoryFile`, `NtQueryInformationFile`, `NtReadFile`, `NtSetInformationFile`, `NtWriteFile`, `ObDeleteSymbolicLink`, `ObDereferenceObject`, `ObOpenObjectByName`, `ObOpenObjectByPointer`, `ObReferenceObjectByHandle`

## Graphics (Vd) (15)

Plan: not called at all once the game's D3D layer is replaced by the PS3 renderer; stubs only.

`VdCallGraphicsNotificationRoutines`, `VdEnableDisableClockGating`, `VdEnableRingBufferRPtrWriteBack`, `VdGetCurrentDisplayInformation`, `VdGetSystemCommandBuffer`, `VdInitializeEngines`, `VdInitializeRingBuffer`, `VdIsHSIOTrainingSucceeded`, `VdPersistDisplay`, `VdQueryVideoMode`, `VdSetDisplayMode`, `VdSetGraphicsInterruptCallback`, `VdSetSystemCommandBufferGpuIdentifierAddress`, `VdShutdownEngines`, `VdSwap`

## Input (3)

Plan: PS3 pads (already in PlatformPS3).

`XamInputGetCapabilities`, `XamInputGetKeystrokeEx`, `XamInputSetState`

## Profiles, storage, UI (49)

Plan: one signed-in local profile, one storage device, UIs return "cancelled".

`ExGetXConfigSetting`, `ExRegisterTitleTerminateNotification`, `XGetAVPack`, `XGetGameRegion`, `XGetLanguage`, `XMsgCancelIORequest`, `XMsgInProcessCall`, `XMsgStartIORequest`, `XNetLogonGetMachineID`, `XNetLogonGetTitleID`, `XamContentClose`, `XamContentCreateEnumerator`, `XamContentCreateEx`, `XamContentDelete`, `XamContentFlush`, `XamContentGetCreator`, `XamContentGetDeviceData`, `XamContentGetDeviceState`, `XamContentGetLicenseMask`, `XamContentResolve`, `XamCreateEnumeratorHandle`, `XamEnumerate`, `XamGetExecutionId`, `XamGetPrivateEnumStructureFromHandle`, `XamGetSystemVersion`, `XamLoaderLaunchTitle`, `XamLoaderTerminateTitle`, `XamParseGamerTileKey`, `XamReadTileToTexture`, `XamSessionCreateHandle`, `XamSessionRefObjByHandle`, `XamShowAchievementsUI`, `XamShowDeviceSelectorUI`, `XamShowDirtyDiscErrorUI`, `XamShowGamerCardUIForXUID`, `XamShowMarketplaceUI`, `XamShowMessageBoxUI`, `XamShowMessageBoxUIEx`, `XamShowSigninUI`, `XamShowVoiceMailUI`, `XamUserCheckPrivilege`, `XamUserCreateAchievementEnumerator`, `XamUserCreateStatsEnumerator`, `XamUserGetMembershipTierFromXUID`, `XamUserGetOnlineCountryFromXUID`, `XamUserGetSigninInfo`, `XamUserGetSigninState`, `XamUserGetXUID`, `XamWriteGamerTile`

## Network (3)

Plan: fail cleanly (no online features).

`NetDll_WSACleanup`, `NetDll_WSARecvFrom`, `NetDll_WSASendTo`

## Runtime and misc (24)

Plan: host C library / small helpers.

`DbgPrint`, `HalReturnToFirmware`, `KeBugCheck`, `KeBugCheckEx`, `RtlCompareMemory`, `RtlCompareMemoryUlong`, `RtlFillMemoryUlong`, `RtlFreeAnsiString`, `RtlImageXexHeaderField`, `RtlInitAnsiString`, `RtlInitUnicodeString`, `RtlNtStatusToDosError`, `RtlRaiseException`, `RtlTimeToTimeFields`, `RtlUnicodeStringToAnsiString`, `RtlUnicodeToMultiByteN`, `RtlUnwind`, `XexCheckExecutablePrivilege`, `XexGetModuleSection`, `XexGetProcedureAddress`, `XexLoadImage`, `XexUnloadImage`, `_vsnprintf`, `sprintf`
