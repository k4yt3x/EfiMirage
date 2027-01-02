// Optional winload/boot-manager patches must reject absent sections in release builds.
#include <stdio.h>
#include <string.h>

#undef NULL
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "PatchWinload.c"
#pragma GCC diagnostic pop

static unsigned Failures;
#define CHECK(Condition) do { if (!(Condition)) { \
	fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #Condition); ++Failures; \
} } while (0)

UINTN EFIAPI Print(CONST CHAR16* Format, ...) { (void)Format; return 0; }
INTN EFIAPI CompareMem(CONST VOID* First, CONST VOID* Second, UINTN Length)
{
	return memcmp(First, Second, Length);
}
VOID* EFIAPI CopyMem(VOID* To, CONST VOID* From, UINTN Length)
{
	return memcpy(To, From, Length);
}
VOID* EFIAPI ZeroMem(VOID* To, UINTN Length)
{
	return memset(To, 0, Length);
}
VOID* EFIAPI CopyWpMem(VOID* To, CONST VOID* From, UINTN Length)
{
	(void)To; (void)From; (void)Length;
	CHECK(FALSE);
	return To;
}
UINT8* EFIAPI FindFunctionStart(CONST UINT8* ImageBase, PEFI_IMAGE_NT_HEADERS Headers,
	CONST UINT8* Address)
{
	(void)ImageBase; (void)Headers; (void)Address;
	CHECK(FALSE);
	return NULL;
}
ZyanStatus EFIAPI ZydisInit(PEFI_IMAGE_NT_HEADERS Headers, PZYDIS_CONTEXT Context)
{
	(void)Headers; (void)Context;
	CHECK(FALSE);
	return ZYAN_STATUS_FAILED;
}
ZyanStatus ZydisDecoderDecodeFull(CONST ZydisDecoder* Decoder, CONST VOID* Buffer,
	ZyanUSize Length, ZydisDecodedInstruction* Instruction,
	ZydisDecodedOperand Operands[ZYDIS_MAX_OPERAND_COUNT])
{
	(void)Decoder; (void)Buffer; (void)Length; (void)Instruction; (void)Operands;
	CHECK(FALSE);
	return ZYAN_STATUS_FAILED;
}
ZyanStatus ZydisCalcAbsoluteAddress(CONST ZydisDecodedInstruction* Instruction,
	CONST ZydisDecodedOperand* Operand, ZyanU64 RuntimeAddress, ZyanU64* ResultAddress)
{
	(void)Instruction; (void)Operand; (void)RuntimeAddress; (void)ResultAddress;
	CHECK(FALSE);
	return ZYAN_STATUS_FAILED;
}

int main(void)
{
	UINT8 Image[0x2000] = { 0 };
	PEFI_IMAGE_NT_HEADERS Headers = (PEFI_IMAGE_NT_HEADERS)(Image + 0x80);
	Headers->FileHeader.NumberOfSections = 1;
	Headers->FileHeader.SizeOfOptionalHeader = sizeof(EFI_IMAGE_OPTIONAL_HEADER64);
	Headers->OptionalHeader.SizeOfImage = sizeof(Image);
	PEFI_IMAGE_SECTION_HEADER Section = IMAGE_FIRST_SECTION(Headers);
	memcpy(Section->Name, ".rdata", sizeof(".rdata"));
	Section->VirtualAddress = 0x1000;
	Section->SizeOfRawData = 0x100;
	CHECK(PatchImgpFilterValidationFailure(BootmgfwEfi, Image, Headers) == EFI_NOT_FOUND);
	memcpy(Section->Name, ".text", sizeof(".text"));
	CHECK(PatchImgpFilterValidationFailure(WinloadEfi, Image, Headers) == EFI_NOT_FOUND);
	return Failures ? 1 : 0;
}
