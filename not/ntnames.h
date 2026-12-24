/* Generated from not/sysfuncs.lst by not/mknames.py: ReactOS's NT system calls, by number. */
static const struct { const char *name; int nargs; } nt_calls[] = {
    { "NtAcceptConnectPort", 6 },
    { "NtAccessCheck", 8 },
    { "NtAccessCheckAndAuditAlarm", 11 },
    { "NtAccessCheckByType", 11 },
    { "NtAccessCheckByTypeAndAuditAlarm", 16 },
    { "NtAccessCheckByTypeResultList", 11 },
    { "NtAccessCheckByTypeResultListAndAuditAlarm", 16 },
    { "NtAccessCheckByTypeResultListAndAuditAlarmByHandle", 17 },
    { "NtAddAtom", 3 },
    { "NtAddBootEntry", 2 },
    { "NtAddDriverEntry", 2 },
    { "NtAdjustGroupsToken", 6 },
    { "NtAdjustPrivilegesToken", 6 },
    { "NtAlertResumeThread", 2 },
    { "NtAlertThread", 1 },
    { "NtAllocateLocallyUniqueId", 1 },
    { "NtAllocateUserPhysicalPages", 3 },
    { "NtAllocateUuids", 4 },
    { "NtAllocateVirtualMemory", 6 },
    { "NtApphelpCacheControl", 2 },
    { "NtAreMappedFilesTheSame", 2 },
    { "NtAssignProcessToJobObject", 2 },
    { "NtCallbackReturn", 3 },
    { "NtCancelDeviceWakeupRequest", 1 },
    { "NtCancelIoFile", 2 },
    { "NtCancelTimer", 2 },
    { "NtClearEvent", 1 },
    { "NtClose", 1 },
    { "NtCloseObjectAuditAlarm", 3 },
    { "NtCompactKeys", 2 },
    { "NtCompareTokens", 3 },
    { "NtCompleteConnectPort", 1 },
    { "NtCompressKey", 1 },
    { "NtConnectPort", 8 },
    { "NtContinue", 2 },
    { "NtCreateDebugObject", 4 },
    { "NtCreateDirectoryObject", 3 },
    { "NtCreateEvent", 5 },
    { "NtCreateEventPair", 3 },
    { "NtCreateFile", 11 },
    { "NtCreateIoCompletion", 4 },
    { "NtCreateJobObject", 3 },
    { "NtCreateJobSet", 3 },
    { "NtCreateKey", 7 },
    { "NtCreateMailslotFile", 8 },
    { "NtCreateMutant", 4 },
    { "NtCreateNamedPipeFile", 14 },
    { "NtCreatePagingFile", 4 },
    { "NtCreatePort", 5 },
    { "NtCreateProcess", 8 },
    { "NtCreateProcessEx", 9 },
    { "NtCreateProfile", 9 },
    { "NtCreateSection", 7 },
    { "NtCreateSemaphore", 5 },
    { "NtCreateSymbolicLinkObject", 4 },
    { "NtCreateThread", 8 },
    { "NtCreateTimer", 4 },
    { "NtCreateToken", 13 },
    { "NtCreateWaitablePort", 5 },
    { "NtDebugActiveProcess", 2 },
    { "NtDebugContinue", 3 },
    { "NtDelayExecution", 2 },
    { "NtDeleteAtom", 1 },
    { "NtDeleteBootEntry", 1 },
    { "NtDeleteDriverEntry", 1 },
    { "NtDeleteFile", 1 },
    { "NtDeleteKey", 1 },
    { "NtDeleteObjectAuditAlarm", 3 },
    { "NtDeleteValueKey", 2 },
    { "NtDeviceIoControlFile", 10 },
    { "NtDisplayString", 1 },
    { "NtDuplicateObject", 7 },
    { "NtDuplicateToken", 6 },
    { "NtEnumerateBootEntries", 2 },
    { "NtEnumerateDriverEntries", 2 },
    { "NtEnumerateKey", 6 },
    { "NtEnumerateSystemEnvironmentValuesEx", 3 },
    { "NtEnumerateValueKey", 6 },
    { "NtExtendSection", 2 },
    { "NtFilterToken", 6 },
    { "NtFindAtom", 3 },
    { "NtFlushBuffersFile", 2 },
    { "NtFlushInstructionCache", 3 },
    { "NtFlushKey", 1 },
    { "NtFlushVirtualMemory", 4 },
    { "NtFlushWriteBuffer", 0 },
    { "NtFreeUserPhysicalPages", 3 },
    { "NtFreeVirtualMemory", 4 },
    { "NtFsControlFile", 10 },
    { "NtGetContextThread", 2 },
    { "NtGetDevicePowerState", 2 },
    { "NtGetPlugPlayEvent", 4 },
    { "NtGetWriteWatch", 7 },
    { "NtImpersonateAnonymousToken", 1 },
    { "NtImpersonateClientOfPort", 2 },
    { "NtImpersonateThread", 3 },
    { "NtInitializeRegistry", 1 },
    { "NtInitiatePowerAction", 4 },
    { "NtIsProcessInJob", 2 },
    { "NtIsSystemResumeAutomatic", 0 },
    { "NtListenPort", 2 },
    { "NtLoadDriver", 1 },
    { "NtLoadKey", 2 },
    { "NtLoadKey2", 3 },
    { "NtLoadKeyEx", 4 },
    { "NtLockFile", 10 },
    { "NtLockProductActivationKeys", 2 },
    { "NtLockRegistryKey", 1 },
    { "NtLockVirtualMemory", 4 },
    { "NtMakePermanentObject", 1 },
    { "NtMakeTemporaryObject", 1 },
    { "NtMapUserPhysicalPages", 3 },
    { "NtMapUserPhysicalPagesScatter", 3 },
    { "NtMapViewOfSection", 10 },
    { "NtModifyBootEntry", 1 },
    { "NtModifyDriverEntry", 1 },
    { "NtNotifyChangeDirectoryFile", 9 },
    { "NtNotifyChangeKey", 10 },
    { "NtNotifyChangeMultipleKeys", 12 },
    { "NtOpenDirectoryObject", 3 },
    { "NtOpenEvent", 3 },
    { "NtOpenEventPair", 3 },
    { "NtOpenFile", 6 },
    { "NtOpenIoCompletion", 3 },
    { "NtOpenJobObject", 3 },
    { "NtOpenKey", 3 },
    { "NtOpenMutant", 3 },
    { "NtOpenObjectAuditAlarm", 12 },
    { "NtOpenProcess", 4 },
    { "NtOpenProcessToken", 3 },
    { "NtOpenProcessTokenEx", 4 },
    { "NtOpenSection", 3 },
    { "NtOpenSemaphore", 3 },
    { "NtOpenSymbolicLinkObject", 3 },
    { "NtOpenThread", 4 },
    { "NtOpenThreadToken", 4 },
    { "NtOpenThreadTokenEx", 5 },
    { "NtOpenTimer", 3 },
    { "NtPlugPlayControl", 3 },
    { "NtPowerInformation", 5 },
    { "NtPrivilegeCheck", 3 },
    { "NtPrivilegeObjectAuditAlarm", 6 },
    { "NtPrivilegedServiceAuditAlarm", 5 },
    { "NtProtectVirtualMemory", 5 },
    { "NtPulseEvent", 2 },
    { "NtQueryAttributesFile", 2 },
    { "NtQueryBootEntryOrder", 2 },
    { "NtQueryBootOptions", 2 },
    { "NtQueryDebugFilterState", 2 },
    { "NtQueryDefaultLocale", 2 },
    { "NtQueryDefaultUILanguage", 1 },
    { "NtQueryDirectoryFile", 11 },
    { "NtQueryDirectoryObject", 7 },
    { "NtQueryDriverEntryOrder", 2 },
    { "NtQueryEaFile", 9 },
    { "NtQueryEvent", 5 },
    { "NtQueryFullAttributesFile", 2 },
    { "NtQueryInformationAtom", 5 },
    { "NtQueryInformationFile", 5 },
    { "NtQueryInformationJobObject", 5 },
    { "NtQueryInformationPort", 5 },
    { "NtQueryInformationProcess", 5 },
    { "NtQueryInformationThread", 5 },
    { "NtQueryInformationToken", 5 },
    { "NtQueryInstallUILanguage", 1 },
    { "NtQueryIntervalProfile", 2 },
    { "NtQueryIoCompletion", 5 },
    { "NtQueryKey", 5 },
    { "NtQueryMultipleValueKey", 6 },
    { "NtQueryMutant", 5 },
    { "NtQueryObject", 5 },
    { "NtQueryOpenSubKeys", 2 },
    { "NtQueryOpenSubKeysEx", 4 },
    { "NtQueryPerformanceCounter", 2 },
    { "NtQueryQuotaInformationFile", 9 },
    { "NtQuerySection", 5 },
    { "NtQuerySecurityObject", 5 },
    { "NtQuerySemaphore", 5 },
    { "NtQuerySymbolicLinkObject", 3 },
    { "NtQuerySystemEnvironmentValue", 4 },
    { "NtQuerySystemEnvironmentValueEx", 5 },
    { "NtQuerySystemInformation", 4 },
    { "NtQuerySystemTime", 1 },
    { "NtQueryTimer", 5 },
    { "NtQueryTimerResolution", 3 },
    { "NtQueryValueKey", 6 },
    { "NtQueryVirtualMemory", 6 },
    { "NtQueryVolumeInformationFile", 5 },
    { "NtQueueApcThread", 5 },
    { "NtRaiseException", 3 },
    { "NtRaiseHardError", 6 },
    { "NtReadFile", 9 },
    { "NtReadFileScatter", 9 },
    { "NtReadRequestData", 6 },
    { "NtReadVirtualMemory", 5 },
    { "NtRegisterThreadTerminatePort", 1 },
    { "NtReleaseMutant", 2 },
    { "NtReleaseSemaphore", 3 },
    { "NtRemoveIoCompletion", 5 },
    { "NtRemoveProcessDebug", 2 },
    { "NtRenameKey", 2 },
    { "NtReplaceKey", 3 },
    { "NtReplyPort", 2 },
    { "NtReplyWaitReceivePort", 4 },
    { "NtReplyWaitReceivePortEx", 5 },
    { "NtReplyWaitReplyPort", 2 },
    { "NtRequestDeviceWakeup", 1 },
    { "NtRequestPort", 2 },
    { "NtRequestWaitReplyPort", 3 },
    { "NtRequestWakeupLatency", 1 },
    { "NtResetEvent", 2 },
    { "NtResetWriteWatch", 3 },
    { "NtRestoreKey", 3 },
    { "NtResumeProcess", 1 },
    { "NtResumeThread", 2 },
    { "NtSaveKey", 2 },
    { "NtSaveKeyEx", 3 },
    { "NtSaveMergedKeys", 3 },
    { "NtSecureConnectPort", 9 },
    { "NtSetBootEntryOrder", 2 },
    { "NtSetBootOptions", 2 },
    { "NtSetContextThread", 2 },
    { "NtSetDebugFilterState", 3 },
    { "NtSetDefaultHardErrorPort", 1 },
    { "NtSetDefaultLocale", 2 },
    { "NtSetDefaultUILanguage", 1 },
    { "NtSetDriverEntryOrder", 2 },
    { "NtSetEaFile", 4 },
    { "NtSetEvent", 2 },
    { "NtSetEventBoostPriority", 1 },
    { "NtSetHighEventPair", 1 },
    { "NtSetHighWaitLowEventPair", 1 },
    { "NtSetInformationDebugObject", 5 },
    { "NtSetInformationFile", 5 },
    { "NtSetInformationJobObject", 4 },
    { "NtSetInformationKey", 4 },
    { "NtSetInformationObject", 4 },
    { "NtSetInformationProcess", 4 },
    { "NtSetInformationThread", 4 },
    { "NtSetInformationToken", 4 },
    { "NtSetIntervalProfile", 2 },
    { "NtSetIoCompletion", 5 },
    { "NtSetLdtEntries", 6 },
    { "NtSetLowEventPair", 1 },
    { "NtSetLowWaitHighEventPair", 1 },
    { "NtSetQuotaInformationFile", 4 },
    { "NtSetSecurityObject", 3 },
    { "NtSetSystemEnvironmentValue", 2 },
    { "NtSetSystemEnvironmentValueEx", 5 },
    { "NtSetSystemInformation", 3 },
    { "NtSetSystemPowerState", 3 },
    { "NtSetSystemTime", 2 },
    { "NtSetThreadExecutionState", 2 },
    { "NtSetTimer", 7 },
    { "NtSetTimerResolution", 3 },
    { "NtSetUuidSeed", 1 },
    { "NtSetValueKey", 6 },
    { "NtSetVolumeInformationFile", 5 },
    { "NtShutdownSystem", 1 },
    { "NtSignalAndWaitForSingleObject", 4 },
    { "NtStartProfile", 1 },
    { "NtStopProfile", 1 },
    { "NtSuspendProcess", 1 },
    { "NtSuspendThread", 2 },
    { "NtSystemDebugControl", 6 },
    { "NtTerminateJobObject", 2 },
    { "NtTerminateProcess", 2 },
    { "NtTerminateThread", 2 },
    { "NtTestAlert", 0 },
    { "NtTraceEvent", 4 },
    { "NtTranslateFilePath", 4 },
    { "NtUnloadDriver", 1 },
    { "NtUnloadKey", 1 },
    { "NtUnloadKey2", 2 },
    { "NtUnloadKeyEx", 2 },
    { "NtUnlockFile", 5 },
    { "NtUnlockVirtualMemory", 4 },
    { "NtUnmapViewOfSection", 2 },
    { "NtVdmControl", 2 },
    { "NtWaitForDebugEvent", 4 },
    { "NtWaitForMultipleObjects", 5 },
    { "NtWaitForSingleObject", 3 },
    { "NtWaitHighEventPair", 1 },
    { "NtWaitLowEventPair", 1 },
    { "NtWriteFile", 9 },
    { "NtWriteFileGather", 9 },
    { "NtWriteRequestData", 6 },
    { "NtWriteVirtualMemory", 5 },
    { "NtYieldExecution", 0 },
    { "NtCreateKeyedEvent", 4 },
    { "NtOpenKeyedEvent", 3 },
    { "NtReleaseKeyedEvent", 4 },
    { "NtWaitForKeyedEvent", 4 },
    { "NtQueryPortInformationProcess", 0 },
    { "NtGetCurrentProcessorNumber", 0 },
    { "NtWaitForMultipleObjects32", 5 },
    { "NtGetCurrentProcessorNumberEx", 1 },
    { "NtGetNextProcess", 5 },
    { "NtGetNextThread", 6 },
    { "NtInitializeNlsFiles", 4 },
    { "NtGetNlsSectionPtr", 5 },
    { "NtWow64Call", 2 },
};
#define NT_NCALLS 302
#define NR_NtAddBootEntry 9
#define NR_NtClose 27
#define NR_NtReadFile 191
#define NR_NtTerminateProcess 266
#define NR_NtWriteFile 284

/* and win32k's, from not/w32ksvc.lst: numbered from 0x1000 */
static const struct { const char *name; int nargs; } w32k_calls[] = {
    { "NtUserGetThreadState", 1 },
    { "NtUserPeekMessage", 5 },
    { "NtUserCallOneParam", 2 },
    { "NtUserGetKeyState", 1 },
    { "NtUserInvalidateRect", 3 },
    { "NtUserCallNoParam", 1 },
    { "NtUserGetMessage", 4 },
    { "NtUserMessageCall", 7 },
    { "NtGdiBitBlt", 11 },
    { "NtGdiGetCharSet", 1 },
    { "NtUserGetDC", 1 },
    { "NtGdiSelectBitmap", 2 },
    { "NtUserWaitMessage", 0 },
    { "NtUserTranslateMessage", 2 },
    { "NtUserPostMessage", 4 },
    { "NtUserQueryWindow", 2 },
    { "NtUserTranslateAccelerator", 3 },
    { "NtGdiFlush", 0 },
    { "NtUserRedrawWindow", 4 },
    { "NtUserWindowFromPoint", 2 },
    { "NtUserCallMsgFilter", 2 },
    { "NtUserValidateTimerCallback", 1 },
    { "NtUserBeginPaint", 2 },
    { "NtUserSetTimer", 4 },
    { "NtUserEndPaint", 2 },
    { "NtUserSetCursor", 1 },
    { "NtUserKillTimer", 2 },
    { "NtUserBuildHwndList", 7 },
    { "NtUserSelectPalette", 3 },
    { "NtUserCallNextHookEx", 4 },
    { "NtUserHideCaret", 1 },
    { "NtGdiIntersectClipRect", 5 },
    { "NtUserCallHwndLock", 2 },
    { "NtUserGetProcessWindowStation", 0 },
    { "NtGdiDeleteObjectApp", 1 },
    { "NtUserSetWindowPos", 7 },
    { "NtUserShowCaret", 1 },
    { "NtUserEndDeferWindowPosEx", 2 },
    { "NtUserCallHwndParamLock", 3 },
    { "NtUserVkKeyScanEx", 3 },
    { "NtGdiSetDIBitsToDeviceInternal", 16 },
    { "NtUserCallTwoParam", 3 },
    { "NtGdiGetRandomRgn", 3 },
    { "NtUserCopyAcceleratorTable", 3 },
    { "NtUserNotifyWinEvent", 4 },
    { "NtGdiExtSelectClipRgn", 3 },
    { "NtUserIsClipboardFormatAvailable", 1 },
    { "NtUserSetScrollInfo", 4 },
    { "NtGdiStretchBlt", 12 },
    { "NtUserCreateCaret", 4 },
    { "NtGdiRectVisible", 2 },
    { "NtGdiCombineRgn", 4 },
    { "NtGdiGetDCObject", 2 },
    { "NtUserDispatchMessage", 1 },
    { "NtUserRegisterWindowMessage", 1 },
    { "NtGdiExtTextOutW", 9 },
    { "NtGdiSelectFont", 2 },
    { "NtGdiRestoreDC", 2 },
    { "NtGdiSaveDC", 1 },
    { "NtUserGetForegroundWindow", 0 },
    { "NtUserShowScrollBar", 3 },
    { "NtUserFindExistingCursorIcon", 3 },
    { "NtGdiGetDCDword", 3 },
    { "NtGdiGetRegionData", 3 },
    { "NtGdiLineTo", 3 },
    { "NtUserSystemParametersInfo", 4 },
    { "NtGdiGetAppClipBox", 2 },
    { "NtUserGetAsyncKeyState", 1 },
    { "NtUserGetCPD", 3 },
    { "NtUserRemoveProp", 2 },
    { "NtGdiDoPalette", 6 },
    { "NtGdiPolyPolyDraw", 5 },
    { "NtUserSetCapture", 1 },
    { "NtUserEnumDisplayMonitors", 5 },
    { "NtGdiCreateCompatibleBitmap", 3 },
    { "NtUserSetProp", 3 },
    { "NtGdiGetTextCharsetInfo", 3 },
    { "NtUserSBGetParms", 4 },
    { "NtUserGetIconInfo", 6 },
    { "NtUserExcludeUpdateRgn", 2 },
    { "NtUserSetFocus", 1 },
    { "NtGdiExtGetObjectW", 3 },
    { "NtUserDeferWindowPos", 8 },
    { "NtUserGetUpdateRect", 3 },
    { "NtGdiCreateCompatibleDC", 1 },
    { "NtUserGetClipboardSequenceNumber", 0 },
    { "NtGdiCreatePen", 4 },
    { "NtUserShowWindow", 2 },
    { "NtUserGetKeyboardLayoutList", 2 },
    { "NtGdiPatBlt", 6 },
    { "NtUserMapVirtualKeyEx", 4 },
    { "NtUserSetWindowLong", 4 },
    { "NtGdiHfontCreate", 5 },
    { "NtUserMoveWindow", 6 },
    { "NtUserPostThreadMessage", 4 },
    { "NtUserDrawIconEx", 11 },
    { "NtUserGetSystemMenu", 2 },
    { "NtGdiDrawStream", 3 },
    { "NtUserInternalGetWindowText", 3 },
    { "NtUserGetWindowDC", 1 },
    { "NtGdiD3dDrawPrimitives2", 7 },
    { "NtGdiInvertRgn", 2 },
    { "NtGdiGetRgnBox", 2 },
    { "NtGdiGetAndSetDCDword", 4 },
    { "NtGdiMaskBlt", 13 },
    { "NtGdiGetWidthTable", 7 },
    { "NtUserScrollDC", 7 },
    { "NtUserGetObjectInformation", 5 },
    { "NtGdiCreateBitmap", 5 },
    { "NtGdiConsoleTextOut", 4 },
    { "NtUserFindWindowEx", 5 },
    { "NtGdiPolyPatBlt", 5 },
    { "NtUserUnhookWindowsHookEx", 1 },
    { "NtGdiGetNearestColor", 2 },
    { "NtGdiTransformPoints", 5 },
    { "NtGdiGetDCPoint", 3 },
    { "NtUserCheckImeHotKey", 2 },
    { "NtGdiCreateDIBBrush", 6 },
    { "NtGdiGetTextMetricsW", 3 },
    { "NtUserCreateWindowEx", 15 },
    { "NtUserSetParent", 2 },
    { "NtUserGetKeyboardState", 1 },
    { "NtUserToUnicodeEx", 7 },
    { "NtUserGetControlBrush", 3 },
    { "NtUserGetClassName", 3 },
    { "NtGdiAlphaBlend", 12 },
    { "NtGdiDdBlt", 3 },
    { "NtGdiOffsetRgn", 3 },
    { "NtUserDefSetText", 2 },
    { "NtGdiGetTextFaceW", 4 },
    { "NtGdiStretchDIBitsInternal", 16 },
    { "NtUserSendInput", 3 },
    { "NtUserGetThreadDesktop", 2 },
    { "NtGdiCreateRectRgn", 4 },
    { "NtGdiGetDIBitsInternal", 9 },
    { "NtUserGetUpdateRgn", 3 },
    { "NtGdiDeleteClientObj", 1 },
    { "NtUserGetIconSize", 4 },
    { "NtUserFillWindow", 4 },
    { "NtGdiExtCreateRegion", 3 },
    { "NtGdiComputeXformCoefficients", 1 },
    { "NtUserSetWindowsHookEx", 6 },
    { "NtUserNotifyProcessCreate", 4 },
    { "NtGdiUnrealizeObject", 1 },
    { "NtUserGetTitleBarInfo", 2 },
    { "NtGdiRectangle", 5 },
    { "NtUserSetThreadDesktop", 1 },
    { "NtUserGetDCEx", 3 },
    { "NtUserGetScrollBarInfo", 3 },
    { "NtGdiGetTextExtent", 5 },
    { "NtUserSetWindowFNID", 2 },
    { "NtGdiSetLayout", 3 },
    { "NtUserCalcMenuBar", 5 },
    { "NtUserThunkedMenuItemInfo", 6 },
    { "NtGdiExcludeClipRect", 5 },
    { "NtGdiCreateDIBSection", 9 },
    { "NtGdiGetDCforBitmap", 1 },
    { "NtUserDestroyCursor", 2 },
    { "NtUserDestroyWindow", 1 },
    { "NtUserCallHwndParam", 3 },
    { "NtGdiCreateDIBitmapInternal", 11 },
    { "NtUserOpenWindowStation", 2 },
    { "NtGdiDdDeleteSurfaceObject", 1 },
    { "NtGdiEnumFontClose", 1 },
    { "NtGdiEnumFontOpen", 7 },
    { "NtGdiEnumFontChunk", 5 },
    { "NtGdiDdCanCreateSurface", 2 },
    { "NtGdiDdCreateSurface", 8 },
    { "NtUserSetCursorIconData", 4 },
    { "NtGdiDdDestroySurface", 2 },
    { "NtUserCloseDesktop", 1 },
    { "NtUserOpenDesktop", 3 },
    { "NtUserSetProcessWindowStation", 1 },
    { "NtUserGetAtomName", 2 },
    { "NtGdiDdResetVisrgn", 2 },
    { "NtGdiExtCreatePen", 11 },
    { "NtGdiCreatePaletteInternal", 2 },
    { "NtGdiSetBrushOrg", 4 },
    { "NtUserBuildNameList", 4 },
    { "NtGdiSetPixel", 4 },
    { "NtUserRegisterClassExWOW", 7 },
    { "NtGdiCreatePatternBrushInternal", 3 },
    { "NtUserGetAncestor", 2 },
    { "NtGdiGetOutlineTextMetricsInternalW", 4 },
    { "NtGdiSetBitmapBits", 3 },
    { "NtUserCloseWindowStation", 1 },
    { "NtUserGetDoubleClickTime", 0 },
    { "NtUserEnableScrollBar", 3 },
    { "NtGdiCreateSolidBrush", 2 },
    { "NtUserGetClassInfo", 5 },
    { "NtGdiCreateClientObj", 1 },
    { "NtUserUnregisterClass", 3 },
    { "NtUserDeleteMenu", 3 },
    { "NtGdiRectInRegion", 2 },
    { "NtUserScrollWindowEx", 8 },
    { "NtGdiGetPixel", 3 },
    { "NtUserSetClassLong", 4 },
    { "NtUserGetMenuBarInfo", 4 },
    { "NtGdiDdCreateSurfaceEx", 3 },
    { "NtGdiDdCreateSurfaceObject", 6 },
    { "NtGdiGetNearestPaletteIndex", 2 },
    { "NtGdiDdLockD3D", 2 },
    { "NtGdiDdUnlockD3D", 2 },
    { "NtGdiGetCharWidthW", 6 },
    { "NtUserInvalidateRgn", 3 },
    { "NtUserGetClipboardOwner", 0 },
    { "NtUserSetWindowRgn", 3 },
    { "NtUserBitBltSysBmp", 8 },
    { "NtGdiGetCharWidthInfo", 2 },
    { "NtUserValidateRect", 2 },
    { "NtUserCloseClipboard", 0 },
    { "NtUserOpenClipboard", 2 },
    { "NtGdiGetStockObject", 1 },
    { "NtUserSetClipboardData", 3 },
    { "NtUserEnableMenuItem", 3 },
    { "NtUserAlterWindowStyle", 3 },
    { "NtGdiFillRgn", 3 },
    { "NtUserGetWindowPlacement", 2 },
    { "NtGdiModifyWorldTransform", 3 },
    { "NtGdiGetFontData", 5 },
    { "NtUserGetOpenClipboardWindow", 0 },
    { "NtUserSetThreadState", 2 },
    { "NtGdiOpenDCW", 7 },
    { "NtUserTrackMouseEvent", 1 },
    { "NtGdiGetTransform", 3 },
    { "NtUserDestroyMenu", 1 },
    { "NtGdiGetBitmapBits", 3 },
    { "NtUserConsoleControl", 3 },
    { "NtUserSetActiveWindow", 1 },
    { "NtUserSetInformationThread", 4 },
    { "NtUserSetWindowPlacement", 2 },
    { "NtUserGetControlColor", 4 },
    { "NtGdiSetMetaRgn", 1 },
    { "NtGdiSetMiterLimit", 3 },
    { "NtGdiSetVirtualResolution", 5 },
    { "NtGdiGetRasterizerCaps", 2 },
    { "NtUserSetWindowWord", 3 },
    { "NtUserGetClipboardFormatName", 3 },
    { "NtUserRealInternalGetMessage", 6 },
    { "NtUserCreateLocalMemHandle", 4 },
    { "NtUserAttachThreadInput", 3 },
    { "NtGdiCreateHalftonePalette", 1 },
    { "NtUserPaintMenuBar", 6 },
    { "NtUserSetKeyboardState", 1 },
    { "NtGdiCombineTransform", 3 },
    { "NtUserCreateAcceleratorTable", 2 },
    { "NtUserGetCursorFrameInfo", 4 },
    { "NtUserGetAltTabInfo", 6 },
    { "NtUserGetCaretBlinkTime", 0 },
    { "NtGdiQueryFontAssocInfo", 1 },
    { "NtUserProcessConnect", 3 },
    { "NtUserEnumDisplayDevices", 4 },
    { "NtUserEmptyClipboard", 0 },
    { "NtUserGetClipboardData", 2 },
    { "NtUserRemoveMenu", 3 },
    { "NtGdiSetBoundsRect", 3 },
    { "NtUserSetInformationProcess", 4 },
    { "NtGdiGetBitmapDimension", 2 },
    { "NtUserConvertMemHandle", 2 },
    { "NtUserDestroyAcceleratorTable", 1 },
    { "NtUserGetGUIThreadInfo", 2 },
    { "NtGdiCloseFigure", 1 },
    { "NtUserSetWindowsHookAW", 3 },
    { "NtUserSetMenuDefaultItem", 3 },
    { "NtUserCheckMenuItem", 3 },
    { "NtUserSetWinEventHook", 8 },
    { "NtUserUnhookWinEvent", 1 },
    { "NtGdiSetupPublicCFONT", 3 },
    { "NtUserLockWindowUpdate", 1 },
    { "NtUserSetSystemMenu", 2 },
    { "NtUserThunkedMenuInfo", 2 },
    { "NtGdiBeginPath", 1 },
    { "NtGdiEndPath", 1 },
    { "NtGdiFillPath", 1 },
    { "NtUserCallHwnd", 2 },
    { "NtUserDdeInitialize", 5 },
    { "NtUserModifyUserStartupInfoFlags", 2 },
    { "NtUserCountClipboardFormats", 0 },
    { "NtGdiAddFontMemResourceEx", 5 },
    { "NtGdiEqualRgn", 2 },
    { "NtGdiGetSystemPaletteUse", 1 },
    { "NtGdiRemoveFontMemResourceEx", 1 },
    { "NtUserEnumDisplaySettings", 4 },
    { "NtUserPaintDesktop", 1 },
    { "NtGdiExtEscape", 8 },
    { "NtGdiSetBitmapDimension", 4 },
    { "NtGdiSetFontEnumeration", 1 },
    { "NtUserChangeClipboardChain", 2 },
    { "NtUserResolveDesktop", 4 },
    { "NtUserSetClipboardViewer", 1 },
    { "NtUserShowWindowAsync", 2 },
    { "NtUserSetConsoleReserveKeys", 2 },
    { "NtGdiCreateColorSpace", 1 },
    { "NtGdiDeleteColorSpace", 1 },
    { "NtUserActivateKeyboardLayout", 2 },
    { "NtGdiAbortDoc", 1 },
    { "NtGdiAbortPath", 1 },
    { "NtGdiAddEmbFontToDC", 2 },
    { "NtGdiAddFontResourceW", 6 },
    { "NtGdiAddRemoteFontToDC", 4 },
    { "NtGdiAddRemoteMMInstanceToDC", 3 },
    { "NtGdiAngleArc", 6 },
    { "NtGdiAnyLinkedFonts", 0 },
    { "NtGdiArcInternal", 10 },
    { "NtGdiBRUSHOBJ_DeleteRbrush", 2 },
    { "NtGdiBRUSHOBJ_hGetColorTransform", 1 },
    { "NtGdiBRUSHOBJ_pvAllocRbrush", 2 },
    { "NtGdiBRUSHOBJ_pvGetRbrush", 1 },
    { "NtGdiBRUSHOBJ_ulGetBrushColor", 1 },
    { "NtGdiCLIPOBJ_bEnum", 3 },
    { "NtGdiCLIPOBJ_cEnumStart", 5 },
    { "NtGdiCLIPOBJ_ppoGetPath", 1 },
    { "NtGdiCancelDC", 1 },
    { "NtGdiChangeGhostFont", 2 },
    { "NtGdiCheckBitmapBits", 8 },
    { "NtGdiClearBitmapAttributes", 2 },
    { "NtGdiClearBrushAttributes", 2 },
    { "NtGdiColorCorrectPalette", 6 },
    { "NtGdiConvertMetafileRect", 2 },
    { "NtGdiCreateColorTransform", 8 },
    { "NtGdiCreateEllipticRgn", 4 },
    { "NtGdiCreateHatchBrushInternal", 3 },
    { "NtGdiCreateMetafileDC", 1 },
    { "NtGdiCreateRoundRectRgn", 6 },
    { "NtGdiCreateServerMetaFile", 6 },
    { "NtGdiD3dContextCreate", 4 },
    { "NtGdiD3dContextDestroy", 1 },
    { "NtGdiD3dContextDestroyAll", 1 },
    { "NtGdiD3dValidateTextureStageState", 1 },
    { "NtGdiDdAddAttachedSurface", 3 },
    { "NtGdiDdAlphaBlt", 3 },
    { "NtGdiDdAttachSurface", 2 },
    { "NtGdiDdBeginMoCompFrame", 2 },
    { "NtGdiDdCanCreateD3DBuffer", 2 },
    { "NtGdiDdColorControl", 2 },
    { "NtGdiDdCreateD3DBuffer", 8 },
    { "NtGdiDdCreateDirectDrawObject", 1 },
    { "NtGdiDdCreateMoComp", 2 },
    { "NtGdiDdDeleteDirectDrawObject", 1 },
    { "NtGdiDdDestroyD3DBuffer", 1 },
    { "NtGdiDdDestroyMoComp", 2 },
    { "NtGdiDdEndMoCompFrame", 2 },
    { "NtGdiDdFlip", 5 },
    { "NtGdiDdFlipToGDISurface", 2 },
    { "NtGdiDdGetAvailDriverMemory", 2 },
    { "NtGdiDdGetBltStatus", 2 },
    { "NtGdiDdGetDC", 2 },
    { "NtGdiDdGetDriverInfo", 2 },
    { "NtGdiDdGetDriverState", 1 },
    { "NtGdiDdGetDxHandle", 3 },
    { "NtGdiDdGetFlipStatus", 2 },
    { "NtGdiDdGetInternalMoCompInfo", 2 },
    { "NtGdiDdGetMoCompBuffInfo", 2 },
    { "NtGdiDdGetMoCompFormats", 2 },
    { "NtGdiDdGetMoCompGuids", 2 },
    { "NtGdiDdGetScanLine", 2 },
    { "NtGdiDdLock", 3 },
    { "NtGdiDdQueryDirectDrawObject", 11 },
    { "NtGdiDdQueryMoCompStatus", 2 },
    { "NtGdiDdReenableDirectDrawObject", 2 },
    { "NtGdiDdReleaseDC", 1 },
    { "NtGdiDdRenderMoComp", 2 },
    { "NtGdiDdSetColorKey", 2 },
    { "NtGdiDdSetExclusiveMode", 2 },
    { "NtGdiDdSetGammaRamp", 3 },
    { "NtGdiDdSetOverlayPosition", 3 },
    { "NtGdiDdUnattachSurface", 2 },
    { "NtGdiDdUnlock", 2 },
    { "NtGdiDdUpdateOverlay", 3 },
    { "NtGdiDdWaitForVerticalBlank", 2 },
    { "NtGdiDeleteColorTransform", 2 },
    { "NtGdiDescribePixelFormat", 4 },
    { "NtGdiDoBanding", 4 },
    { "NtGdiDrawEscape", 4 },
    { "NtGdiDvpAcquireNotification", 3 },
    { "NtGdiDvpCanCreateVideoPort", 2 },
    { "NtGdiDvpColorControl", 2 },
    { "NtGdiDvpCreateVideoPort", 2 },
    { "NtGdiDvpDestroyVideoPort", 2 },
    { "NtGdiDvpFlipVideoPort", 4 },
    { "NtGdiDvpGetVideoPortBandwidth", 2 },
    { "NtGdiDvpGetVideoPortConnectInfo", 2 },
    { "NtGdiDvpGetVideoPortField", 2 },
    { "NtGdiDvpGetVideoPortFlipStatus", 2 },
    { "NtGdiDvpGetVideoPortInputFormats", 2 },
    { "NtGdiDvpGetVideoPortLine", 2 },
    { "NtGdiDvpGetVideoPortOutputFormats", 2 },
    { "NtGdiDvpGetVideoSignalStatus", 2 },
    { "NtGdiDvpReleaseNotification", 2 },
    { "NtGdiDvpUpdateVideoPort", 4 },
    { "NtGdiDvpWaitForVideoPortSync", 2 },
    { "NtGdiDxgGenericThunk", 6 },
    { "NtGdiEllipse", 5 },
    { "NtGdiEnableEudc", 1 },
    { "NtGdiEndDoc", 1 },
    { "NtGdiEndPage", 1 },
    { "NtGdiEngAlphaBlend", 7 },
    { "NtGdiEngAssociateSurface", 3 },
    { "NtGdiEngBitBlt", 11 },
    { "NtGdiEngCheckAbort", 1 },
    { "NtGdiEngComputeGlyphSet", 3 },
    { "NtGdiEngCopyBits", 6 },
    { "NtGdiEngCreateBitmap", 6 },
    { "NtGdiEngCreateClip", 0 },
    { "NtGdiEngCreateDeviceBitmap", 4 },
    { "NtGdiEngCreateDeviceSurface", 4 },
    { "NtGdiEngCreatePalette", 6 },
    { "NtGdiEngDeleteClip", 1 },
    { "NtGdiEngDeletePalette", 1 },
    { "NtGdiEngDeletePath", 1 },
    { "NtGdiEngDeleteSurface", 1 },
    { "NtGdiEngEraseSurface", 3 },
    { "NtGdiEngFillPath", 7 },
    { "NtGdiEngGradientFill", 10 },
    { "NtGdiEngLineTo", 9 },
    { "NtGdiEngLockSurface", 1 },
    { "NtGdiEngMarkBandingSurface", 1 },
    { "NtGdiEngPaint", 5 },
    { "NtGdiEngPlgBlt", 11 },
    { "NtGdiEngStretchBlt", 11 },
    { "NtGdiEngStretchBltROP", 13 },
    { "NtGdiEngStrokeAndFillPath", 10 },
    { "NtGdiEngStrokePath", 8 },
    { "NtGdiEngTextOut", 10 },
    { "NtGdiEngTransparentBlt", 8 },
    { "NtGdiEngUnlockSurface", 1 },
    { "NtGdiEnumObjects", 4 },
    { "NtGdiEudcLoadUnloadLink", 7 },
    { "NtGdiExtFloodFill", 5 },
    { "NtGdiFONTOBJ_cGetAllGlyphHandles", 2 },
    { "NtGdiFONTOBJ_cGetGlyphs", 5 },
    { "NtGdiFONTOBJ_pQueryGlyphAttrs", 2 },
    { "NtGdiFONTOBJ_pfdg", 1 },
    { "NtGdiFONTOBJ_pifi", 1 },
    { "NtGdiFONTOBJ_pvTrueTypeFontFile", 2 },
    { "NtGdiFONTOBJ_pxoGetXform", 1 },
    { "NtGdiFONTOBJ_vGetInfo", 3 },
    { "NtGdiFlattenPath", 1 },
    { "NtGdiFontIsLinked", 1 },
    { "NtGdiForceUFIMapping", 2 },
    { "NtGdiFrameRgn", 5 },
    { "NtGdiFullscreenControl", 5 },
    { "NtGdiGetBoundsRect", 3 },
    { "NtGdiGetCharABCWidthsW", 6 },
    { "NtGdiGetCharacterPlacementW", 6 },
    { "NtGdiGetColorAdjustment", 2 },
    { "NtGdiGetColorSpaceforBitmap", 1 },
    { "NtGdiGetDeviceCaps", 2 },
    { "NtGdiGetDeviceCapsAll", 2 },
    { "NtGdiGetDeviceGammaRamp", 2 },
    { "NtGdiGetDeviceWidth", 1 },
    { "NtGdiGetDhpdev", 1 },
    { "NtGdiGetETM", 2 },
    { "NtGdiGetEmbUFI", 7 },
    { "NtGdiGetEmbedFonts", 0 },
    { "NtGdiGetEudcTimeStampEx", 3 },
    { "NtGdiGetFontResourceInfoInternalW", 7 },
    { "NtGdiGetFontUnicodeRanges", 2 },
    { "NtGdiGetGlyphIndicesW", 5 },
    { "NtGdiGetGlyphIndicesWInternal", 6 },
    { "NtGdiGetGlyphOutline", 8 },
    { "NtGdiGetKerningPairs", 3 },
    { "NtGdiGetLinkedUFIs", 3 },
    { "NtGdiGetMiterLimit", 2 },
    { "NtGdiGetMonitorID", 3 },
    { "NtGdiGetObjectBitmapHandle", 2 },
    { "NtGdiGetPath", 4 },
    { "NtGdiGetPerBandInfo", 2 },
    { "NtGdiGetRealizationInfo", 3 },
    { "NtGdiGetServerMetaFileBits", 7 },
    { "NtGdiGetSpoolMessage", 4 },
    { "NtGdiGetStats", 5 },
    { "NtGdiGetStringBitmapW", 5 },
    { "NtGdiGetTextExtentExW", 8 },
    { "NtGdiGetUFI", 6 },
    { "NtGdiGetUFIPathname", 10 },
    { "NtGdiGradientFill", 6 },
    { "NtGdiHT_Get8BPPFormatPalette", 4 },
    { "NtGdiHT_Get8BPPMaskPalette", 6 },
    { "NtGdiIcmBrushInfo", 8 },
    { "NtGdiInit", 0 },
    { "NtGdiInitSpool", 0 },
    { "NtGdiMakeFontDir", 5 },
    { "NtGdiMakeInfoDC", 2 },
    { "NtGdiMakeObjectUnXferable", 0 },
    { "NtGdiMakeObjectXferable", 2 },
    { "NtGdiMirrorWindowOrg", 1 },
    { "NtGdiMonoBitmap", 1 },
    { "NtGdiMoveTo", 4 },
    { "NtGdiOffsetClipRgn", 3 },
    { "NtGdiPATHOBJ_bEnum", 2 },
    { "NtGdiPATHOBJ_bEnumClipLines", 3 },
    { "NtGdiPATHOBJ_vEnumStart", 1 },
    { "NtGdiPATHOBJ_vEnumStartClipLines", 4 },
    { "NtGdiPATHOBJ_vGetBounds", 2 },
    { "NtGdiPathToRegion", 1 },
    { "NtGdiPlgBlt", 11 },
    { "NtGdiPolyDraw", 4 },
    { "NtGdiPolyTextOutW", 4 },
    { "NtGdiPtInRegion", 3 },
    { "NtGdiPtVisible", 3 },
    { "NtGdiQueryFonts", 3 },
    { "NtGdiRemoveFontResourceW", 6 },
    { "NtGdiRemoveMergeFont", 2 },
    { "NtGdiResetDC", 5 },
    { "NtGdiResizePalette", 2 },
    { "NtGdiRoundRect", 7 },
    { "NtGdiSTROBJ_bEnum", 3 },
    { "NtGdiSTROBJ_bEnumPositionsOnly", 3 },
    { "NtGdiSTROBJ_bGetAdvanceWidths", 4 },
    { "NtGdiSTROBJ_dwGetCodePage", 1 },
    { "NtGdiSTROBJ_vEnumStart", 1 },
    { "NtGdiScaleViewportExtEx", 6 },
    { "NtGdiScaleWindowExtEx", 6 },
    { "NtGdiSelectBrush", 2 },
    { "NtGdiSelectClipPath", 2 },
    { "NtGdiSelectPen", 2 },
    { "NtGdiSetBitmapAttributes", 2 },
    { "NtGdiSetBrushAttributes", 2 },
    { "NtGdiSetColorAdjustment", 2 },
    { "NtGdiSetColorSpace", 2 },
    { "NtGdiSetDeviceGammaRamp", 2 },
    { "NtGdiSetFontXform", 3 },
    { "NtGdiSetIcmMode", 3 },
    { "NtGdiSetLinkedUFIs", 3 },
    { "NtGdiSetMagicColors", 3 },
    { "NtGdiSetPUMPDOBJ", 4 },
    { "NtGdiSetPixelFormat", 2 },
    { "NtGdiSetRectRgn", 5 },
    { "NtGdiSetSizeDevice", 3 },
    { "NtGdiSetSystemPaletteUse", 2 },
    { "NtGdiSetTextJustification", 3 },
    { "NtGdiStartDoc", 4 },
    { "NtGdiStartPage", 1 },
    { "NtGdiStrokeAndFillPath", 1 },
    { "NtGdiStrokePath", 1 },
    { "NtGdiSwapBuffers", 1 },
    { "NtGdiTransparentBlt", 11 },
    { "NtGdiUMPDEngFreeUserMem", 1 },
    { "NtGdiUnloadPrinterDriver", 2 },
    { "NtGdiUnmapMemFont", 1 },
    { "NtGdiUpdateColors", 1 },
    { "NtGdiUpdateTransform", 1 },
    { "NtGdiWidenPath", 1 },
    { "NtGdiXFORMOBJ_bApplyXform", 5 },
    { "NtGdiXFORMOBJ_iGetXform", 2 },
    { "NtGdiXLATEOBJ_cGetPalette", 4 },
    { "NtGdiXLATEOBJ_hGetColorTransform", 1 },
    { "NtGdiXLATEOBJ_iXlate", 2 },
    { "NtUserAssociateInputContext", 3 },
    { "NtUserBlockInput", 1 },
    { "NtUserBuildHimcList", 4 },
    { "NtUserBuildPropList", 4 },
    { "NtUserCallHwndOpt", 2 },
    { "NtUserChangeDisplaySettings", 4 },
    { "NtUserChildWindowFromPointEx", 4 },
    { "NtUserClipCursor", 1 },
    { "NtUserCreateDesktop", 5 },
    { "NtUserCreateInputContext", 1 },
    { "NtUserCreateWindowStation", 7 },
    { "NtUserCtxDisplayIOCtl", 3 },
    { "NtUserDdeGetQualityOfService", 3 },
    { "NtUserDdeSetQualityOfService", 3 },
    { "NtUserDestroyInputContext", 1 },
    { "NtUserDisableThreadIme", 1 },
    { "NtUserDragDetect", 3 },
    { "NtUserDragObject", 5 },
    { "NtUserDrawAnimatedRects", 4 },
    { "NtUserDrawCaption", 4 },
    { "NtUserDrawCaptionTemp", 7 },
    { "NtUserDrawMenuBarTemp", 5 },
    { "NtUserEndMenu", 0 },
    { "NtUserEvent", 1 },
    { "NtUserFlashWindowEx", 1 },
    { "NtUserGetAppImeLevel", 1 },
    { "NtUserGetCaretPos", 1 },
    { "NtUserGetClipCursor", 1 },
    { "NtUserGetClipboardViewer", 0 },
    { "NtUserGetComboBoxInfo", 2 },
    { "NtUserGetCursorInfo", 1 },
    { "NtUserGetGuiResources", 2 },
    { "NtUserGetImeHotKey", 4 },
    { "NtUserGetImeInfoEx", 2 },
    { "NtUserGetInternalWindowPos", 3 },
    { "NtUserGetKeyNameText", 3 },
    { "NtUserGetKeyboardLayoutName", 1 },
    { "NtUserGetLayeredWindowAttributes", 4 },
    { "NtUserGetListBoxInfo", 1 },
    { "NtUserGetMenuIndex", 2 },
    { "NtUserGetMenuItemRect", 4 },
    { "NtUserGetMouseMovePointsEx", 5 },
    { "NtUserGetPriorityClipboardFormat", 2 },
    { "NtUserGetRawInputBuffer", 3 },
    { "NtUserGetRawInputData", 5 },
    { "NtUserGetRawInputDeviceInfo", 4 },
    { "NtUserGetRawInputDeviceList", 3 },
    { "NtUserGetRegisteredRawInputDevices", 3 },
    { "NtUserGetWOWClass", 2 },
    { "NtUserHardErrorControl", 3 },
    { "NtUserHiliteMenuItem", 4 },
    { "NtUserImpersonateDdeClientWindow", 2 },
    { "NtUserInitTask", 12 },
    { "NtUserInitialize", 3 },
    { "NtUserInitializeClientPfnArrays", 4 },
    { "NtUserLoadKeyboardLayoutEx", 7 },
    { "NtUserLockWindowStation", 1 },
    { "NtUserLockWorkStation", 0 },
    { "NtUserMNDragLeave", 0 },
    { "NtUserMNDragOver", 2 },
    { "NtUserMenuItemFromPoint", 4 },
    { "NtUserMinMaximize", 3 },
    { "NtUserNotifyIMEStatus", 3 },
    { "NtUserOpenInputDesktop", 3 },
    { "NtUserPrintWindow", 3 },
    { "NtUserQueryInformationThread", 4 },
    { "NtUserQueryInputContext", 2 },
    { "NtUserQuerySendMessage", 1 },
    { "NtUserRealChildWindowFromPoint", 3 },
    { "NtUserRealWaitMessageEx", 2 },
    { "NtUserRegisterHotKey", 4 },
    { "NtUserRegisterRawInputDevices", 3 },
    { "NtUserRegisterTasklist", 1 },
    { "NtUserRegisterUserApiHook", 4 },
    { "NtUserRemoteConnect", 3 },
    { "NtUserRemoteRedrawRectangle", 4 },
    { "NtUserRemoteRedrawScreen", 0 },
    { "NtUserRemoteStopScreenUpdates", 0 },
    { "NtUserResolveDesktopForWOW", 1 },
    { "NtUserSetAppImeLevel", 2 },
    { "NtUserSetClassWord", 3 },
    { "NtUserSetCursorContents", 2 },
    { "NtUserSetImeHotKey", 5 },
    { "NtUserSetImeInfoEx", 1 },
    { "NtUserSetImeOwnerWindow", 2 },
    { "NtUserSetInternalWindowPos", 4 },
    { "NtUserSetLayeredWindowAttributes", 4 },
    { "NtUserSetLogonNotifyWindow", 1 },
    { "NtUserSetMenu", 3 },
    { "NtUserSetMenuContextHelpId", 2 },
    { "NtUserSetMenuFlagRtoL", 1 },
    { "NtUserSetObjectInformation", 4 },
    { "NtUserSetShellWindowEx", 2 },
    { "NtUserSetSysColors", 4 },
    { "NtUserSetSystemCursor", 2 },
    { "NtUserSetSystemTimer", 4 },
    { "NtUserSetThreadLayoutHandles", 2 },
    { "NtUserSetWindowStationUser", 4 },
    { "NtUserSoundSentry", 0 },
    { "NtUserSwitchDesktop", 1 },
    { "NtUserTestForInteractiveUser", 1 },
    { "NtUserTrackPopupMenuEx", 6 },
    { "NtUserUnloadKeyboardLayout", 1 },
    { "NtUserUnlockWindowStation", 1 },
    { "NtUserUnregisterHotKey", 2 },
    { "NtUserUnregisterUserApiHook", 0 },
    { "NtUserUpdateInputContext", 3 },
    { "NtUserUpdateInstance", 3 },
    { "NtUserUpdateLayeredWindow", 10 },
    { "NtUserUpdatePerUserSystemParameters", 2 },
    { "NtUserUserHandleGrantAccess", 3 },
    { "NtUserValidateHandleSecure", 1 },
    { "NtUserWaitForInputIdle", 3 },
    { "NtUserWaitForMsgAndEvent", 1 },
    { "NtUserSetClassLongPtr", 4 },
    { "NtUserSetWindowLongPtr", 4 },
    { "NtUserWin32PoolAllocationStats", 6 },
    { "NtUserYieldTask", 0 },
    { "NtDxEngGetRedirectionBitmap", 1 },
    { "NtGdiDdDDICreateDCFromMemory", 1 },
    { "NtGdiDdDDIDestroyDCFromMemory", 1 },
    { "NtGdiGetFontFamilyInfo", 4 },
    { "NtGdiOffsetViewportOrgEx", 4 },
    { "NtGdiOffsetWindowOrgEx", 4 },
    { "NtGdiSetViewportOrgEx", 4 },
    { "NtGdiSetWindowOrgEx", 4 },
    { "NtUserDbgWin32HeapFail", 2 },
    { "NtUserDbgWin32HeapStat", 2 },
    { "NtUserGetMonitorInfo", 2 },
    { "NtUserMonitorFromPoint", 3 },
    { "NtUserMonitorFromRect", 2 },
    { "NtUserMonitorFromWindow", 2 },
    { "NtUserSetDbgTag", 2 },
    { "NtUserSetDbgTagCount", 1 },
    { "NtUserSetRipFlags", 1 },
    { "NtUserSetScrollBarInfo", 3 },
    { "NtGdiDdDDICheckExclusiveOwnership", 0 },
    { "NtGdiDdDDICreateAllocation", 1 },
    { "NtGdiDdDDICheckMonitorPowerState", 1 },
    { "NtGdiDdDDICheckOcclusion", 1 },
    { "NtGdiDdDDICloseAdapter", 1 },
    { "NtGdiDdDDICreateContext", 1 },
    { "NtGdiDdDDICreateDevice", 1 },
    { "NtGdiDdDDICreateOverlay", 1 },
    { "NtGdiDdDDICreateSynchronizationObject", 1 },
    { "NtGdiDdDDIWaitForVerticalBlankEvent", 1 },
    { "NtGdiDdDDIWaitForIdle", 1 },
    { "NtGdiDdDDIUpdateOverlay", 1 },
    { "NtGdiDdDDIUnlock", 1 },
    { "NtGdiDdDDIDestroyAllocation", 1 },
    { "NtGdiDdDDIDestroyContext", 1 },
    { "NtGdiDdDDIDestroyDevice", 1 },
    { "NtGdiDdDDIDestroyOverlay", 1 },
    { "NtGdiDdDDIDestroySynchronizationObject", 1 },
    { "NtGdiDdDDIEscape", 1 },
    { "NtGdiDdDDIFlipOverlay", 1 },
    { "NtGdiDdDDIGetContextSchedulingPriority", 1 },
    { "NtGdiDdDDIGetDeviceState", 1 },
    { "NtGdiDdDDIGetDisplayModeList", 1 },
    { "NtGdiDdDDIGetMultisampleMethodList", 1 },
    { "NtGdiDdDDIGetPresentHistory", 1 },
    { "NtGdiDdDDIGetProcessSchedulingPriorityClass", 2 },
    { "NtGdiDdDDIGetRuntimeData", 1 },
    { "NtGdiDdDDIGetScanLine", 1 },
    { "NtGdiDdDDIGetSharedPrimaryHandle", 1 },
    { "NtGdiDdDDIInvalidateActiveVidPn", 1 },
    { "NtGdiDdDDILock", 1 },
    { "NtGdiDdDDIOpenAdapterFromDeviceName", 1 },
    { "NtGdiDdDDIOpenAdapterFromGdiDisplayName", 1 },
    { "NtGdiDdDDIOpenAdapterFromHdc", 1 },
    { "NtGdiDdDDIOpenResource", 1 },
    { "NtGdiDdDDIPollDisplayChildren", 1 },
    { "NtGdiDdDDIPresent", 1 },
    { "NtGdiDdDDIQueryAdapterInfo", 1 },
    { "NtGdiDdDDIQueryAllocationResidency", 1 },
    { "NtGdiDdDDIQueryResourceInfo", 1 },
    { "NtGdiDdDDIQueryStatistics", 1 },
    { "NtGdiDdDDIReleaseProcessVidPnSourceOwners", 1 },
    { "NtGdiDdDDIRender", 1 },
    { "NtGdiDdDDISetAllocationPriority", 1 },
    { "NtGdiDdDDISetContextSchedulingPriority", 1 },
    { "NtGdiDdDDISetDisplayMode", 1 },
    { "NtGdiDdDDISetDisplayPrivateDriverFormat", 1 },
    { "NtGdiDdDDISetGammaRamp", 1 },
    { "NtGdiDdDDISetProcessSchedulingPriorityClass", 2 },
    { "NtGdiDdDDISetQueuedLimit", 1 },
    { "NtGdiDdDDISetVidPnSourceOwner", 1 },
    { "NtGdiDdDDISharedPrimaryLockNotification", 1 },
    { "NtGdiDdDDISharedPrimaryUnLockNotification", 1 },
    { "NtGdiDdDDISignalSynchronizationObject", 1 },
    { "NtGdiDdDDIWaitForSynchronizationObject", 1 },
    { "NtGdiGetFontFileData", 5 },
    { "NtGdiGetFontFileInfo", 5 },
    { "NtGdiGetFontRealizationInfo", 2 },
};
#define W32K_NCALLS 743

/* i386's win32k calls (not/w32ksvc32.lst, a WoW64 program's: 0200): their x64 number - 0x1000 (-1: none), argument count */
static const struct { short nr; unsigned char nargs; } w32k32_calls[] = {
    { 295, 1 }, /* NtGdiAbortDoc */
    { 296, 1 }, /* NtGdiAbortPath */
    { 298, 6 }, /* NtGdiAddFontResourceW */
    { 299, 4 }, /* NtGdiAddRemoteFontToDC */
    { 278, 5 }, /* NtGdiAddFontMemResourceEx */
    { 503, 2 }, /* NtGdiRemoveMergeFont */
    { 300, 3 }, /* NtGdiAddRemoteMMInstanceToDC */
    { 125, 12 }, /* NtGdiAlphaBlend */
    { 301, 6 }, /* NtGdiAngleArc */
    { 302, 0 }, /* NtGdiAnyLinkedFonts */
    { 438, 1 }, /* NtGdiFontIsLinked */
    { 303, 10 }, /* NtGdiArcInternal */
    { 271, 1 }, /* NtGdiBeginPath */
    { 8, 11 }, /* NtGdiBitBlt */
    { 312, 1 }, /* NtGdiCancelDC */
    { 314, 8 }, /* NtGdiCheckBitmapBits */
    { 261, 1 }, /* NtGdiCloseFigure */
    { 315, 2 }, /* NtGdiClearBitmapAttributes */
    { 316, 2 }, /* NtGdiClearBrushAttributes */
    { 317, 6 }, /* NtGdiColorCorrectPalette */
    { 51, 4 }, /* NtGdiCombineRgn */
    { 244, 3 }, /* NtGdiCombineTransform */
    { 140, 1 }, /* NtGdiComputeXformCoefficients */
    { 109, 4 }, /* NtGdiConsoleTextOut */
    { 318, 2 }, /* NtGdiConvertMetafileRect */
    { 108, 5 }, /* NtGdiCreateBitmap */
    { 190, 1 }, /* NtGdiCreateClientObj */
    { 292, 1 }, /* NtGdiCreateColorSpace */
    { 319, 8 }, /* NtGdiCreateColorTransform */
    { 74, 3 }, /* NtGdiCreateCompatibleBitmap */
    { 84, 1 }, /* NtGdiCreateCompatibleDC */
    { 117, 6 }, /* NtGdiCreateDIBBrush */
    { 160, 11 }, /* NtGdiCreateDIBitmapInternal */
    { 155, 9 }, /* NtGdiCreateDIBSection */
    { 320, 4 }, /* NtGdiCreateEllipticRgn */
    { 241, 1 }, /* NtGdiCreateHalftonePalette */
    { 321, 3 }, /* NtGdiCreateHatchBrushInternal */
    { 322, 1 }, /* NtGdiCreateMetafileDC */
    { 176, 2 }, /* NtGdiCreatePaletteInternal */
    { 181, 3 }, /* NtGdiCreatePatternBrushInternal */
    { 86, 4 }, /* NtGdiCreatePen */
    { 133, 4 }, /* NtGdiCreateRectRgn */
    { 323, 6 }, /* NtGdiCreateRoundRectRgn */
    { 324, 6 }, /* NtGdiCreateServerMetaFile */
    { 188, 2 }, /* NtGdiCreateSolidBrush */
    { 325, 4 }, /* NtGdiD3dContextCreate */
    { 326, 1 }, /* NtGdiD3dContextDestroy */
    { 327, 1 }, /* NtGdiD3dContextDestroyAll */
    { 328, 1 }, /* NtGdiD3dValidateTextureStageState */
    { 100, 7 }, /* NtGdiD3dDrawPrimitives2 */
    { 348, 1 }, /* NtGdiDdGetDriverState */
    { 329, 3 }, /* NtGdiDdAddAttachedSurface */
    { 330, 3 }, /* NtGdiDdAlphaBlt */
    { 331, 2 }, /* NtGdiDdAttachSurface */
    { 332, 2 }, /* NtGdiDdBeginMoCompFrame */
    { 126, 3 }, /* NtGdiDdBlt */
    { 166, 2 }, /* NtGdiDdCanCreateSurface */
    { 333, 2 }, /* NtGdiDdCanCreateD3DBuffer */
    { 334, 2 }, /* NtGdiDdColorControl */
    { 336, 1 }, /* NtGdiDdCreateDirectDrawObject */
    { 167, 8 }, /* NtGdiDdCreateSurface */
    { 335, 8 }, /* NtGdiDdCreateD3DBuffer */
    { 337, 2 }, /* NtGdiDdCreateMoComp */
    { 199, 6 }, /* NtGdiDdCreateSurfaceObject */
    { 338, 1 }, /* NtGdiDdDeleteDirectDrawObject */
    { 162, 1 }, /* NtGdiDdDeleteSurfaceObject */
    { 340, 2 }, /* NtGdiDdDestroyMoComp */
    { 169, 2 }, /* NtGdiDdDestroySurface */
    { 339, 1 }, /* NtGdiDdDestroyD3DBuffer */
    { 341, 2 }, /* NtGdiDdEndMoCompFrame */
    { 342, 5 }, /* NtGdiDdFlip */
    { 343, 2 }, /* NtGdiDdFlipToGDISurface */
    { 344, 2 }, /* NtGdiDdGetAvailDriverMemory */
    { 345, 2 }, /* NtGdiDdGetBltStatus */
    { 346, 2 }, /* NtGdiDdGetDC */
    { 347, 2 }, /* NtGdiDdGetDriverInfo */
    { 349, 3 }, /* NtGdiDdGetDxHandle */
    { 350, 2 }, /* NtGdiDdGetFlipStatus */
    { 351, 2 }, /* NtGdiDdGetInternalMoCompInfo */
    { 352, 2 }, /* NtGdiDdGetMoCompBuffInfo */
    { 354, 2 }, /* NtGdiDdGetMoCompGuids */
    { 353, 2 }, /* NtGdiDdGetMoCompFormats */
    { 355, 2 }, /* NtGdiDdGetScanLine */
    { 356, 3 }, /* NtGdiDdLock */
    { 201, 2 }, /* NtGdiDdLockD3D */
    { 357, 11 }, /* NtGdiDdQueryDirectDrawObject */
    { 358, 2 }, /* NtGdiDdQueryMoCompStatus */
    { 359, 2 }, /* NtGdiDdReenableDirectDrawObject */
    { 360, 1 }, /* NtGdiDdReleaseDC */
    { 361, 2 }, /* NtGdiDdRenderMoComp */
    { 174, 2 }, /* NtGdiDdResetVisrgn */
    { 362, 2 }, /* NtGdiDdSetColorKey */
    { 363, 2 }, /* NtGdiDdSetExclusiveMode */
    { 364, 3 }, /* NtGdiDdSetGammaRamp */
    { 198, 3 }, /* NtGdiDdCreateSurfaceEx */
    { 365, 3 }, /* NtGdiDdSetOverlayPosition */
    { 366, 2 }, /* NtGdiDdUnattachSurface */
    { 367, 2 }, /* NtGdiDdUnlock */
    { 202, 2 }, /* NtGdiDdUnlockD3D */
    { 368, 3 }, /* NtGdiDdUpdateOverlay */
    { 369, 2 }, /* NtGdiDdWaitForVerticalBlank */
    { 375, 2 }, /* NtGdiDvpCanCreateVideoPort */
    { 376, 2 }, /* NtGdiDvpColorControl */
    { 377, 2 }, /* NtGdiDvpCreateVideoPort */
    { 378, 2 }, /* NtGdiDvpDestroyVideoPort */
    { 379, 4 }, /* NtGdiDvpFlipVideoPort */
    { 380, 2 }, /* NtGdiDvpGetVideoPortBandwidth */
    { 382, 2 }, /* NtGdiDvpGetVideoPortField */
    { 383, 2 }, /* NtGdiDvpGetVideoPortFlipStatus */
    { 384, 2 }, /* NtGdiDvpGetVideoPortInputFormats */
    { 385, 2 }, /* NtGdiDvpGetVideoPortLine */
    { 386, 2 }, /* NtGdiDvpGetVideoPortOutputFormats */
    { 381, 2 }, /* NtGdiDvpGetVideoPortConnectInfo */
    { 387, 2 }, /* NtGdiDvpGetVideoSignalStatus */
    { 389, 4 }, /* NtGdiDvpUpdateVideoPort */
    { 390, 2 }, /* NtGdiDvpWaitForVideoPortSync */
    { 374, 3 }, /* NtGdiDvpAcquireNotification */
    { 388, 2 }, /* NtGdiDvpReleaseNotification */
    { 391, 6 }, /* NtGdiDxgGenericThunk */
    { 136, 1 }, /* NtGdiDeleteClientObj */
    { 293, 1 }, /* NtGdiDeleteColorSpace */
    { 370, 2 }, /* NtGdiDeleteColorTransform */
    { 34, 1 }, /* NtGdiDeleteObjectApp */
    { 371, 4 }, /* NtGdiDescribePixelFormat */
    { 467, 2 }, /* NtGdiGetPerBandInfo */
    { 372, 4 }, /* NtGdiDoBanding */
    { 70, 6 }, /* NtGdiDoPalette */
    { 373, 4 }, /* NtGdiDrawEscape */
    { 392, 5 }, /* NtGdiEllipse */
    { 393, 1 }, /* NtGdiEnableEudc */
    { 394, 1 }, /* NtGdiEndDoc */
    { 395, 1 }, /* NtGdiEndPage */
    { 272, 1 }, /* NtGdiEndPath */
    { 165, 5 }, /* NtGdiEnumFontChunk */
    { 163, 1 }, /* NtGdiEnumFontClose */
    { 164, 7 }, /* NtGdiEnumFontOpen */
    { 426, 4 }, /* NtGdiEnumObjects */
    { 279, 2 }, /* NtGdiEqualRgn */
    { 427, 7 }, /* NtGdiEudcLoadUnloadLink */
    { 154, 5 }, /* NtGdiExcludeClipRect */
    { 175, 11 }, /* NtGdiExtCreatePen */
    { 139, 3 }, /* NtGdiExtCreateRegion */
    { 284, 8 }, /* NtGdiExtEscape */
    { 428, 5 }, /* NtGdiExtFloodFill */
    { 81, 3 }, /* NtGdiExtGetObjectW */
    { 45, 3 }, /* NtGdiExtSelectClipRgn */
    { 55, 9 }, /* NtGdiExtTextOutW */
    { 273, 1 }, /* NtGdiFillPath */
    { 216, 3 }, /* NtGdiFillRgn */
    { 437, 1 }, /* NtGdiFlattenPath */
    { 17, 0 }, /* NtGdiFlush */
    { 439, 2 }, /* NtGdiForceUFIMapping */
    { 440, 5 }, /* NtGdiFrameRgn */
    { 441, 5 }, /* NtGdiFullscreenControl */
    { 103, 4 }, /* NtGdiGetAndSetDCDword */
    { 66, 2 }, /* NtGdiGetAppClipBox */
    { 226, 3 }, /* NtGdiGetBitmapBits */
    { 257, 2 }, /* NtGdiGetBitmapDimension */
    { 442, 3 }, /* NtGdiGetBoundsRect */
    { 443, 6 }, /* NtGdiGetCharABCWidthsW */
    { 444, 6 }, /* NtGdiGetCharacterPlacementW */
    { 9, 1 }, /* NtGdiGetCharSet */
    { 203, 6 }, /* NtGdiGetCharWidthW */
    { 208, 2 }, /* NtGdiGetCharWidthInfo */
    { 445, 2 }, /* NtGdiGetColorAdjustment */
    { 446, 1 }, /* NtGdiGetColorSpaceforBitmap */
    { 62, 3 }, /* NtGdiGetDCDword */
    { 156, 1 }, /* NtGdiGetDCforBitmap */
    { 52, 2 }, /* NtGdiGetDCObject */
    { 115, 3 }, /* NtGdiGetDCPoint */
    { 447, 2 }, /* NtGdiGetDeviceCaps */
    { 449, 2 }, /* NtGdiGetDeviceGammaRamp */
    { 448, 2 }, /* NtGdiGetDeviceCapsAll */
    { 134, 9 }, /* NtGdiGetDIBitsInternal */
    { 452, 2 }, /* NtGdiGetETM */
    { 455, 3 }, /* NtGdiGetEudcTimeStampEx */
    { 219, 5 }, /* NtGdiGetFontData */
    { 456, 7 }, /* NtGdiGetFontResourceInfoInternalW */
    { 458, 5 }, /* NtGdiGetGlyphIndicesW */
    { 459, 6 }, /* NtGdiGetGlyphIndicesWInternal */
    { 460, 8 }, /* NtGdiGetGlyphOutline */
    { 461, 3 }, /* NtGdiGetKerningPairs */
    { 462, 3 }, /* NtGdiGetLinkedUFIs */
    { 463, 2 }, /* NtGdiGetMiterLimit */
    { 464, 3 }, /* NtGdiGetMonitorID */
    { 113, 2 }, /* NtGdiGetNearestColor */
    { 200, 2 }, /* NtGdiGetNearestPaletteIndex */
    { 465, 2 }, /* NtGdiGetObjectBitmapHandle */
    { 183, 4 }, /* NtGdiGetOutlineTextMetricsInternalW */
    { 466, 4 }, /* NtGdiGetPath */
    { 195, 3 }, /* NtGdiGetPixel */
    { 42, 3 }, /* NtGdiGetRandomRgn */
    { 235, 2 }, /* NtGdiGetRasterizerCaps */
    { 468, 3 }, /* NtGdiGetRealizationInfo */
    { 63, 3 }, /* NtGdiGetRegionData */
    { 102, 2 }, /* NtGdiGetRgnBox */
    { 469, 7 }, /* NtGdiGetServerMetaFileBits */
    { 470, 4 }, /* NtGdiGetSpoolMessage */
    { 471, 5 }, /* NtGdiGetStats */
    { 212, 1 }, /* NtGdiGetStockObject */
    { 472, 5 }, /* NtGdiGetStringBitmapW */
    { 280, 1 }, /* NtGdiGetSystemPaletteUse */
    { 76, 3 }, /* NtGdiGetTextCharsetInfo */
    { 149, 5 }, /* NtGdiGetTextExtent */
    { 473, 8 }, /* NtGdiGetTextExtentExW */
    { 129, 4 }, /* NtGdiGetTextFaceW */
    { 118, 3 }, /* NtGdiGetTextMetricsW */
    { 224, 3 }, /* NtGdiGetTransform */
    { 474, 6 }, /* NtGdiGetUFI */
    { 453, 7 }, /* NtGdiGetEmbUFI */
    { 475, 10 }, /* NtGdiGetUFIPathname */
    { 454, 0 }, /* NtGdiGetEmbedFonts */
    { 313, 2 }, /* NtGdiChangeGhostFont */
    { 297, 2 }, /* NtGdiAddEmbFontToDC */
    { 457, 2 }, /* NtGdiGetFontUnicodeRanges */
    { 105, 7 }, /* NtGdiGetWidthTable */
    { 476, 6 }, /* NtGdiGradientFill */
    { 92, 5 }, /* NtGdiHfontCreate */
    { 479, 8 }, /* NtGdiIcmBrushInfo */
    { 480, 0 }, /* NtGdiInit */
    { 481, 0 }, /* NtGdiInitSpool */
    { 31, 5 }, /* NtGdiIntersectClipRect */
    { 101, 2 }, /* NtGdiInvertRgn */
    { 64, 3 }, /* NtGdiLineTo */
    { 482, 5 }, /* NtGdiMakeFontDir */
    { 483, 2 }, /* NtGdiMakeInfoDC */
    { 104, 13 }, /* NtGdiMaskBlt */
    { 218, 3 }, /* NtGdiModifyWorldTransform */
    { 487, 1 }, /* NtGdiMonoBitmap */
    { 488, 4 }, /* NtGdiMoveTo */
    { 489, 3 }, /* NtGdiOffsetClipRgn */
    { 127, 3 }, /* NtGdiOffsetRgn */
    { 222, 7 }, /* NtGdiOpenDCW */
    { 89, 6 }, /* NtGdiPatBlt */
    { 111, 5 }, /* NtGdiPolyPatBlt */
    { 495, 1 }, /* NtGdiPathToRegion */
    { 496, 11 }, /* NtGdiPlgBlt */
    { 497, 4 }, /* NtGdiPolyDraw */
    { 71, 5 }, /* NtGdiPolyPolyDraw */
    { 498, 4 }, /* NtGdiPolyTextOutW */
    { 499, 3 }, /* NtGdiPtInRegion */
    { 500, 3 }, /* NtGdiPtVisible */
    { 501, 3 }, /* NtGdiQueryFonts */
    { 249, 1 }, /* NtGdiQueryFontAssocInfo */
    { 145, 5 }, /* NtGdiRectangle */
    { 193, 2 }, /* NtGdiRectInRegion */
    { 50, 2 }, /* NtGdiRectVisible */
    { 502, 6 }, /* NtGdiRemoveFontResourceW */
    { 281, 1 }, /* NtGdiRemoveFontMemResourceEx */
    { 504, 5 }, /* NtGdiResetDC */
    { 505, 2 }, /* NtGdiResizePalette */
    { 57, 2 }, /* NtGdiRestoreDC */
    { 506, 7 }, /* NtGdiRoundRect */
    { 58, 1 }, /* NtGdiSaveDC */
    { 512, 6 }, /* NtGdiScaleViewportExtEx */
    { 513, 6 }, /* NtGdiScaleWindowExtEx */
    { 11, 2 }, /* NtGdiSelectBitmap */
    { 514, 2 }, /* NtGdiSelectBrush */
    { 515, 2 }, /* NtGdiSelectClipPath */
    { 56, 2 }, /* NtGdiSelectFont */
    { 516, 2 }, /* NtGdiSelectPen */
    { 517, 2 }, /* NtGdiSetBitmapAttributes */
    { 184, 3 }, /* NtGdiSetBitmapBits */
    { 285, 4 }, /* NtGdiSetBitmapDimension */
    { 255, 3 }, /* NtGdiSetBoundsRect */
    { 518, 2 }, /* NtGdiSetBrushAttributes */
    { 177, 4 }, /* NtGdiSetBrushOrg */
    { 519, 2 }, /* NtGdiSetColorAdjustment */
    { 520, 2 }, /* NtGdiSetColorSpace */
    { 521, 2 }, /* NtGdiSetDeviceGammaRamp */
    { 40, 16 }, /* NtGdiSetDIBitsToDeviceInternal */
    { 286, 1 }, /* NtGdiSetFontEnumeration */
    { 522, 3 }, /* NtGdiSetFontXform */
    { 523, 3 }, /* NtGdiSetIcmMode */
    { 524, 3 }, /* NtGdiSetLinkedUFIs */
    { 525, 3 }, /* NtGdiSetMagicColors */
    { 232, 1 }, /* NtGdiSetMetaRgn */
    { 233, 3 }, /* NtGdiSetMiterLimit */
    { 450, 1 }, /* NtGdiGetDeviceWidth */
    { 486, 1 }, /* NtGdiMirrorWindowOrg */
    { 151, 3 }, /* NtGdiSetLayout */
    { 179, 4 }, /* NtGdiSetPixel */
    { 527, 2 }, /* NtGdiSetPixelFormat */
    { 528, 5 }, /* NtGdiSetRectRgn */
    { 530, 2 }, /* NtGdiSetSystemPaletteUse */
    { 531, 3 }, /* NtGdiSetTextJustification */
    { 267, 3 }, /* NtGdiSetupPublicCFONT */
    { 234, 5 }, /* NtGdiSetVirtualResolution */
    { 529, 3 }, /* NtGdiSetSizeDevice */
    { 532, 4 }, /* NtGdiStartDoc */
    { 533, 1 }, /* NtGdiStartPage */
    { 48, 12 }, /* NtGdiStretchBlt */
    { 130, 16 }, /* NtGdiStretchDIBitsInternal */
    { 534, 1 }, /* NtGdiStrokeAndFillPath */
    { 535, 1 }, /* NtGdiStrokePath */
    { 536, 1 }, /* NtGdiSwapBuffers */
    { 114, 5 }, /* NtGdiTransformPoints */
    { 537, 11 }, /* NtGdiTransparentBlt */
    { 539, 2 }, /* NtGdiUnloadPrinterDriver */
    { 540, 1 }, /* NtGdiUnmapMemFont */
    { 143, 1 }, /* NtGdiUnrealizeObject */
    { 541, 1 }, /* NtGdiUpdateColors */
    { 543, 1 }, /* NtGdiWidenPath */
    { 294, 2 }, /* NtUserActivateKeyboardLayout */
    { 215, 3 }, /* NtUserAlterWindowStyle */
    { 549, 3 }, /* NtUserAssociateInputContext */
    { 240, 3 }, /* NtUserAttachThreadInput */
    { 22, 2 }, /* NtUserBeginPaint */
    { 207, 8 }, /* NtUserBitBltSysBmp */
    { 550, 1 }, /* NtUserBlockInput */
    { 551, 4 }, /* NtUserBuildHimcList */
    { 27, 7 }, /* NtUserBuildHwndList */
    { 178, 4 }, /* NtUserBuildNameList */
    { 552, 4 }, /* NtUserBuildPropList */
    { 274, 2 }, /* NtUserCallHwnd */
    { 32, 2 }, /* NtUserCallHwndLock */
    { 553, 2 }, /* NtUserCallHwndOpt */
    { 159, 3 }, /* NtUserCallHwndParam */
    { 38, 3 }, /* NtUserCallHwndParamLock */
    { 20, 2 }, /* NtUserCallMsgFilter */
    { 29, 4 }, /* NtUserCallNextHookEx */
    { 5, 1 }, /* NtUserCallNoParam */
    { 2, 2 }, /* NtUserCallOneParam */
    { 41, 3 }, /* NtUserCallTwoParam */
    { 287, 2 }, /* NtUserChangeClipboardChain */
    { 554, 4 }, /* NtUserChangeDisplaySettings */
    { 116, 2 }, /* NtUserCheckImeHotKey */
    { 264, 3 }, /* NtUserCheckMenuItem */
    { 555, 4 }, /* NtUserChildWindowFromPointEx */
    { 556, 1 }, /* NtUserClipCursor */
    { 210, 0 }, /* NtUserCloseClipboard */
    { 170, 1 }, /* NtUserCloseDesktop */
    { 185, 1 }, /* NtUserCloseWindowStation */
    { 227, 3 }, /* NtUserConsoleControl */
    { 258, 2 }, /* NtUserConvertMemHandle */
    { 43, 3 }, /* NtUserCopyAcceleratorTable */
    { 277, 0 }, /* NtUserCountClipboardFormats */
    { 245, 2 }, /* NtUserCreateAcceleratorTable */
    { 49, 4 }, /* NtUserCreateCaret */
    { 557, 5 }, /* NtUserCreateDesktop */
    { 558, 1 }, /* NtUserCreateInputContext */
    { 239, 4 }, /* NtUserCreateLocalMemHandle */
    { 119, 15 }, /* NtUserCreateWindowEx */
    { 559, 7 }, /* NtUserCreateWindowStation */
    { 561, 3 }, /* NtUserDdeGetQualityOfService */
    { 275, 5 }, /* NtUserDdeInitialize */
    { 562, 3 }, /* NtUserDdeSetQualityOfService */
    { 82, 8 }, /* NtUserDeferWindowPos */
    { 128, 2 }, /* NtUserDefSetText */
    { 192, 3 }, /* NtUserDeleteMenu */
    { 259, 1 }, /* NtUserDestroyAcceleratorTable */
    { 157, 2 }, /* NtUserDestroyCursor */
    { 563, 1 }, /* NtUserDestroyInputContext */
    { 225, 1 }, /* NtUserDestroyMenu */
    { 158, 1 }, /* NtUserDestroyWindow */
    { 564, 1 }, /* NtUserDisableThreadIme */
    { 53, 1 }, /* NtUserDispatchMessage */
    { 565, 3 }, /* NtUserDragDetect */
    { 566, 5 }, /* NtUserDragObject */
    { 567, 4 }, /* NtUserDrawAnimatedRects */
    { 568, 4 }, /* NtUserDrawCaption */
    { 569, 7 }, /* NtUserDrawCaptionTemp */
    { 95, 11 }, /* NtUserDrawIconEx */
    { 570, 5 }, /* NtUserDrawMenuBarTemp */
    { 252, 0 }, /* NtUserEmptyClipboard */
    { 214, 3 }, /* NtUserEnableMenuItem */
    { 187, 3 }, /* NtUserEnableScrollBar */
    { 37, 2 }, /* NtUserEndDeferWindowPosEx */
    { 571, 0 }, /* NtUserEndMenu */
    { 24, 2 }, /* NtUserEndPaint */
    { 251, 4 }, /* NtUserEnumDisplayDevices */
    { 73, 5 }, /* NtUserEnumDisplayMonitors */
    { 282, 4 }, /* NtUserEnumDisplaySettings */
    { 572, 1 }, /* NtUserEvent */
    { 79, 2 }, /* NtUserExcludeUpdateRgn */
    { 138, 4 }, /* NtUserFillWindow */
    { 61, 3 }, /* NtUserFindExistingCursorIcon */
    { 110, 5 }, /* NtUserFindWindowEx */
    { 573, 1 }, /* NtUserFlashWindowEx */
    { 247, 6 }, /* NtUserGetAltTabInfo */
    { 182, 2 }, /* NtUserGetAncestor */
    { 574, 1 }, /* NtUserGetAppImeLevel */
    { 67, 1 }, /* NtUserGetAsyncKeyState */
    { 173, 2 }, /* NtUserGetAtomName */
    { 248, 0 }, /* NtUserGetCaretBlinkTime */
    { 575, 1 }, /* NtUserGetCaretPos */
    { 189, 5 }, /* NtUserGetClassInfo */
    { 124, 3 }, /* NtUserGetClassName */
    { 253, 2 }, /* NtUserGetClipboardData */
    { 237, 3 }, /* NtUserGetClipboardFormatName */
    { 205, 0 }, /* NtUserGetClipboardOwner */
    { 85, 0 }, /* NtUserGetClipboardSequenceNumber */
    { 577, 0 }, /* NtUserGetClipboardViewer */
    { 576, 1 }, /* NtUserGetClipCursor */
    { 578, 2 }, /* NtUserGetComboBoxInfo */
    { 123, 3 }, /* NtUserGetControlBrush */
    { 231, 4 }, /* NtUserGetControlColor */
    { 68, 3 }, /* NtUserGetCPD */
    { 246, 4 }, /* NtUserGetCursorFrameInfo */
    { 579, 1 }, /* NtUserGetCursorInfo */
    { 10, 1 }, /* NtUserGetDC */
    { 147, 3 }, /* NtUserGetDCEx */
    { 186, 0 }, /* NtUserGetDoubleClickTime */
    { 59, 0 }, /* NtUserGetForegroundWindow */
    { 580, 2 }, /* NtUserGetGuiResources */
    { 260, 2 }, /* NtUserGetGUIThreadInfo */
    { 78, 6 }, /* NtUserGetIconInfo */
    { 137, 4 }, /* NtUserGetIconSize */
    { 581, 4 }, /* NtUserGetImeHotKey */
    { 582, 2 }, /* NtUserGetImeInfoEx */
    { 583, 3 }, /* NtUserGetInternalWindowPos */
    { 88, 2 }, /* NtUserGetKeyboardLayoutList */
    { 585, 1 }, /* NtUserGetKeyboardLayoutName */
    { 121, 1 }, /* NtUserGetKeyboardState */
    { 584, 3 }, /* NtUserGetKeyNameText */
    { 3, 1 }, /* NtUserGetKeyState */
    { 587, 1 }, /* NtUserGetListBoxInfo */
    { 197, 4 }, /* NtUserGetMenuBarInfo */
    { 588, 2 }, /* NtUserGetMenuIndex */
    { 589, 4 }, /* NtUserGetMenuItemRect */
    { 6, 4 }, /* NtUserGetMessage */
    { 590, 5 }, /* NtUserGetMouseMovePointsEx */
    { 107, 5 }, /* NtUserGetObjectInformation */
    { 220, 0 }, /* NtUserGetOpenClipboardWindow */
    { 591, 2 }, /* NtUserGetPriorityClipboardFormat */
    { 33, 0 }, /* NtUserGetProcessWindowStation */
    { 592, 3 }, /* NtUserGetRawInputBuffer */
    { 593, 5 }, /* NtUserGetRawInputData */
    { 594, 4 }, /* NtUserGetRawInputDeviceInfo */
    { 595, 3 }, /* NtUserGetRawInputDeviceList */
    { 596, 3 }, /* NtUserGetRegisteredRawInputDevices */
    { 148, 3 }, /* NtUserGetScrollBarInfo */
    { 96, 2 }, /* NtUserGetSystemMenu */
    { 132, 2 }, /* NtUserGetThreadDesktop */
    { 0, 1 }, /* NtUserGetThreadState */
    { 144, 2 }, /* NtUserGetTitleBarInfo */
    { 83, 3 }, /* NtUserGetUpdateRect */
    { 135, 3 }, /* NtUserGetUpdateRgn */
    { 99, 1 }, /* NtUserGetWindowDC */
    { 217, 2 }, /* NtUserGetWindowPlacement */
    { 597, 2 }, /* NtUserGetWOWClass */
    { 598, 3 }, /* NtUserHardErrorControl */
    { 30, 1 }, /* NtUserHideCaret */
    { 599, 4 }, /* NtUserHiliteMenuItem */
    { 600, 2 }, /* NtUserImpersonateDdeClientWindow */
    { 602, 3 }, /* NtUserInitialize */
    { 603, 4 }, /* NtUserInitializeClientPfnArrays */
    { 601, 12 }, /* NtUserInitTask */
    { 98, 3 }, /* NtUserInternalGetWindowText */
    { 4, 3 }, /* NtUserInvalidateRect */
    { 204, 3 }, /* NtUserInvalidateRgn */
    { 46, 1 }, /* NtUserIsClipboardFormatAvailable */
    { 26, 2 }, /* NtUserKillTimer */
    { 604, 7 }, /* NtUserLoadKeyboardLayoutEx */
    { 605, 1 }, /* NtUserLockWindowStation */
    { 268, 1 }, /* NtUserLockWindowUpdate */
    { 606, 0 }, /* NtUserLockWorkStation */
    { 90, 4 }, /* NtUserMapVirtualKeyEx */
    { 609, 4 }, /* NtUserMenuItemFromPoint */
    { 7, 7 }, /* NtUserMessageCall */
    { 610, 3 }, /* NtUserMinMaximize */
    { 607, 0 }, /* NtUserMNDragLeave */
    { 608, 2 }, /* NtUserMNDragOver */
    { 276, 2 }, /* NtUserModifyUserStartupInfoFlags */
    { 93, 6 }, /* NtUserMoveWindow */
    { 611, 3 }, /* NtUserNotifyIMEStatus */
    { 142, 4 }, /* NtUserNotifyProcessCreate */
    { 44, 4 }, /* NtUserNotifyWinEvent */
    { 211, 2 }, /* NtUserOpenClipboard */
    { 171, 3 }, /* NtUserOpenDesktop */
    { 612, 3 }, /* NtUserOpenInputDesktop */
    { 161, 2 }, /* NtUserOpenWindowStation */
    { 283, 1 }, /* NtUserPaintDesktop */
    { 1, 5 }, /* NtUserPeekMessage */
    { 14, 4 }, /* NtUserPostMessage */
    { 94, 4 }, /* NtUserPostThreadMessage */
    { 613, 3 }, /* NtUserPrintWindow */
    { 250, 3 }, /* NtUserProcessConnect */
    { 614, 4 }, /* NtUserQueryInformationThread */
    { 615, 2 }, /* NtUserQueryInputContext */
    { 616, 1 }, /* NtUserQuerySendMessage */
    { 15, 2 }, /* NtUserQueryWindow */
    { 617, 3 }, /* NtUserRealChildWindowFromPoint */
    { 238, 6 }, /* NtUserRealInternalGetMessage */
    { 618, 2 }, /* NtUserRealWaitMessageEx */
    { 18, 4 }, /* NtUserRedrawWindow */
    { 180, 7 }, /* NtUserRegisterClassExWOW */
    { 622, 4 }, /* NtUserRegisterUserApiHook */
    { 619, 4 }, /* NtUserRegisterHotKey */
    { 620, 3 }, /* NtUserRegisterRawInputDevices */
    { 621, 1 }, /* NtUserRegisterTasklist */
    { 54, 1 }, /* NtUserRegisterWindowMessage */
    { 254, 3 }, /* NtUserRemoveMenu */
    { 69, 2 }, /* NtUserRemoveProp */
    { 288, 4 }, /* NtUserResolveDesktop */
    { 627, 1 }, /* NtUserResolveDesktopForWOW */
    { 77, 4 }, /* NtUserSBGetParms */
    { 106, 7 }, /* NtUserScrollDC */
    { 194, 8 }, /* NtUserScrollWindowEx */
    { 28, 3 }, /* NtUserSelectPalette */
    { 131, 3 }, /* NtUserSendInput */
    { 228, 1 }, /* NtUserSetActiveWindow */
    { 628, 2 }, /* NtUserSetAppImeLevel */
    { 72, 1 }, /* NtUserSetCapture */
    { 196, 4 }, /* NtUserSetClassLong */
    { 629, 3 }, /* NtUserSetClassWord */
    { 213, 3 }, /* NtUserSetClipboardData */
    { 289, 1 }, /* NtUserSetClipboardViewer */
    { 291, 2 }, /* NtUserSetConsoleReserveKeys */
    { 25, 1 }, /* NtUserSetCursor */
    { 630, 2 }, /* NtUserSetCursorContents */
    { 168, 4 }, /* NtUserSetCursorIconData */
    { 80, 1 }, /* NtUserSetFocus */
    { 631, 5 }, /* NtUserSetImeHotKey */
    { 632, 1 }, /* NtUserSetImeInfoEx */
    { 633, 2 }, /* NtUserSetImeOwnerWindow */
    { 256, 4 }, /* NtUserSetInformationProcess */
    { 229, 4 }, /* NtUserSetInformationThread */
    { 634, 4 }, /* NtUserSetInternalWindowPos */
    { 243, 1 }, /* NtUserSetKeyboardState */
    { 636, 1 }, /* NtUserSetLogonNotifyWindow */
    { 637, 3 }, /* NtUserSetMenu */
    { 638, 2 }, /* NtUserSetMenuContextHelpId */
    { 263, 3 }, /* NtUserSetMenuDefaultItem */
    { 639, 1 }, /* NtUserSetMenuFlagRtoL */
    { 640, 4 }, /* NtUserSetObjectInformation */
    { 120, 2 }, /* NtUserSetParent */
    { 172, 1 }, /* NtUserSetProcessWindowStation */
    { 75, 3 }, /* NtUserSetProp */
    { 47, 4 }, /* NtUserSetScrollInfo */
    { 641, 2 }, /* NtUserSetShellWindowEx */
    { 642, 4 }, /* NtUserSetSysColors */
    { 643, 2 }, /* NtUserSetSystemCursor */
    { 269, 2 }, /* NtUserSetSystemMenu */
    { 644, 4 }, /* NtUserSetSystemTimer */
    { 146, 1 }, /* NtUserSetThreadDesktop */
    { 645, 2 }, /* NtUserSetThreadLayoutHandles */
    { 221, 2 }, /* NtUserSetThreadState */
    { 23, 4 }, /* NtUserSetTimer */
    { 150, 2 }, /* NtUserSetWindowFNID */
    { 91, 4 }, /* NtUserSetWindowLong */
    { 664, 4 }, /* NtUserSetWindowLongPtr */
    { 230, 2 }, /* NtUserSetWindowPlacement */
    { 35, 7 }, /* NtUserSetWindowPos */
    { 206, 3 }, /* NtUserSetWindowRgn */
    { 262, 3 }, /* NtUserSetWindowsHookAW */
    { 141, 6 }, /* NtUserSetWindowsHookEx */
    { 646, 4 }, /* NtUserSetWindowStationUser */
    { 236, 3 }, /* NtUserSetWindowWord */
    { 265, 8 }, /* NtUserSetWinEventHook */
    { 36, 1 }, /* NtUserShowCaret */
    { 60, 3 }, /* NtUserShowScrollBar */
    { 87, 2 }, /* NtUserShowWindow */
    { 290, 2 }, /* NtUserShowWindowAsync */
    { 647, 0 }, /* NtUserSoundSentry */
    { 648, 1 }, /* NtUserSwitchDesktop */
    { 65, 4 }, /* NtUserSystemParametersInfo */
    { 649, 1 }, /* NtUserTestForInteractiveUser */
    { 270, 2 }, /* NtUserThunkedMenuInfo */
    { 153, 6 }, /* NtUserThunkedMenuItemInfo */
    { 122, 7 }, /* NtUserToUnicodeEx */
    { 223, 1 }, /* NtUserTrackMouseEvent */
    { 650, 6 }, /* NtUserTrackPopupMenuEx */
    { 152, 5 }, /* NtUserCalcMenuBar */
    { 242, 6 }, /* NtUserPaintMenuBar */
    { 16, 3 }, /* NtUserTranslateAccelerator */
    { 13, 2 }, /* NtUserTranslateMessage */
    { 112, 1 }, /* NtUserUnhookWindowsHookEx */
    { 266, 1 }, /* NtUserUnhookWinEvent */
    { 651, 1 }, /* NtUserUnloadKeyboardLayout */
    { 652, 1 }, /* NtUserUnlockWindowStation */
    { 191, 3 }, /* NtUserUnregisterClass */
    { 654, 0 }, /* NtUserUnregisterUserApiHook */
    { 653, 2 }, /* NtUserUnregisterHotKey */
    { 655, 3 }, /* NtUserUpdateInputContext */
    { 656, 3 }, /* NtUserUpdateInstance */
    { 657, 10 }, /* NtUserUpdateLayeredWindow */
    { 586, 4 }, /* NtUserGetLayeredWindowAttributes */
    { 635, 4 }, /* NtUserSetLayeredWindowAttributes */
    { 658, 2 }, /* NtUserUpdatePerUserSystemParameters */
    { 659, 3 }, /* NtUserUserHandleGrantAccess */
    { 660, 1 }, /* NtUserValidateHandleSecure */
    { 209, 2 }, /* NtUserValidateRect */
    { 21, 1 }, /* NtUserValidateTimerCallback */
    { 39, 3 }, /* NtUserVkKeyScanEx */
    { 661, 3 }, /* NtUserWaitForInputIdle */
    { 662, 1 }, /* NtUserWaitForMsgAndEvent */
    { 12, 0 }, /* NtUserWaitMessage */
    { 665, 6 }, /* NtUserWin32PoolAllocationStats */
    { 19, 2 }, /* NtUserWindowFromPoint */
    { 666, 0 }, /* NtUserYieldTask */
    { 623, 3 }, /* NtUserRemoteConnect */
    { 624, 4 }, /* NtUserRemoteRedrawRectangle */
    { 625, 0 }, /* NtUserRemoteRedrawScreen */
    { 626, 0 }, /* NtUserRemoteStopScreenUpdates */
    { 560, 3 }, /* NtUserCtxDisplayIOCtl */
    { 397, 3 }, /* NtGdiEngAssociateSurface */
    { 402, 6 }, /* NtGdiEngCreateBitmap */
    { 405, 4 }, /* NtGdiEngCreateDeviceSurface */
    { 404, 4 }, /* NtGdiEngCreateDeviceBitmap */
    { 406, 6 }, /* NtGdiEngCreatePalette */
    { 400, 3 }, /* NtGdiEngComputeGlyphSet */
    { 401, 6 }, /* NtGdiEngCopyBits */
    { 408, 1 }, /* NtGdiEngDeletePalette */
    { 410, 1 }, /* NtGdiEngDeleteSurface */
    { 411, 3 }, /* NtGdiEngEraseSurface */
    { 425, 1 }, /* NtGdiEngUnlockSurface */
    { 415, 1 }, /* NtGdiEngLockSurface */
    { 398, 11 }, /* NtGdiEngBitBlt */
    { 419, 11 }, /* NtGdiEngStretchBlt */
    { 418, 11 }, /* NtGdiEngPlgBlt */
    { 416, 1 }, /* NtGdiEngMarkBandingSurface */
    { 422, 8 }, /* NtGdiEngStrokePath */
    { 412, 7 }, /* NtGdiEngFillPath */
    { 421, 10 }, /* NtGdiEngStrokeAndFillPath */
    { 417, 5 }, /* NtGdiEngPaint */
    { 414, 9 }, /* NtGdiEngLineTo */
    { 396, 7 }, /* NtGdiEngAlphaBlend */
    { 413, 10 }, /* NtGdiEngGradientFill */
    { 424, 8 }, /* NtGdiEngTransparentBlt */
    { 423, 10 }, /* NtGdiEngTextOut */
    { 420, 13 }, /* NtGdiEngStretchBltROP */
    { 546, 4 }, /* NtGdiXLATEOBJ_cGetPalette */
    { 548, 2 }, /* NtGdiXLATEOBJ_iXlate */
    { 547, 1 }, /* NtGdiXLATEOBJ_hGetColorTransform */
    { 309, 3 }, /* NtGdiCLIPOBJ_bEnum */
    { 310, 5 }, /* NtGdiCLIPOBJ_cEnumStart */
    { 311, 1 }, /* NtGdiCLIPOBJ_ppoGetPath */
    { 409, 1 }, /* NtGdiEngDeletePath */
    { 403, 0 }, /* NtGdiEngCreateClip */
    { 407, 1 }, /* NtGdiEngDeleteClip */
    { 308, 1 }, /* NtGdiBRUSHOBJ_ulGetBrushColor */
    { 306, 2 }, /* NtGdiBRUSHOBJ_pvAllocRbrush */
    { 307, 1 }, /* NtGdiBRUSHOBJ_pvGetRbrush */
    { 305, 1 }, /* NtGdiBRUSHOBJ_hGetColorTransform */
    { 544, 5 }, /* NtGdiXFORMOBJ_bApplyXform */
    { 545, 2 }, /* NtGdiXFORMOBJ_iGetXform */
    { 436, 3 }, /* NtGdiFONTOBJ_vGetInfo */
    { 435, 1 }, /* NtGdiFONTOBJ_pxoGetXform */
    { 430, 5 }, /* NtGdiFONTOBJ_cGetGlyphs */
    { 433, 1 }, /* NtGdiFONTOBJ_pifi */
    { 432, 1 }, /* NtGdiFONTOBJ_pfdg */
    { 431, 2 }, /* NtGdiFONTOBJ_pQueryGlyphAttrs */
    { 434, 2 }, /* NtGdiFONTOBJ_pvTrueTypeFontFile */
    { 429, 2 }, /* NtGdiFONTOBJ_cGetAllGlyphHandles */
    { 507, 3 }, /* NtGdiSTROBJ_bEnum */
    { 508, 3 }, /* NtGdiSTROBJ_bEnumPositionsOnly */
    { 509, 4 }, /* NtGdiSTROBJ_bGetAdvanceWidths */
    { 511, 1 }, /* NtGdiSTROBJ_vEnumStart */
    { 510, 1 }, /* NtGdiSTROBJ_dwGetCodePage */
    { 494, 2 }, /* NtGdiPATHOBJ_vGetBounds */
    { 490, 2 }, /* NtGdiPATHOBJ_bEnum */
    { 492, 1 }, /* NtGdiPATHOBJ_vEnumStart */
    { 493, 4 }, /* NtGdiPATHOBJ_vEnumStartClipLines */
    { 491, 3 }, /* NtGdiPATHOBJ_bEnumClipLines */
    { 451, 1 }, /* NtGdiGetDhpdev */
    { 399, 1 }, /* NtGdiEngCheckAbort */
    { 477, 4 }, /* NtGdiHT_Get8BPPFormatPalette */
    { 478, 6 }, /* NtGdiHT_Get8BPPMaskPalette */
    { 542, 1 }, /* NtGdiUpdateTransform */
    { 526, 4 }, /* NtGdiSetPUMPDOBJ */
    { 304, 2 }, /* NtGdiBRUSHOBJ_DeleteRbrush */
    { 538, 1 }, /* NtGdiUMPDEngFreeUserMem */
    { 97, 3 }, /* NtGdiDrawStream */
    { 675, 2 }, /* NtUserDbgWin32HeapFail */
    { 676, 2 }, /* NtUserDbgWin32HeapStat */
    { 681, 2 }, /* NtUserSetDbgTag */
    { 682, 1 }, /* NtUserSetDbgTagCount */
    { 683, 1 }, /* NtUserSetRipFlags */
    { 485, 2 }, /* NtGdiMakeObjectXferable */
    { 667, 1 }, /* NtDxEngGetRedirectionBitmap */
    { 673, 4 }, /* NtGdiSetViewportOrgEx */
    { 674, 4 }, /* NtGdiSetWindowOrgEx */
    { 670, 4 }, /* NtGdiGetFontFamilyInfo */
    { 671, 4 }, /* NtGdiOffsetViewportOrgEx */
    { 672, 4 }, /* NtGdiOffsetWindowOrgEx */
    { 677, 2 }, /* NtUserGetMonitorInfo */
    { 678, 3 }, /* NtUserMonitorFromPoint */
    { 679, 2 }, /* NtUserMonitorFromRect */
    { 680, 2 }, /* NtUserMonitorFromWindow */
    { 684, 3 }, /* NtUserSetScrollBarInfo */
    { 668, 1 }, /* NtGdiDdDDICreateDCFromMemory */
    { 669, 1 }, /* NtGdiDdDDIDestroyDCFromMemory */
    { 685, 0 }, /* NtGdiDdDDICheckExclusiveOwnership */
    { 686, 1 }, /* NtGdiDdDDICreateAllocation */
    { 687, 1 }, /* NtGdiDdDDICheckMonitorPowerState */
    { 688, 1 }, /* NtGdiDdDDICheckOcclusion */
    { 689, 1 }, /* NtGdiDdDDICloseAdapter */
    { 690, 1 }, /* NtGdiDdDDICreateContext */
    { 691, 1 }, /* NtGdiDdDDICreateDevice */
    { 692, 1 }, /* NtGdiDdDDICreateOverlay */
    { 693, 1 }, /* NtGdiDdDDICreateSynchronizationObject */
    { 694, 1 }, /* NtGdiDdDDIWaitForVerticalBlankEvent */
    { 695, 1 }, /* NtGdiDdDDIWaitForIdle */
    { 696, 1 }, /* NtGdiDdDDIUpdateOverlay */
    { 697, 1 }, /* NtGdiDdDDIUnlock */
    { 698, 1 }, /* NtGdiDdDDIDestroyAllocation */
    { 699, 1 }, /* NtGdiDdDDIDestroyContext */
    { 700, 1 }, /* NtGdiDdDDIDestroyDevice */
    { 701, 1 }, /* NtGdiDdDDIDestroyOverlay */
    { 702, 1 }, /* NtGdiDdDDIDestroySynchronizationObject */
    { 703, 1 }, /* NtGdiDdDDIEscape */
    { 704, 1 }, /* NtGdiDdDDIFlipOverlay */
    { 705, 1 }, /* NtGdiDdDDIGetContextSchedulingPriority */
    { 706, 1 }, /* NtGdiDdDDIGetDeviceState */
    { 707, 1 }, /* NtGdiDdDDIGetDisplayModeList */
    { 708, 1 }, /* NtGdiDdDDIGetMultisampleMethodList */
    { 709, 1 }, /* NtGdiDdDDIGetPresentHistory */
    { 710, 2 }, /* NtGdiDdDDIGetProcessSchedulingPriorityClass */
    { 711, 1 }, /* NtGdiDdDDIGetRuntimeData */
    { 712, 1 }, /* NtGdiDdDDIGetScanLine */
    { 713, 1 }, /* NtGdiDdDDIGetSharedPrimaryHandle */
    { 714, 1 }, /* NtGdiDdDDIInvalidateActiveVidPn */
    { 715, 1 }, /* NtGdiDdDDILock */
    { 716, 1 }, /* NtGdiDdDDIOpenAdapterFromDeviceName */
    { 717, 1 }, /* NtGdiDdDDIOpenAdapterFromGdiDisplayName */
    { 718, 1 }, /* NtGdiDdDDIOpenAdapterFromHdc */
    { 719, 1 }, /* NtGdiDdDDIOpenResource */
    { 720, 1 }, /* NtGdiDdDDIPollDisplayChildren */
    { 721, 1 }, /* NtGdiDdDDIPresent */
    { 722, 1 }, /* NtGdiDdDDIQueryAdapterInfo */
    { 723, 1 }, /* NtGdiDdDDIQueryAllocationResidency */
    { 724, 1 }, /* NtGdiDdDDIQueryResourceInfo */
    { 725, 1 }, /* NtGdiDdDDIQueryStatistics */
    { 726, 1 }, /* NtGdiDdDDIReleaseProcessVidPnSourceOwners */
    { 727, 1 }, /* NtGdiDdDDIRender */
    { 728, 1 }, /* NtGdiDdDDISetAllocationPriority */
    { 729, 1 }, /* NtGdiDdDDISetContextSchedulingPriority */
    { 730, 1 }, /* NtGdiDdDDISetDisplayMode */
    { 731, 1 }, /* NtGdiDdDDISetDisplayPrivateDriverFormat */
    { 732, 1 }, /* NtGdiDdDDISetGammaRamp */
    { 733, 2 }, /* NtGdiDdDDISetProcessSchedulingPriorityClass */
    { 734, 1 }, /* NtGdiDdDDISetQueuedLimit */
    { 735, 1 }, /* NtGdiDdDDISetVidPnSourceOwner */
    { 736, 1 }, /* NtGdiDdDDISharedPrimaryLockNotification */
    { 737, 1 }, /* NtGdiDdDDISharedPrimaryUnLockNotification */
    { 738, 1 }, /* NtGdiDdDDISignalSynchronizationObject */
    { 739, 1 }, /* NtGdiDdDDIWaitForSynchronizationObject */
    { 740, 5 }, /* NtGdiGetFontFileData */
    { 741, 5 }, /* NtGdiGetFontFileInfo */
    { 742, 2 }, /* NtGdiGetFontRealizationInfo */
};
#define W32K32_NCALLS 741
