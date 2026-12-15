; Signature-agnostic forwarders for the undocumented dxgi.dll exports.
;
; proxy.cpp forwards the documented exports with their real signatures. The
; rest have no published signature, so each export here is a thunk that
; tail-jumps to the real function with every argument register and the stack
; untouched. The target is looked up on first use by ProxyForwardResolve
; (proxy.cpp), not at load time, so nothing here runs under the loader lock.
;
; The index passed to ProxyForwardResolve is the position in
; kForwardedExports in proxy.cpp -- keep the two lists in the same order.
; Pattern from GridVR's d3d12 proxy (src/dx12-proxy/proxy_forward.asm).

EXTERN ProxyForwardResolve:PROC
EXTERN g_proxyForwardTargets:QWORD

.code

ProxyForwardLookup PROC FRAME
    sub rsp, 88h
    .allocstack 88h
    .endprolog

    mov [rsp+20h], rcx
    mov [rsp+28h], rdx
    mov [rsp+30h], r8
    mov [rsp+38h], r9
    movaps [rsp+40h], xmm0
    movaps [rsp+50h], xmm1
    movaps [rsp+60h], xmm2
    movaps [rsp+70h], xmm3

    mov ecx, eax
    call ProxyForwardResolve            ; never returns null

    mov rcx, [rsp+20h]
    mov rdx, [rsp+28h]
    mov r8,  [rsp+30h]
    mov r9,  [rsp+38h]
    movaps xmm0, [rsp+40h]
    movaps xmm1, [rsp+50h]
    movaps xmm2, [rsp+60h]
    movaps xmm3, [rsp+70h]

    add rsp, 88h
    jmp rax
ProxyForwardLookup ENDP

FORWARD MACRO name, index
PUBLIC name
name PROC
    mov rax, qword ptr [g_proxyForwardTargets + 8 * index]
    test rax, rax
    jz @F
    jmp rax
@@:
    mov eax, index
    jmp ProxyForwardLookup
name ENDP
ENDM

FORWARD ApplyCompatResolutionQuirking,   0
FORWARD CompatString,                    1
FORWARD CompatValue,                     2
FORWARD DXGIDumpJournal,                 3
FORWARD PIXBeginCapture,                 4
FORWARD PIXEndCapture,                   5
FORWARD PIXGetCaptureState,              6
FORWARD SetAppCompatStringPointer,       7
FORWARD UpdateHMDEmulationStatus,        8
FORWARD DXGID3D10CreateDevice,           9
FORWARD DXGID3D10CreateLayeredDevice,   10
FORWARD DXGID3D10GetLayeredDeviceSize,  11
FORWARD DXGID3D10RegisterLayers,        12
FORWARD DXGIDisableVBlankVirtualization, 13
FORWARD DXGIReportAdapterConfiguration, 14

END
