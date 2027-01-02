// Execute the actual firmware utilities with bounded host mocks.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#undef NULL
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "util.c"
#pragma GCC diagnostic pop

static unsigned Failures;
#define CHECK(Condition) do { if (!(Condition)) { \
	fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #Condition); ++Failures; \
} } while (0)

KERNEL_PATCH_INFORMATION gKernelPatchInfo;
static EFI_BOOT_SERVICES BootServices;
static EFI_SYSTEM_TABLE SystemTable;
static EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL Console;
static EFI_SIMPLE_TEXT_OUTPUT_MODE Mode;
static EFI_SIMPLE_TEXT_INPUT_PROTOCOL Input;
EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL* gTextInputEx;
EFI_BOOT_SERVICES* gBS = &BootServices;
EFI_SYSTEM_TABLE* gST = &SystemTable;
static EFI_EVENT MockEvent = (EFI_EVENT)1;
static UINTN OutputCalls, WaitCalls, ReadCalls, StallCalls, CloseCalls;
static BOOLEAN TimerFails, WaitFails, CetEnabled, WpEnabled, ProtectWrites;

UINTN EFIAPI StrLen(CONST CHAR16* Text)
{
	UINTN Length = 0;
	while (Text[Length] != 0)
		++Length;
	return Length;
}

CHAR16 EFIAPI CharToUpper(CHAR16 Character)
{
	return Character >= L'a' && Character <= L'z' ? Character - (L'a' - L'A') : Character;
}

UINTN EFIAPI Print(CONST CHAR16* Format, ...) { (void)Format; return 0; }

VOID* EFIAPI CopyMem(VOID* To, CONST VOID* From, UINTN Length)
{
	if (ProtectWrites) CHECK(!WpEnabled && !CetEnabled);
	return memmove(To, From, Length);
}

VOID* EFIAPI SetMem(VOID* To, UINTN Length, UINT8 Value)
{
	if (ProtectWrites) CHECK(!WpEnabled && !CetEnabled);
	return memset(To, Value, Length);
}

UINT64 EFIAPI MultU64x32(UINT64 Multiplicand, UINT32 Multiplier)
{
	return Multiplicand * Multiplier;
}

UINTN EFIAPI AsmReadCr0(VOID) { return WpEnabled ? CR0_WP : 0; }
UINTN EFIAPI AsmWriteCr0(UINTN Value)
{
	CONST UINTN Previous = AsmReadCr0();
	if ((Value & CR0_WP) == 0) CHECK(!CetEnabled);
	WpEnabled = (Value & CR0_WP) != 0;
	return Previous;
}
UINTN EFIAPI AsmReadCr4(VOID) { return CetEnabled ? CR4_CET : 0; }
VOID EFIAPI AsmDisableCet(VOID) { CHECK(CetEnabled); CetEnabled = FALSE; }
VOID EFIAPI AsmEnableCet(VOID) { CHECK(!CetEnabled && WpEnabled); CetEnabled = TRUE; }

UINTN EFIAPI UnicodeVSPrint(CHAR16* Destination, UINTN Size, CONST CHAR16* Format, VA_LIST Marker)
{
	(void)Marker;
	CONST UINTN Remaining = (UINTN)(gKernelPatchInfo.Buffer + ARRAY_SIZE(gKernelPatchInfo.Buffer) - Destination);
	CHECK(Destination >= gKernelPatchInfo.Buffer && Remaining <= ARRAY_SIZE(gKernelPatchInfo.Buffer));
	CHECK(Size <= Remaining * sizeof(CHAR16));
	if (Size < sizeof(CHAR16)) return 0;
	UINTN Length = StrLen(Format);
	if (Length > Size / sizeof(CHAR16) - 1)
		Length = Size / sizeof(CHAR16) - 1;
	for (UINTN i = 0; i < Length; ++i)
		Destination[i] = Format[i];
	Destination[Length] = CHAR_NULL;
	return Length;
}

static EFI_STATUS EFIAPI MockOutput(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL* This, CHAR16* String)
{
	CHECK(This == &Console && StrLen(String) < ARRAY_SIZE(gKernelPatchInfo.Buffer));
	++OutputCalls;
	return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI MockAttribute(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL* This, UINTN Value)
{
	CHECK(This == &Console);
	Mode.Attribute = (INT32)Value;
	return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI MockClear(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL* This)
{
	CHECK(This == &Console);
	return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI MockCreateEvent(UINT32 Type, EFI_TPL Tpl, EFI_EVENT_NOTIFY Notify,
	VOID* Context, EFI_EVENT* Event)
{
	CHECK(Type == EVT_TIMER && Tpl == 0 && Notify == NULL && Context == NULL);
	*Event = MockEvent;
	return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI MockSetTimer(EFI_EVENT Event, EFI_TIMER_DELAY Delay, UINT64 Trigger)
{
	CHECK(Event == MockEvent && Delay == TimerRelative && Trigger != 0);
	return TimerFails ? EFI_DEVICE_ERROR : EFI_SUCCESS;
}
static EFI_STATUS EFIAPI MockWait(UINTN Count, EFI_EVENT* Events, UINTN* Index)
{
	CHECK(Count == 1 && Events[0] == MockEvent && Index != NULL);
	++WaitCalls;
	*Index = 0;
	return WaitFails ? EFI_DEVICE_ERROR : EFI_SUCCESS;
}
static EFI_STATUS EFIAPI MockClose(EFI_EVENT Event)
{
	CHECK(Event == MockEvent);
	++CloseCalls;
	return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI MockStall(UINTN Microseconds)
{
	CHECK(Microseconds > 0);
	++StallCalls;
	return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI MockReadKey(EFI_SIMPLE_TEXT_INPUT_PROTOCOL* This, EFI_INPUT_KEY* Key)
{
	CHECK(This == &Input);
	++ReadCalls;
	Key->ScanCode = SCAN_ESC;
	return EFI_SUCCESS;
}
EFI_TPL EFIAPI EfiGetCurrentTpl(VOID) { return TPL_APPLICATION; }

static void TestMessages(void)
{
	memset(&gKernelPatchInfo, 0, sizeof(gKernelPatchInfo));
	AppendKernelPatchMessage(L"first");
	AppendKernelPatchMessage(L"second");
	CHECK(gKernelPatchInfo.BufferSize == (5 + 1 + 6 + 1) * sizeof(CHAR16));
	CHECK(gKernelPatchInfo.Buffer[5] == 0 && gKernelPatchInfo.Buffer[6] == L's');
	CHECK(gKernelPatchInfo.Buffer[13] == 0);
	OutputCalls = 0;
	PrintKernelPatchInfo();
	CHECK(OutputCalls == 2);

	memset(&gKernelPatchInfo, 0, sizeof(gKernelPatchInfo));
	gKernelPatchInfo.BufferSize = sizeof(gKernelPatchInfo.Buffer) - 4 * sizeof(CHAR16);
	gKernelPatchInfo.KernelBuildNumber = 0x12345678;
	AppendKernelPatchMessage(L"abcd");
	CHECK(gKernelPatchInfo.BufferSize <= sizeof(gKernelPatchInfo.Buffer) - 2 * sizeof(CHAR16));
	CONST UINTN FilledSize = gKernelPatchInfo.BufferSize;
	AppendKernelPatchMessage(L"overflow");
	CHECK(gKernelPatchInfo.BufferSize == FilledSize);
	CHECK(gKernelPatchInfo.KernelBuildNumber == 0x12345678);

	memset(gKernelPatchInfo.Buffer, 0, sizeof(gKernelPatchInfo.Buffer));
	gKernelPatchInfo.Buffer[0] = L'A';
	gKernelPatchInfo.BufferSize = sizeof(gKernelPatchInfo.Buffer);
	gKernelPatchInfo.WinloadBuildNumber = 0x87654321;
	OutputCalls = 0;
	PrintKernelPatchInfo();
	CHECK(OutputCalls == 1 && gKernelPatchInfo.WinloadBuildNumber == 0x87654321);
}

static void TestPattern(void)
{
	CONST UINT8 Data[] = { 0x12, 0x34, 0x56, 0x78 };
	CONST UINT8 Pattern[] = { 0x56, 0x78 };
	VOID* Found = NULL;
	CHECK(FindPattern(Pattern, 0, sizeof(Pattern), Data, sizeof(Data), &Found) == EFI_SUCCESS);
	CHECK(Found == Data + 2);
	CHECK(FindPattern(Pattern, 0, sizeof(Pattern), Data + 2, sizeof(Pattern), &Found) == EFI_SUCCESS);
	CHECK(Found == Data + 2);
	CHECK(FindPattern(Pattern, 0, 0, Data, sizeof(Data), &Found) == EFI_INVALID_PARAMETER);
	CHECK(FindPattern(Pattern, 0, sizeof(Pattern), Data, 1, &Found) == EFI_NOT_FOUND);
	CHECK(FindUniquePattern(Pattern, 0, sizeof(Pattern), Data, sizeof(Data), &Found) == EFI_SUCCESS);
	CHECK(Found == Data + 2);
	CONST UINT8 Repeated[] = { 0x56, 0x78, 0x56, 0x78 };
	CHECK(FindUniquePattern(Pattern, 0, sizeof(Pattern), Repeated, sizeof(Repeated), &Found) == EFI_UNSUPPORTED);
	CHECK(Found == NULL);
}

static void TestConsoleAndTimer(void)
{
	Mode.Attribute = EFI_LIGHTGRAY | EFI_BACKGROUND_BLUE;
	CHECK(SetConsoleTextColour(EFI_GREEN, FALSE) == (EFI_LIGHTGRAY | EFI_BACKGROUND_BLUE));
	CHECK(Mode.Attribute == (EFI_GREEN | EFI_BACKGROUND_BLUE));
	TimerFails = TRUE;
	WaitCalls = StallCalls = CloseCalls = 0;
	CHECK(RtlSleep(2) == EFI_SUCCESS);
	CHECK(WaitCalls == 0 && StallCalls == 1 && CloseCalls == 1);
	TimerFails = FALSE;
}

static void TestKeyboard(void)
{
	WaitCalls = ReadCalls = 0;
	WaitFails = FALSE;
	CHECK(!WaitForKey());
	CHECK(WaitCalls == 1 && ReadCalls == 1);
	WaitFails = TRUE;
	CHECK(WaitForKey());
	CHECK(ReadCalls == 1);
}

static void TestProtectedWrites(void)
{
	CHAR8 Buffer[] = "12345678";
	WpEnabled = CetEnabled = ProtectWrites = TRUE;
	CHECK(CopyWpMem(Buffer + 1, Buffer, 4) == Buffer + 1);
	CHECK(memcmp(Buffer, "11234678", 8) == 0 && WpEnabled && CetEnabled);
	CHECK(SetWpMem(Buffer, 3, 'x') == Buffer);
	CHECK(memcmp(Buffer, "xxx34678", 8) == 0 && WpEnabled && CetEnabled);
}

int main(void)
{
	BootServices.CreateEvent = MockCreateEvent;
	BootServices.SetTimer = MockSetTimer;
	BootServices.WaitForEvent = MockWait;
	BootServices.CloseEvent = MockClose;
	BootServices.Stall = MockStall;
	Console.OutputString = MockOutput;
	Console.SetAttribute = MockAttribute;
	Console.ClearScreen = MockClear;
	Console.Mode = &Mode;
	SystemTable.ConOut = &Console;
	SystemTable.ConIn = &Input;
	Input.WaitForKey = MockEvent;
	Input.ReadKeyStroke = MockReadKey;
	TestMessages();
	TestPattern();
	TestConsoleAndTimer();
	TestKeyboard();
	TestProtectedWrites();
	return Failures ? 1 : 0;
}
