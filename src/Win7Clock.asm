; The static x86 runtime references the Windows 8 precise clock through this
; import pointer. Supply the Windows 7 clock with the same stdcall signature.
.386
.model flat
EXTERN _GetSystemTimeAsFileTime@4:PROC
.const
PUBLIC __imp__GetSystemTimePreciseAsFileTime@4
__imp__GetSystemTimePreciseAsFileTime@4 DWORD OFFSET _GetSystemTimeAsFileTime@4
END
