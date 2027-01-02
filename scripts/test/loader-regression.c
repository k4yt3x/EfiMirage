// Native protocol mocks exercise the actual Loader.c routines, not a second parser.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#undef NULL
#define _PCD_GET_MODE_32_PcdProgressCodeOsLoaderLoad 0
#define _PCD_GET_MODE_32_PcdProgressCodeOsLoaderStart 0
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "Loader.c"
#pragma GCC diagnostic pop

static unsigned Failures;
#define CHECK(Expression) do { if (!(Expression)) { \
	fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #Expression); ++Failures; \
} } while (0)

EFI_GUID gEfiLoadedImageProtocolGuid = EFI_LOADED_IMAGE_PROTOCOL_GUID;
EFI_GUID gEfiSimpleFileSystemProtocolGuid = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
EFI_GUID gEfiFileInfoGuid = EFI_FILE_INFO_ID;
EFI_GUID gEfiGlobalVariableGuid = EFI_GLOBAL_VARIABLE;
EFI_GUID gEfiLegacyBiosProtocolGuid = EFI_LEGACY_BIOS_PROTOCOL_GUID;
EFI_GUID gEfiMirageDriverProtocolGuid = EFI_EFIMIRAGE_DRIVER_PROTOCOL_GUID;
EFI_HANDLE gImageHandle = (EFI_HANDLE)1;
static EFI_BOOT_SERVICES BootServices;
static EFI_RUNTIME_SERVICES RuntimeServices;
static EFI_SYSTEM_TABLE SystemTable;
static EFI_SIMPLE_TEXT_INPUT_PROTOCOL InputProtocol;
EFI_BOOT_SERVICES* gBS = &BootServices;
EFI_RUNTIME_SERVICES* gRT = &RuntimeServices;
EFI_SYSTEM_TABLE* gST = &SystemTable;
static EFI_LOADED_IMAGE_PROTOCOL LoadedImage;
static EFI_SIMPLE_FILE_SYSTEM_PROTOCOL FileSystem, ForeignFileSystem;
static EFI_FILE_PROTOCOL Volume, File, ForeignVolume, ForeignFile;
static BOOLEAN LocateTest, OwnHasDriver, ForeignHasDriver;
static EFI_HANDLE ChosenDevice;
static UINT8 Input[8192];
static UINTN InputSize, RequestedSize, Reads, FileCloses, VolumeCloses, Allocations;
static BOOLEAN Missing, ReadError, Directory;
static UINTN Diagnostics;
static UINTN TimerWaits, TimerStalls, TimerReads, TimerResets, TimerCloses;
static UINTN TriggeredEvent;
static BOOLEAN FirstKeyNotReady;
static EFI_EVENT MockTimer = (EFI_EVENT)3;
static BOOLEAN BootAttemptTest, DriverAttemptTest, BootImageAlive;
static UINTN BootStarts, BootUnloads, BootAutoUnloads, BootCurrentWrites, BootCurrentDeletes, WatchdogSeconds;
static BOOLEAN MissingLoadedImage;
static CHAR16 Diagnostic[1024];

VOID* EFIAPI AllocatePool(UINTN Size)
{
	VOID* Result = malloc(Size);
	if (Result != NULL)
		++Allocations;
	return Result;
}

VOID* EFIAPI AllocateZeroPool(UINTN Size)
{
	VOID* Result = AllocatePool(Size);
	if (Result != NULL)
		memset(Result, 0, Size);
	return Result;
}

VOID EFIAPI FreePool(VOID* Buffer)
{
	CHECK(Buffer != NULL && Allocations > 0);
	--Allocations;
	free(Buffer);
}

VOID* EFIAPI CopyMem(VOID* Destination, CONST VOID* Source, UINTN Length)
{
	return memmove(Destination, Source, Length);
}
UINT64 EFIAPI MultU64x32(UINT64 Multiplicand, UINT32 Multiplier)
{
	return Multiplicand * Multiplier;
}

EFI_DEVICE_PATH_PROTOCOL* EFIAPI FileDevicePath(EFI_HANDLE Device, CONST CHAR16* FileName)
{
	CHECK(LocateTest && FileName != NULL);
	ChosenDevice = Device;
	return AllocateZeroPool(sizeof(EFI_DEVICE_PATH_PROTOCOL));
}

UINTN EFIAPI StrLen(CONST CHAR16* String)
{
	UINTN Length = 0;
	while (String[Length] != 0)
		++Length;
	return Length;
}

CHAR16 EFIAPI CharToUpper(CHAR16 Character)
{
	return Character >= L'a' && Character <= L'z' ? Character - (L'a' - L'A') : Character;
}

CHAR16* EFIAPI StrStr(CONST CHAR16* String, CONST CHAR16* Search)
{
	UINTN Length = StrLen(Search);
	for (; *String != 0; ++String)
		if (StrLen(String) >= Length && memcmp(String, Search, Length * sizeof(CHAR16)) == 0)
			return (CHAR16*)String;
	return Length == 0 ? (CHAR16*)String : NULL;
}

UINTN EFIAPI Print(CONST CHAR16* Format, ...)
{
	++Diagnostics;
	CHECK(StrLen(Format) < ARRAY_SIZE(Diagnostic));
	CopyMem(Diagnostic, Format, (StrLen(Format) + 1) * sizeof(CHAR16));
	return StrLen(Format);
}

static EFI_STATUS EFIAPI MockOpenProtocol(EFI_HANDLE Handle, EFI_GUID* Protocol,
	VOID** Interface, EFI_HANDLE Agent, EFI_HANDLE Controller, UINT32 Attributes)
{
	CHECK(Agent == gImageHandle && Controller == NULL && Attributes == EFI_OPEN_PROTOCOL_GET_PROTOCOL);
	if (LocateTest && Protocol == &gEfiSimpleFileSystemProtocolGuid)
	{
		CHECK(Handle == LoadedImage.DeviceHandle || Handle == (EFI_HANDLE)3);
		*Interface = Handle == LoadedImage.DeviceHandle ? (VOID*)&FileSystem : (VOID*)&ForeignFileSystem;
		return EFI_SUCCESS;
	}
	if (BootAttemptTest && Handle == (EFI_HANDLE)5)
	{
		CHECK(Protocol == &gEfiLoadedImageProtocolGuid);
		*Interface = MissingLoadedImage ? NULL : &LoadedImage;
		return MissingLoadedImage ? EFI_NOT_FOUND : EFI_SUCCESS;
	}
	CHECK(Handle == gImageHandle && Protocol == &gEfiLoadedImageProtocolGuid);
	*Interface = &LoadedImage;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI MockLocateProtocol(EFI_GUID* Protocol, VOID* Registration, VOID** Interface)
{
	CHECK(DriverAttemptTest && Protocol == &gEfiMirageDriverProtocolGuid && Registration == NULL);
	*Interface = NULL;
	return EFI_NOT_FOUND;
}

static EFI_STATUS EFIAPI MockHandleProtocol(EFI_HANDLE Handle, EFI_GUID* Protocol, VOID** Interface)
{
	CHECK(Handle == LoadedImage.DeviceHandle);
	CHECK(Protocol == &gEfiSimpleFileSystemProtocolGuid);
	*Interface = &FileSystem;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI MockLocateHandles(EFI_LOCATE_SEARCH_TYPE SearchType, EFI_GUID* Protocol,
	VOID* Key, UINTN* Count, EFI_HANDLE** Handles)
{
	(void)Key;
	CHECK(SearchType == ByProtocol && Protocol == &gEfiSimpleFileSystemProtocolGuid);
	if (!LocateTest)
	{
		*Count = 0;
		*Handles = NULL;
		return EFI_NOT_FOUND;
	}
	*Count = 2;
	*Handles = AllocatePool(*Count * sizeof(EFI_HANDLE));
	if (*Handles == NULL)
		return EFI_OUT_OF_RESOURCES;
	(*Handles)[0] = (EFI_HANDLE)3;
	(*Handles)[1] = LoadedImage.DeviceHandle;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI MockOpenVolume(EFI_SIMPLE_FILE_SYSTEM_PROTOCOL* This, EFI_FILE_PROTOCOL** Root)
{
	CHECK(This == &FileSystem || This == &ForeignFileSystem);
	*Root = This == &FileSystem ? &Volume : &ForeignVolume;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI MockOpen(EFI_FILE_PROTOCOL* This, EFI_FILE_PROTOCOL** NewHandle,
	CHAR16* Name, UINT64 Mode, UINT64 Attributes)
{
	(void)Attributes;
	CHECK(This == &Volume || (LocateTest && This == &ForeignVolume));
	CHECK(Mode == EFI_FILE_MODE_READ);
	if (LocateTest)
	{
		CHECK(memcmp(Name, mDriverPaths[0], sizeof(L"\\EFI\\EfiMirage\\EfiMirageDxe.efi")) == 0);
		if (!(This == &Volume ? OwnHasDriver : ForeignHasDriver))
			return EFI_NOT_FOUND;
		*NewHandle = This == &Volume ? &File : &ForeignFile;
		return EFI_SUCCESS;
	}
	CHECK(memcmp(Name, EFIMIRAGE_CONFIG_FILENAME, sizeof(EFIMIRAGE_CONFIG_FILENAME)) == 0);
	if (Missing)
		return EFI_NOT_FOUND;
	*NewHandle = &File;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI MockFileInfo(EFI_FILE_PROTOCOL* This, EFI_GUID* InformationType,
	UINTN* BufferSize, VOID* Buffer)
{
	CHECK(This == &File && InformationType == &gEfiFileInfoGuid);
	if (*BufferSize < sizeof(EFI_FILE_INFO))
	{
		*BufferSize = sizeof(EFI_FILE_INFO);
		return EFI_BUFFER_TOO_SMALL;
	}
	EFI_FILE_INFO* Info = Buffer;
	memset(Info, 0, sizeof(*Info));
	Info->Attribute = Directory ? EFI_FILE_DIRECTORY : 0;
	*BufferSize = sizeof(*Info);
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI MockClose(EFI_FILE_PROTOCOL* This)
{
	if (This == &File || This == &ForeignFile)
		++FileCloses;
	else
	{
		CHECK(This == &Volume || This == &ForeignVolume);
		++VolumeCloses;
	}
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI MockRead(EFI_FILE_PROTOCOL* This, UINTN* Size, VOID* Buffer)
{
	CHECK(This == &File);
	++Reads;
	RequestedSize = *Size;
	if (*Size > InputSize)
		*Size = InputSize;
	CopyMem(Buffer, Input, *Size);
	return ReadError ? EFI_DEVICE_ERROR : EFI_SUCCESS;
}

static EFI_STATUS EFIAPI MockTimerCreate(UINT32 Type, EFI_TPL Tpl, EFI_EVENT_NOTIFY Callback,
	VOID* Context, EFI_EVENT* Event)
{
	CHECK(Type == EVT_TIMER && Tpl == 0 && Callback == NULL && Context == NULL);
	*Event = MockTimer;
	return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI MockTimerSet(EFI_EVENT Event, EFI_TIMER_DELAY Delay, UINT64 Trigger)
{
	CHECK(Event == MockTimer && Delay == TimerRelative && Trigger != 0);
	return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI MockTimerWait(UINTN Count, EFI_EVENT* Events, UINTN* Index)
{
	CHECK(Count == 2 && Events[0] == InputProtocol.WaitForKey && Events[1] == MockTimer);
	++TimerWaits;
	*Index = TriggeredEvent;
	return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI MockTimerClose(EFI_EVENT Event)
{
	CHECK(Event == MockTimer);
	++TimerCloses;
	return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI MockTimerStall(UINTN Microseconds)
{
	CHECK(Microseconds != 0);
	++TimerStalls;
	return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI MockInputReset(EFI_SIMPLE_TEXT_INPUT_PROTOCOL* This, BOOLEAN Extended)
{
	CHECK(This == &InputProtocol && !Extended);
	++TimerResets;
	return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI MockInputRead(EFI_SIMPLE_TEXT_INPUT_PROTOCOL* This, EFI_INPUT_KEY* Key)
{
	CHECK(This == &InputProtocol);
	++TimerReads;
	if (FirstKeyNotReady && TimerReads == 1)
		return EFI_NOT_READY;
	Key->ScanCode = SCAN_HOME;
	return EFI_SUCCESS;
}

VOID* EFIAPI EfiBootManagerGetLoadOptionBuffer(EFI_DEVICE_PATH_PROTOCOL* FilePath,
	EFI_DEVICE_PATH_PROTOCOL** FullPath, UINTN* FileSize)
{
	CHECK(BootAttemptTest && FilePath != NULL);
	*FullPath = NULL;
	*FileSize = 0;
	return NULL;
}
UINT8 EFIAPI DevicePathType(CONST VOID* Node)
{
	return ((CONST EFI_DEVICE_PATH_PROTOCOL*)Node)->Type;
}
UINT8 EFIAPI DevicePathSubType(CONST VOID* Node)
{
	return ((CONST EFI_DEVICE_PATH_PROTOCOL*)Node)->SubType;
}
CHAR16* EFIAPI ConvertDevicePathToText(CONST EFI_DEVICE_PATH_PROTOCOL* Path,
	BOOLEAN DisplayOnly, BOOLEAN AllowShortcuts)
{
	CHECK(BootAttemptTest && Path != NULL && !DisplayOnly && !AllowShortcuts);
	CHAR16* Text = AllocatePool(sizeof(L"bootmgfw.efi"));
	CHECK(Text != NULL);
	if (Text != NULL)
		CopyMem(Text, L"bootmgfw.efi", sizeof(L"bootmgfw.efi"));
	return Text;
}
VOID EFIAPI EfiSignalEventReadyToBoot(VOID) { CHECK(BootAttemptTest); }
BOOLEAN EFIAPI ReportProgressCodeEnabled(VOID) { return FALSE; }
BOOLEAN EFIAPI ReportErrorCodeEnabled(VOID) { return FALSE; }
BOOLEAN EFIAPI ReportDebugCodeEnabled(VOID) { return FALSE; }
EFI_STATUS EFIAPI ReportStatusCode(EFI_STATUS_CODE_TYPE Type, EFI_STATUS_CODE_VALUE Value)
{
	(void)Type; (void)Value;
	CHECK(FALSE);
	return EFI_SUCCESS;
}
VOID BmRepairAllControllers(UINTN Count) { CHECK(BootAttemptTest && Count == 0); }
VOID BmSetMemoryTypeInformationVariable(BOOLEAN Boot) { CHECK(BootAttemptTest && Boot); }
BOOLEAN BmIsAutoCreateBootOption(EFI_BOOT_MANAGER_LOAD_OPTION* Option)
{
	CHECK(BootAttemptTest && Option != NULL);
	return FALSE;
}
EFI_STATUS EFIAPI EfiBootManagerConnectDevicePath(EFI_DEVICE_PATH_PROTOCOL* Path, EFI_HANDLE* Handle)
{
	CHECK(BootAttemptTest && Path != NULL && Handle == NULL);
	return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI MockBootCurrent(CHAR16* Name, EFI_GUID* Guid, UINT32 Attributes,
	UINTN Size, VOID* Data)
{
	CHECK(BootAttemptTest && Guid == &gEfiGlobalVariableGuid);
	CHECK(memcmp(Name, EFI_BOOT_CURRENT_VARIABLE_NAME, sizeof(EFI_BOOT_CURRENT_VARIABLE_NAME)) == 0);
	if (Data != NULL)
	{
		CHECK(Attributes == (EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS));
		CHECK(Size == sizeof(UINT16) && *(UINT16*)Data == 42);
		++BootCurrentWrites;
	}
	else
	{
		CHECK(Attributes == 0 && Size == 0);
		++BootCurrentDeletes;
	}
	return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI MockBootImageLoad(BOOLEAN Policy, EFI_HANDLE Parent,
	EFI_DEVICE_PATH_PROTOCOL* Path, VOID* Buffer, UINTN Length, EFI_HANDLE* Handle)
{
	CHECK((BootAttemptTest || DriverAttemptTest) && Policy == BootAttemptTest &&
		Parent == gImageHandle && Path != NULL && !BootImageAlive);
	CHECK(Buffer == NULL && Length == 0);
	*Handle = (EFI_HANDLE)5;
	BootImageAlive = TRUE;
	return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI MockBootImageStart(EFI_HANDLE Handle, UINTN* Size, CHAR16** Data)
{
	CHECK((BootAttemptTest || DriverAttemptTest) && Handle == (EFI_HANDLE)5 && BootImageAlive);
	CHECK(DriverAttemptTest || (Size != NULL && Data != NULL));
	++BootStarts;
	// EDK2 unloads an image that returns an error before StartImage returns to the caller.
	BootImageAlive = FALSE;
	++BootAutoUnloads;
	return EFI_ABORTED;
}
static EFI_STATUS EFIAPI MockBootImageUnload(EFI_HANDLE Handle)
{
	CHECK((BootAttemptTest || DriverAttemptTest) && Handle == (EFI_HANDLE)5);
	CHECK(BootImageAlive);
	if (!BootImageAlive)
		return EFI_INVALID_PARAMETER;
	BootImageAlive = FALSE;
	++BootUnloads;
	return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI MockWatchdog(UINTN Timeout, UINT64 Code, UINTN DataSize, CHAR16* Data)
{
	CHECK(BootAttemptTest && Code == 0 && DataSize == 0 && Data == NULL);
	WatchdogSeconds = Timeout;
	return EFI_SUCCESS;
}

static void Initialize(void)
{
	BootServices.OpenProtocol = MockOpenProtocol;
	BootServices.LocateProtocol = MockLocateProtocol;
	BootServices.HandleProtocol = MockHandleProtocol;
	BootServices.LocateHandleBuffer = MockLocateHandles;
	BootServices.CreateEvent = MockTimerCreate;
	BootServices.SetTimer = MockTimerSet;
	BootServices.WaitForEvent = MockTimerWait;
	BootServices.CloseEvent = MockTimerClose;
	BootServices.Stall = MockTimerStall;
	BootServices.LoadImage = MockBootImageLoad;
	BootServices.StartImage = MockBootImageStart;
	BootServices.UnloadImage = MockBootImageUnload;
	BootServices.SetWatchdogTimer = MockWatchdog;
	SystemTable.ConIn = &InputProtocol;
	RuntimeServices.SetVariable = MockBootCurrent;
	InputProtocol.Reset = MockInputReset;
	InputProtocol.ReadKeyStroke = MockInputRead;
	InputProtocol.WaitForKey = (EFI_EVENT)2;
	FileSystem.OpenVolume = MockOpenVolume;
	ForeignFileSystem.OpenVolume = MockOpenVolume;
	ForeignVolume.Open = MockOpen;
	ForeignVolume.Close = MockClose;
	ForeignFile.Close = MockClose;
	LoadedImage.DeviceHandle = (EFI_HANDLE)2;
	Volume.Open = MockOpen;
	Volume.Close = MockClose;
	File.Close = MockClose;
	File.GetInfo = MockFileInfo;
	File.Read = MockRead;
}

static EFIMIRAGE_CONFIGURATION_DATA InitialConfig(void)
{
	EFIMIRAGE_CONFIGURATION_DATA Config;
	memset(&Config, 0xA5, sizeof(Config));
	Config.Version = EFIMIRAGE_CONFIGURATION_DATA_VERSION;
	Config.DseBypassMethod = DSE_DISABLE_SETVARIABLE_HOOK;
	Config.WaitForKeyPress = FALSE;
	Config.FakeSecureBoot = TRUE;
	return Config;
}

static void CheckConfig(const char* Case)
{
	static const char Text[] = "DseBypass = none\nWaitForKeyPress = yes\nFakeSecureBoot = 0\n";
	EFIMIRAGE_CONFIGURATION_DATA Config = InitialConfig();
	EFIMIRAGE_CONFIGURATION_DATA Expected = Config;
	BOOLEAN Accepted = TRUE;
	if (strcmp(Case, "ascii") == 0 || strcmp(Case, "utf8-bom") == 0 ||
		strcmp(Case, "exact-limit") == 0 || strcmp(Case, "oversize-prefix") == 0 ||
		strcmp(Case, "read-error") == 0 || strcmp(Case, "missing") == 0 ||
		strcmp(Case, "directory") == 0)
	{
		if (strcmp(Case, "utf8-bom") == 0)
		{
			Input[InputSize++] = 0xEF;
			Input[InputSize++] = 0xBB;
			Input[InputSize++] = 0xBF;
		}
		CopyMem(Input + InputSize, Text, sizeof(Text) - 1);
		InputSize += sizeof(Text) - 1;
		if (strcmp(Case, "exact-limit") == 0 || strcmp(Case, "oversize-prefix") == 0)
		{
			Input[InputSize++] = '#';
			memset(Input + InputSize, 'x', 4096 - InputSize);
			InputSize = 4096;
			if (strcmp(Case, "oversize-prefix") == 0)
				Input[InputSize++] = '\n';
		}
	}
	else if (strcmp(Case, "oversize-crossing-value") == 0)
	{
		static const char Ending[] = "\nFakeSecureBoot = 0";
		memset(Input, ' ', 4096);
		CopyMem(Input + 4096 - (sizeof(Ending) - 1), Ending, sizeof(Ending) - 1);
		Input[4096] = 'x';
		InputSize = 4097;
	}
	else if (strcmp(Case, "utf16") == 0 || strcmp(Case, "utf16-bom") == 0 ||
		strcmp(Case, "utf16-exact-limit") == 0 || strcmp(Case, "utf16-odd") == 0 ||
		strcmp(Case, "utf16-be") == 0 || strcmp(Case, "utf16-nonascii-comment") == 0)
	{
		if (strcmp(Case, "utf16-be") == 0)
		{
			Input[InputSize++] = 0xFE;
			Input[InputSize++] = 0xFF;
		}
		else if (strcmp(Case, "utf16") != 0 && strcmp(Case, "utf16-nonascii-comment") != 0)
		{
			Input[InputSize++] = 0xFF;
			Input[InputSize++] = 0xFE;
		}
		if (strcmp(Case, "utf16-nonascii-comment") == 0)
		{
			Input[InputSize++] = 0x2D;
			Input[InputSize++] = 0x4E;
			Input[InputSize++] = '#';
			Input[InputSize++] = 0;
			Input[InputSize++] = '\n';
			Input[InputSize++] = 0;
		}
		for (UINTN i = 0; i < sizeof(Text) - 1; ++i)
		{
			Input[InputSize++] = strcmp(Case, "utf16-be") == 0 ? 0 : Text[i];
			Input[InputSize++] = strcmp(Case, "utf16-be") == 0 ? Text[i] : 0;
		}
		if (strcmp(Case, "utf16-odd") == 0)
			Input[InputSize++] = 'x';
		if (strcmp(Case, "utf16-exact-limit") == 0)
		{
			Input[InputSize++] = '#';
			Input[InputSize++] = 0;
			while (InputSize < 4096)
			{
				Input[InputSize++] = 'x';
				Input[InputSize++] = 0;
			}
		}
	}
	else if (strcmp(Case, "vbs-boolean") == 0)
	{
		static const char Setting[] = "FakeVbs = true\nFakeDma = false\n";
		CopyMem(Input, Setting, sizeof(Setting) - 1);
		InputSize = sizeof(Setting) - 1;
	}
	else
	{
		CHECK(FALSE);
		return;
	}
	Missing = strcmp(Case, "missing") == 0;
	ReadError = strcmp(Case, "read-error") == 0;
	Directory = strcmp(Case, "directory") == 0;
	Accepted = !Missing && !ReadError && !Directory && InputSize <= 4096 &&
		strcmp(Case, "utf16-odd") != 0 && strcmp(Case, "utf16-be") != 0;
	if (Accepted && strcmp(Case, "vbs-boolean") == 0)
	{
		Expected.FakeVbs = 1;
		Expected.FakeDma = 0;
	}
	else if (Accepted)
	{
		Expected.DseBypassMethod = DSE_DISABLE_NONE;
		Expected.WaitForKeyPress = TRUE;
		Expected.FakeSecureBoot = FALSE;
	}
	CHECK(LoadConfigurationFile(&Config) == Accepted);
	CHECK(memcmp(&Config, &Expected, sizeof(Config)) == 0);
	CHECK(Reads == (Missing || Directory ? 0 : 1));
	if (!Missing)
		CHECK(RequestedSize <= 4097);
	CHECK(FileCloses == (Missing ? 0 : 1));
	CHECK(VolumeCloses == 1);
	CHECK(Allocations == 0);
	if (InputSize > 4096 || ReadError || Directory ||
		strcmp(Case, "utf16-odd") == 0 || strcmp(Case, "utf16-be") == 0)
	{
		CHECK(Diagnostics > 0);
		CHECK(StrStr(Diagnostic, L"Applying") == NULL);
	}
}

int main(int argc, char** argv)
{
	if (argc != 2)
		return 2;
	Initialize();
	if (strcmp(argv[1], "locate-own") == 0 || strcmp(argv[1], "locate-other") == 0)
	{
		LocateTest = TRUE;
		OwnHasDriver = strcmp(argv[1], "locate-own") == 0;
		ForeignHasDriver = TRUE;
		EFI_DEVICE_PATH* Path = NULL;
		CONST EFI_STATUS OwnStatus = LocateFile(mDriverPaths[0], LoadedImage.DeviceHandle, &Path);
		CHECK(OwnStatus == (OwnHasDriver ? EFI_SUCCESS : EFI_NOT_FOUND));
		CHECK((Path != NULL) == OwnHasDriver);
		if (Path != NULL)
		{
			CHECK(ChosenDevice == LoadedImage.DeviceHandle);
			FreePool(Path);
		}
		else
		{
			CHECK(LocateFile(mDriverPaths[0], NULL, &Path) == EFI_SUCCESS);
			CHECK(ChosenDevice == (EFI_HANDLE)3);
			FreePool(Path);
		}
		CHECK(Allocations == 0);
	}
	else if (strcmp(argv[1], "boot-start-error") == 0 || strcmp(argv[1], "boot-info-error") == 0)
	{
		BootAttemptTest = TRUE;
		MissingLoadedImage = strcmp(argv[1], "boot-info-error") == 0;
		EFI_DEVICE_PATH_PROTOCOL Path = { 0 };
		Path.Type = MEDIA_DEVICE_PATH;
		Path.SubType = MEDIA_FILEPATH_DP;
		EFI_BOOT_MANAGER_LOAD_OPTION Option = { 0 };
		Option.OptionNumber = 42;
		Option.Attributes = LOAD_OPTION_ACTIVE | LOAD_OPTION_CATEGORY_BOOT;
		Option.Description = L"Windows Boot Manager";
		Option.FilePath = &Path;
		CHECK(!TryBootOptionsInOrder(&Option, 1, 1, TRUE));
		CHECK(Option.Status == (MissingLoadedImage ? EFI_NOT_FOUND : EFI_ABORTED));
		CHECK(BootStarts == (MissingLoadedImage ? 0 : 1));
		CHECK(BootUnloads == (MissingLoadedImage ? 1 : 0) &&
			BootAutoUnloads == (MissingLoadedImage ? 0 : 1) && !BootImageAlive);
		CHECK(WatchdogSeconds == 0 && BootCurrentWrites == 1 && BootCurrentDeletes == 1);
		CHECK(Allocations == 0);
	}
	else if (strcmp(argv[1], "driver-start-error") == 0)
	{
		DriverAttemptTest = LocateTest = OwnHasDriver = TRUE;
		CHECK(StartEfiMirage(FALSE) == EFI_ABORTED);
		CHECK(BootStarts == 1 && BootAutoUnloads == 1 && BootUnloads == 0 && !BootImageAlive);
		CHECK(FileCloses == 1 && VolumeCloses == 1 && Allocations == 0);
	}
	else if (strcmp(argv[1], "timer") == 0)
	{
		TriggeredEvent = 0;
		CHECK(WaitForKeyWithTimeout(1500) == SCAN_HOME);
		CHECK(TimerWaits == 1 && TimerReads == 1 && TimerStalls == 0 && TimerCloses == 1);
		TriggeredEvent = 1;
		CHECK(WaitForKeyWithTimeout(5000) == 0);
		CHECK(TimerWaits == 2 && TimerReads == 1 && TimerStalls == 0 && TimerCloses == 2);
		CHECK(TimerResets == 4);
	}
	else if (strcmp(argv[1], "timer-not-ready") == 0)
	{
		TriggeredEvent = 0;
		FirstKeyNotReady = TRUE;
		CHECK(WaitForKeyWithTimeout(1500) == SCAN_HOME);
		CHECK(TimerWaits == 2 && TimerReads == 2 && TimerStalls == 0 && TimerCloses == 1);
		CHECK(TimerResets == 2);
	}
	else
		CheckConfig(argv[1]);
	return Failures == 0 ? 0 : 1;
}
