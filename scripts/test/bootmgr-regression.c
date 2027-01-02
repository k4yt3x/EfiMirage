// Exercise the actual boot-manager inline-hook wrapper across returned boot applications.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#undef NULL
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "PatchBootmgr.c"
#pragma GCC diagnostic pop

static unsigned Failures;
#define CHECK(Condition) do { if (!(Condition)) { \
	fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #Condition); ++Failures; \
} } while (0)

static EFI_BOOT_SERVICES BootServices;
static EFI_RUNTIME_SERVICES RuntimeServices;
static EFI_SYSTEM_TABLE SystemTable;
static EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL Console;
static EFI_SIMPLE_TEXT_OUTPUT_MODE Mode;
EFI_BOOT_SERVICES* gBS = &BootServices;
EFI_RUNTIME_SERVICES* gRT = &RuntimeServices;
EFI_SYSTEM_TABLE* gST = &SystemTable;
EFI_HANDLE gBootmgfwHandle = (EFI_HANDLE)1;
BOOLEAN gEfiAtRuntime = FALSE;
EFIMIRAGE_CONFIGURATION_DATA gDriverConfig = { 0 };
static EFI_IMAGE_NT_HEADERS Headers;
static UINT8 Prologue[sizeof(gHookTemplate)];
static INPUT_FILETYPE NextFileType;
static UINTN OriginalCalls, WinloadPatches, InstallCalls, ClearedPolicies;
static BOOLEAN VbsPolicyConfirmed;

static EFI_STATUS EFIAPI Original(EFI_HANDLE AppEntry, VOID* ImageBase,
	UINT32 ImageSize, UINT32 BootOption, VOID* ReturnArguments)
{
	(void)AppEntry; (void)ImageBase; (void)ImageSize; (void)BootOption; (void)ReturnArguments;
	++OriginalCalls;
	return EFI_ABORTED;
}

VOID* EFIAPI CopyMem(VOID* To, CONST VOID* From, UINTN Length)
{
	return memmove(To, From, Length);
}
VOID* EFIAPI CopyWpMem(VOID* To, CONST VOID* From, UINTN Length)
{
	UINTN Address = (UINTN)&Original;
	UINTN Target = (UINTN)To;
	if (Target >= Address && Target - Address < sizeof(Prologue))
	{
		CHECK(Length <= sizeof(Prologue) - (Target - Address));
		if (Length <= sizeof(Prologue) - (Target - Address))
			memcpy(Prologue + Target - Address, From, Length);
		if (Target == Address + gHookTemplateAddressOffset)
			++InstallCalls;
		return To;
	}
	return memmove(To, From, Length);
}
UINTN EFIAPI Print(CONST CHAR16* Format, ...) { (void)Format; return 0; }
INT32 EFIAPI SetConsoleTextColour(UINTN Color, BOOLEAN Clear)
{
	(void)Color; (void)Clear;
	return Mode.Attribute;
}
EFI_STATUS EFIAPI RtlSleep(UINTN Milliseconds) { (void)Milliseconds; return EFI_SUCCESS; }
BOOLEAN EFIAPI WaitForKey(VOID) { CHECK(FALSE); return TRUE; }
static EFI_TPL EFIAPI MockRaiseTpl(EFI_TPL Tpl)
{
	CHECK(Tpl == TPL_HIGH_LEVEL);
	return TPL_APPLICATION;
}
static VOID EFIAPI MockRestoreTpl(EFI_TPL Tpl) { CHECK(Tpl == TPL_APPLICATION); }
static EFI_STATUS EFIAPI MockCursor(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL* This, BOOLEAN Visible)
{
	CHECK(This == &Console && !Visible);
	return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI MockAttribute(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL* This, UINTN Attribute)
{
	CHECK(This == &Console);
	Mode.Attribute = (INT32)Attribute;
	return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI MockClear(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL* This)
{
	CHECK(This == &Console);
	return EFI_SUCCESS;
}

PEFI_IMAGE_NT_HEADERS EFIAPI RtlpImageNtHeaderEx(CONST VOID* Base, UINTN Size)
{
	CHECK(Base != NULL && Size != 0);
	return &Headers;
}
INPUT_FILETYPE EFIAPI GetInputFileType(CONST UINT8* Base, UINTN Size)
{
	CHECK(Base != NULL && Size != 0);
	return NextFileType;
}
CONST CHAR16* EFIAPI FileTypeToString(INPUT_FILETYPE Type)
{
	return Type == WinloadEfi ? L"winload" : L"unknown";
}
EFI_STATUS EFIAPI PatchWinload(CONST VOID* Base, PEFI_IMAGE_NT_HEADERS NtHeaders)
{
	CHECK(Base != NULL && NtHeaders == &Headers);
	++WinloadPatches;
	VbsPolicyConfirmed = TRUE;
	return EFI_SUCCESS;
}
VOID EFIAPI ClearVbsPolicyOrReset(VOID)
{
	++ClearedPolicies;
	VbsPolicyConfirmed = FALSE;
}
EFI_STATUS EFIAPI GetPeFileVersionInfo(CONST VOID* Base, UINTN Size, UINT16* Major, UINT16* Minor,
	UINT16* Build, UINT16* Revision, UINT32* FileFlags)
{
	(void)Base; (void)Size; (void)Major; (void)Minor; (void)Build; (void)Revision; (void)FileFlags;
	CHECK(FALSE);
	return EFI_NOT_FOUND;
}
EFI_STATUS EFIAPI FindPattern(CONST UINT8* Pattern, UINT8 Wildcard, UINT32 Length,
	CONST VOID* Base, UINT32 Size, VOID** Found)
{
	(void)Pattern; (void)Wildcard; (void)Length; (void)Base; (void)Size; (void)Found;
	CHECK(FALSE);
	return EFI_NOT_FOUND;
}
UINT8* EFIAPI FindFunctionStart(CONST UINT8* Base, PEFI_IMAGE_NT_HEADERS NtHeaders,
	CONST UINT8* InFunction)
{
	(void)Base; (void)NtHeaders; (void)InFunction;
	CHECK(FALSE);
	return NULL;
}
EFI_STATUS EFIAPI PatchImgpValidateImageHash(INPUT_FILETYPE Type,
	CONST UINT8* ImageBase, PEFI_IMAGE_NT_HEADERS NtHeaders)
{
	(void)Type; (void)ImageBase; (void)NtHeaders;
	CHECK(FALSE);
	return EFI_NOT_FOUND;
}
EFI_STATUS EFIAPI PatchImgpFilterValidationFailure(INPUT_FILETYPE Type,
	CONST UINT8* ImageBase, PEFI_IMAGE_NT_HEADERS NtHeaders)
{
	(void)Type; (void)ImageBase; (void)NtHeaders;
	CHECK(FALSE);
	return EFI_NOT_FOUND;
}

int main(void)
{
	BootServices.RaiseTPL = MockRaiseTpl;
	BootServices.RestoreTPL = MockRestoreTpl;
	Console.EnableCursor = MockCursor;
	Console.SetAttribute = MockAttribute;
	Console.ClearScreen = MockClear;
	Console.Mode = &Mode;
	SystemTable.ConOut = &Console;
	Mode.Attribute = EFI_LIGHTGRAY;
	gOriginalBootmgfwImgArchStartBootApplication = (VOID*)&Original;
	memset(gBootmgfwImgArchStartBootApplicationBackup, 0x90, sizeof(gHookTemplate));
	PBL_APPLICATION_ENTRY Entry = calloc(1, sizeof(*Entry));
	PBL_RETURN_ARGUMENTS ReturnArgs = calloc(1, sizeof(*ReturnArgs));
	UINT8 Image[1024] = { 0 };
	CHECK(Entry != NULL && ReturnArgs != NULL);
	if (Entry == NULL || ReturnArgs == NULL)
		return 1;

	NextFileType = Unknown;
	CHECK(HookedBootmgfwImgArchStartBootApplication_Eight(Entry, Image, sizeof(Image), 0, ReturnArgs)
		== EFI_ABORTED);
	CHECK(OriginalCalls == 1 && WinloadPatches == 0 && InstallCalls == 1 && ClearedPolicies == 0);
	VOID* HookAddress = NULL;
	memcpy(&HookAddress, Prologue + gHookTemplateAddressOffset, sizeof(HookAddress));
	CHECK(HookAddress == (VOID*)&HookedBootmgfwImgArchStartBootApplication_Eight);

	NextFileType = WinloadEfi;
	CHECK(HookedBootmgfwImgArchStartBootApplication_Eight(Entry, Image, sizeof(Image), 0, ReturnArgs)
		== EFI_ABORTED);
	CHECK(OriginalCalls == 2 && WinloadPatches == 1 && InstallCalls == 2);
	CHECK(ClearedPolicies == 1 && !VbsPolicyConfirmed);

	// A returned winload must not leave a trusted VBS flag for the next menu selection.
	NextFileType = Unknown;
	CHECK(HookedBootmgfwImgArchStartBootApplication_Eight(Entry, Image, sizeof(Image), 0, ReturnArgs)
		== EFI_ABORTED);
	CHECK(OriginalCalls == 3 && InstallCalls == 3 && ClearedPolicies == 1);

	// A successful ExitBootServices path cannot clear the policy or re-arm the hook.
	gEfiAtRuntime = TRUE;
	gBS = NULL;
	CHECK(HookedBootmgfwImgArchStartBootApplication_Eight(Entry, Image, sizeof(Image), 0, ReturnArgs)
		== EFI_ABORTED);
	CHECK(OriginalCalls == 4 && InstallCalls == 3 && ClearedPolicies == 1);
	free(Entry);
	free(ReturnArgs);
	return Failures ? 1 : 0;
}
