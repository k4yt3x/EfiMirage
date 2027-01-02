#include <Uefi.h>
#include <Pi/PiDxeCis.h>

#include <Protocol/EfiMirage.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/LegacyBios.h>
#include <Guid/FileInfo.h>
#include <Library/PcdLib.h>
#include <Library/UefiLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/ReportStatusCodeLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DevicePathLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiBootManagerLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>


//
// Paths to the driver to try
//
#define EFIMIRAGE_DRIVER_FILENAME		L"EfiMirageDxe.efi"
#define EFIMIRAGE_CONFIG_FILENAME		L"\\EFI\\EfiMirage\\EfiMirage.cfg"
#define EFIMIRAGE_CONFIG_MAX_BYTES		4096
STATIC CHAR16* mDriverPaths[] = {
	L"\\EFI\\EfiMirage\\" EFIMIRAGE_DRIVER_FILENAME,
	L"\\EFI\\Boot\\" EFIMIRAGE_DRIVER_FILENAME,
	L"\\EFI\\" EFIMIRAGE_DRIVER_FILENAME,
	L"\\" EFIMIRAGE_DRIVER_FILENAME
};

STATIC EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL *mTextInputEx = NULL;

VOID
BmRepairAllControllers(
	IN UINTN ReconnectRepairCount
	);

VOID
BmSetMemoryTypeInformationVariable(
	IN BOOLEAN Boot
	);

BOOLEAN
BmIsAutoCreateBootOption(
	IN EFI_BOOT_MANAGER_LOAD_OPTION *BootOption
	);

STATIC
VOID
ResetTextInput(
	VOID
	)
{
	if (mTextInputEx != NULL)
		mTextInputEx->Reset(mTextInputEx, FALSE);
	else
		gST->ConIn->Reset(gST->ConIn, FALSE);
}

STATIC
EFI_STATUS
ReadInputKey(
	OUT EFI_KEY_DATA* KeyData
	)
{
	return mTextInputEx != NULL
		? mTextInputEx->ReadKeyStrokeEx(mTextInputEx, KeyData)
		: gST->ConIn->ReadKeyStroke(gST->ConIn, &KeyData->Key);
}

STATIC
UINT16
EFIAPI
WaitForKey(
	VOID
	)
{
	EFI_EVENT Event = mTextInputEx != NULL ? mTextInputEx->WaitForKeyEx : gST->ConIn->WaitForKey;
	for (;;)
	{
		UINTN Index = 0;
		EFI_STATUS Status = gBS->WaitForEvent(1, &Event, &Index);
		if (EFI_ERROR(Status))
		{
			Print(L"Input unavailable (%r); continuing.\r\n", Status);
			return CHAR_NULL;
		}
		EFI_KEY_DATA KeyData = { 0 };
		Status = ReadInputKey(&KeyData);
		if (!EFI_ERROR(Status))
			return KeyData.Key.ScanCode;
		if (Status != EFI_NOT_READY)
		{
			Print(L"Cannot read a key (%r); continuing.\r\n", Status);
			return CHAR_NULL;
		}
	}
}

STATIC
UINT16
EFIAPI
WaitForKeyWithTimeout(
	IN UINTN Milliseconds
	)
{
	ResetTextInput();
	EFI_EVENT Timer = NULL;
	EFI_STATUS Status = gBS->CreateEvent(EVT_TIMER, 0, NULL, NULL, &Timer);
	if (EFI_ERROR(Status))
	{
		Print(L"Input timer unavailable (%r); continuing after the timeout.\r\n", Status);
		gBS->Stall(Milliseconds * 1000);
		return CHAR_NULL;
	}
	Status = gBS->SetTimer(Timer, TimerRelative, EFI_TIMER_PERIOD_MILLISECONDS(Milliseconds));
	if (EFI_ERROR(Status))
	{
		Print(L"Input timer unavailable (%r); continuing after the timeout.\r\n", Status);
		gBS->CloseEvent(Timer);
		gBS->Stall(Milliseconds * 1000);
		return CHAR_NULL;
	}

	EFI_EVENT Events[] = { mTextInputEx != NULL ? mTextInputEx->WaitForKeyEx : gST->ConIn->WaitForKey, Timer };
	UINT16 ScanCode = CHAR_NULL;
	for (;;)
	{
		UINTN Index = 1;
		Status = gBS->WaitForEvent(ARRAY_SIZE(Events), Events, &Index);
		if (EFI_ERROR(Status) || Index == 1)
			break;

		EFI_KEY_DATA KeyData = { 0 };
		Status = ReadInputKey(&KeyData);
		if (Status == EFI_NOT_READY)
			continue;
		if (!EFI_ERROR(Status))
			ScanCode = KeyData.Key.ScanCode;
		break;
	}
	if (EFI_ERROR(Status))
		Print(L"Input unavailable (%r); continuing.\r\n", Status);
	gBS->CloseEvent(Timer);
	ResetTextInput();
	return ScanCode;
}

STATIC
UINT16
EFIAPI
PromptInput(
	IN CONST UINT16* AcceptedChars,
	IN UINTN NumAcceptedChars,
	IN UINT16 DefaultSelection
	)
{
	UINT16 SelectedChar;

	while (TRUE)
	{
		SelectedChar = CHAR_NULL;

		EFI_KEY_DATA KeyData = { 0 };
		EFI_EVENT Event = mTextInputEx != NULL ? mTextInputEx->WaitForKeyEx : gST->ConIn->WaitForKey;
		UINTN Index = 0;
		EFI_STATUS Status = gBS->WaitForEvent(1, &Event, &Index);
		if (!EFI_ERROR(Status))
			Status = ReadInputKey(&KeyData);
		if (Status == EFI_NOT_READY)
			continue;
		if (EFI_ERROR(Status))
		{
			Print(L"Input unavailable (%r); using the current selection.\r\n", Status);
			SelectedChar = DefaultSelection;
			break;
		}

		if (KeyData.Key.UnicodeChar == CHAR_LINEFEED || KeyData.Key.UnicodeChar == CHAR_CARRIAGE_RETURN)
		{
			SelectedChar = DefaultSelection;
			break;
		}

		for (UINTN i = 0; i < NumAcceptedChars; ++i)
		{
			if (KeyData.Key.UnicodeChar == AcceptedChars[i])
			{
				SelectedChar = KeyData.Key.UnicodeChar;
				break;
			}
		}

		if (SelectedChar != CHAR_NULL)
			break;
	}

	Print(L"%c\r\n\r\n", SelectedChar);
	return SelectedChar;
}

STATIC
CONST CHAR16*
EFIAPI
StriStr(
	IN CONST CHAR16 *String1,
	IN CONST CHAR16 *String2
	)
{
	if (*String2 == L'\0')
		return String1;

	while (*String1 != L'\0')
	{
		CONST CHAR16* FirstMatch = String1;
		CONST CHAR16* String2Ptr = String2;
		CHAR16 String1Char = CharToUpper(*String1);
		CHAR16 String2Char = CharToUpper(*String2Ptr);

		while (String1Char == String2Char && String1Char != L'\0')
		{
			String1++;
			String2Ptr++;

			String1Char = CharToUpper(*String1);
			String2Char = CharToUpper(*String2Ptr);
		}

		if (String2Char == L'\0')
			return FirstMatch;

		if (String1Char == L'\0')
			return NULL;

		String1 = FirstMatch + 1;
	}
	return NULL;
}

// Look on one volume, or all filesystem volumes if PreferredDevice is NULL.
STATIC
EFI_STATUS
LocateFile(
	IN CONST CHAR16* ImagePath,
	IN EFI_HANDLE PreferredDevice OPTIONAL,
	OUT EFI_DEVICE_PATH** DevicePath
	)
{
	*DevicePath = NULL;
	UINTN Count = 1;
	EFI_HANDLE* Handles = &PreferredDevice;
	if (PreferredDevice == NULL)
	{
		EFI_STATUS Status = gBS->LocateHandleBuffer(ByProtocol,
			&gEfiSimpleFileSystemProtocolGuid, NULL, &Count, &Handles);
		if (EFI_ERROR(Status))
			return Status;
	}

	EFI_STATUS Result = EFI_NOT_FOUND;
	for (UINTN i = 0; i < Count; ++i)
	{
		EFI_SIMPLE_FILE_SYSTEM_PROTOCOL* FileSystem = NULL;
		EFI_STATUS Status = gBS->OpenProtocol(Handles[i], &gEfiSimpleFileSystemProtocolGuid,
			(VOID**)&FileSystem, gImageHandle, NULL, EFI_OPEN_PROTOCOL_GET_PROTOCOL);
		if (EFI_ERROR(Status) || FileSystem == NULL)
			continue;

		EFI_FILE_HANDLE Volume = NULL;
		Status = FileSystem->OpenVolume(FileSystem, &Volume);
		if (EFI_ERROR(Status) || Volume == NULL)
			continue;

		EFI_FILE_HANDLE File = NULL;
		Status = Volume->Open(Volume, &File, (CHAR16*)ImagePath,
			EFI_FILE_MODE_READ, EFI_FILE_READ_ONLY);
		if (!EFI_ERROR(Status) && File != NULL)
		{
			File->Close(File);
			*DevicePath = FileDevicePath(Handles[i], (CHAR16*)ImagePath);
			if (*DevicePath == NULL)
				Result = EFI_OUT_OF_RESOURCES;
			else
			{
				Volume->Close(Volume);
				Result = EFI_SUCCESS;
				break;
			}
		}
		Volume->Close(Volume);
	}
	if (PreferredDevice == NULL && Handles != NULL)
		FreePool(Handles);
	return Result;
}

//
// Opens a volume-root-relative path on this application's volume. Caller closes both handles.
//
STATIC
EFI_STATUS
EFIAPI
OpenFileOnOwnVolume(
	IN CONST CHAR16* Path,
	OUT EFI_FILE_HANDLE* FileHandle,
	OUT EFI_FILE_HANDLE* VolumeHandleOut
	)
{
	*FileHandle = NULL;
	*VolumeHandleOut = NULL;

	EFI_LOADED_IMAGE_PROTOCOL* LoadedImage = NULL;
	if (EFI_ERROR(gBS->OpenProtocol(gImageHandle,
									&gEfiLoadedImageProtocolGuid,
									(VOID**)&LoadedImage,
									gImageHandle,
									NULL,
									EFI_OPEN_PROTOCOL_GET_PROTOCOL)) || LoadedImage == NULL)
		return EFI_NOT_FOUND;

	EFI_SIMPLE_FILE_SYSTEM_PROTOCOL* FileSystem = NULL;
	if (EFI_ERROR(gBS->HandleProtocol(LoadedImage->DeviceHandle,
									&gEfiSimpleFileSystemProtocolGuid,
									(VOID**)&FileSystem)) || FileSystem == NULL)
		return EFI_NOT_FOUND;

	EFI_FILE_HANDLE VolumeHandle = NULL;
	if (EFI_ERROR(FileSystem->OpenVolume(FileSystem, &VolumeHandle)) || VolumeHandle == NULL)
		return EFI_NOT_FOUND;

	CONST EFI_STATUS Status = VolumeHandle->Open(VolumeHandle,
												FileHandle,
												(CHAR16*)Path,
												EFI_FILE_MODE_READ,
												EFI_FILE_READ_ONLY);
	if (EFI_ERROR(Status) || *FileHandle == NULL)
	{
		VolumeHandle->Close(VolumeHandle);
		return EFI_ERROR(Status) ? Status : EFI_DEVICE_ERROR;
	}

	*VolumeHandleOut = VolumeHandle;
	return EFI_SUCCESS;
}

//
// Opens a file on any volume, falling back to scanning them in handle order.
//
STATIC
EFI_STATUS
EFIAPI
OpenFileAnywhere(
	IN CONST CHAR16* Path,
	OUT EFI_FILE_HANDLE* FileHandle,
	OUT EFI_FILE_HANDLE* VolumeHandleOut
	)
{
	CONST EFI_STATUS OwnStatus = OpenFileOnOwnVolume(Path, FileHandle, VolumeHandleOut);
	if (!EFI_ERROR(OwnStatus))
		return EFI_SUCCESS;
	if (OwnStatus != EFI_NOT_FOUND)
		return OwnStatus;

	*FileHandle = NULL;
	*VolumeHandleOut = NULL;

	UINTN NumHandles = 0;
	EFI_HANDLE* Handles = NULL;
	EFI_STATUS Status = gBS->LocateHandleBuffer(ByProtocol,
												&gEfiSimpleFileSystemProtocolGuid,
												NULL,
												&NumHandles,
												&Handles);
	if (EFI_ERROR(Status))
		return Status;

	for (UINTN i = 0; i < NumHandles; ++i)
	{
		EFI_FILE_IO_INTERFACE* IoDevice = NULL;
		if (EFI_ERROR(gBS->OpenProtocol(Handles[i],
										&gEfiSimpleFileSystemProtocolGuid,
										(VOID**)&IoDevice,
										gImageHandle,
										NULL,
										EFI_OPEN_PROTOCOL_GET_PROTOCOL)) || IoDevice == NULL)
			continue;

		EFI_FILE_HANDLE VolumeHandle = NULL;
		if (EFI_ERROR(IoDevice->OpenVolume(IoDevice, &VolumeHandle)) || VolumeHandle == NULL)
			continue;

		Status = VolumeHandle->Open(VolumeHandle,
									FileHandle,
									(CHAR16*)Path,
									EFI_FILE_MODE_READ,
									EFI_FILE_READ_ONLY);
		if (EFI_ERROR(Status) || *FileHandle == NULL)
		{
			VolumeHandle->Close(VolumeHandle);
			continue;
		}

		*VolumeHandleOut = VolumeHandle;
		break;
	}

	if (Handles != NULL)
		FreePool(Handles);

	// Nothing opened: the caller must not be told the file was found.
	if (*FileHandle == NULL)
		return EFI_NOT_FOUND;

	return EFI_SUCCESS;
}

//
// Exact, case-insensitive comparison. StrCmp is case-sensitive and this tree has no StriCmp.
//
STATIC
BOOLEAN
EFIAPI
EqualsIgnoreCase(
	IN CONST CHAR16* Left,
	IN CONST CHAR16* Right
	)
{
	while (*Left != L'\0' && *Right != L'\0')
	{
		if (CharToUpper(*Left) != CharToUpper(*Right))
			return FALSE;
		++Left;
		++Right;
	}
	return *Left == *Right;
}

//
// Parses 0/1/true/false/yes/no. Returns FALSE for anything else so the caller can report it
// instead of silently turning the setting off.
//
STATIC
BOOLEAN
EFIAPI
ParseConfigBoolean(
	IN CONST CHAR16* Value,
	OUT BOOLEAN* Result
	)
{
	if (EqualsIgnoreCase(Value, L"1") || EqualsIgnoreCase(Value, L"true") || EqualsIgnoreCase(Value, L"yes"))
	{
		*Result = TRUE;
		return TRUE;
	}
	if (EqualsIgnoreCase(Value, L"0") || EqualsIgnoreCase(Value, L"false") || EqualsIgnoreCase(Value, L"no"))
	{
		*Result = FALSE;
		return TRUE;
	}
	return FALSE;
}

//
// Trims leading and trailing spaces, tabs and carriage returns in place.
//
STATIC
VOID
EFIAPI
TrimConfigToken(
	IN OUT CHAR16** Token
	)
{
	CHAR16* Start = *Token;
	while (*Start == L' ' || *Start == L'\t' || *Start == L'\r')
		++Start;

	CHAR16* End = Start + StrLen(Start);
	while (End > Start && (End[-1] == L' ' || End[-1] == L'\t' || End[-1] == L'\r' || End[-1] == L'\n'))
		*--End = L'\0';

	*Token = Start;
}

//
// What one configuration line turned out to be.
//
typedef enum _CONFIG_LINE_KIND
{
	ConfigLineBlank,		// Empty, whitespace or comment only
	ConfigLineSetting,		// Key = value
	ConfigLineMalformed		// Something else, e.g. a missing '='
} CONFIG_LINE_KIND;

//
// Splits one line into a key and a value, dropping a '#' comment anywhere on the line.
//
STATIC
CONFIG_LINE_KIND
EFIAPI
SplitConfigLine(
	IN OUT CHAR16* Line,
	OUT CHAR16** Key,
	OUT CHAR16** Value
	)
{
	CHAR16* Comment = StrStr(Line, L"#");
	if (Comment != NULL)
		*Comment = L'\0';

	TrimConfigToken(&Line);
	if (*Line == L'\0')
		return ConfigLineBlank;

	CHAR16* Separator = StrStr(Line, L"=");
	if (Separator == NULL)
	{
		*Key = Line;
		return ConfigLineMalformed;
	}

	*Separator = L'\0';
	*Key = Line;
	*Value = Separator + 1;
	TrimConfigToken(Key);
	TrimConfigToken(Value);

	return ConfigLineSetting;
}

//
// Applies \EFI\EfiMirage\EfiMirage.cfg, if present, over the defaults in ConfigData.
//
// Accepted encodings are ASCII, UTF-8 with a BOM (bytes above 0x7F are replaced rather than
// aborting the parse) and UTF-16LE with or without a BOM. Keys are case-insensitive and matched
// whole; '#' starts a comment anywhere on a line. Unknown keys and malformed values are reported
// and skipped, leaving the previous value in place. A missing file is not an error.
//
// Returns TRUE if a configuration file was found and applied.
//
STATIC
BOOLEAN
EFIAPI
LoadConfigurationFile(
	IN OUT EFIMIRAGE_CONFIGURATION_DATA* ConfigData
	)
{
	EFI_FILE_HANDLE File = NULL;
	EFI_FILE_HANDLE Volume = NULL;
	if (EFI_ERROR(OpenFileAnywhere(EFIMIRAGE_CONFIG_FILENAME, &File, &Volume)))
		return FALSE;

	union {
		EFI_FILE_INFO Info;
		UINT8 Buffer[sizeof(EFI_FILE_INFO) + sizeof(EFIMIRAGE_CONFIG_FILENAME)];
	} FileInfo;
	UINTN InfoSize = sizeof(FileInfo);
	CONST EFI_STATUS InfoStatus = File->GetInfo(File, &gEfiFileInfoGuid, &InfoSize, &FileInfo);
	if (EFI_ERROR(InfoStatus) || InfoSize < sizeof(EFI_FILE_INFO) || InfoSize > sizeof(FileInfo) ||
		(FileInfo.Info.Attribute & EFI_FILE_DIRECTORY) != 0)
	{
		Print(L"[LOADER] Configuration %s is not a readable file (%r); ignored.\r\n",
			EFIMIRAGE_CONFIG_FILENAME, EFI_ERROR(InfoStatus) ? InfoStatus : EFI_UNSUPPORTED);
		File->Close(File);
		Volume->Close(Volume);
		return FALSE;
	}

	UINT8* Raw = AllocateZeroPool(EFIMIRAGE_CONFIG_MAX_BYTES + sizeof(CHAR16));
	CHAR16* Buffer = AllocateZeroPool((EFIMIRAGE_CONFIG_MAX_BYTES + 1) * sizeof(CHAR16));
	if (Raw == NULL || Buffer == NULL)
	{
		File->Close(File);
		Volume->Close(Volume);
		if (Raw != NULL)
			FreePool(Raw);
		if (Buffer != NULL)
			FreePool(Buffer);
		return FALSE;
	}

	// One extra byte distinguishes an exact-limit file from a silently truncated prefix.
	UINTN RawSize = EFIMIRAGE_CONFIG_MAX_BYTES + 1;
	CONST EFI_STATUS Status = File->Read(File, &RawSize, Raw);
	File->Close(File);
	Volume->Close(Volume);
	if (EFI_ERROR(Status) || RawSize > EFIMIRAGE_CONFIG_MAX_BYTES)
	{
		if (EFI_ERROR(Status))
			Print(L"[LOADER] Cannot read configuration %s: %r; ignored.\r\n", EFIMIRAGE_CONFIG_FILENAME, Status);
		else
			Print(L"[LOADER] Configuration %s exceeds %u bytes; reduce its size. File ignored.\r\n",
				EFIMIRAGE_CONFIG_FILENAME, (UINT32)EFIMIRAGE_CONFIG_MAX_BYTES);
		FreePool(Raw);
		FreePool(Buffer);
		return FALSE;
	}

	UINTN Length = 0;
	CONST UINTN Start = (RawSize >= 3 && Raw[0] == 0xEF && Raw[1] == 0xBB && Raw[2] == 0xBF) ? 3 : 0;
	CONST BOOLEAN Utf16Bom = RawSize - Start >= 2 && Raw[Start] == 0xFF && Raw[Start + 1] == 0xFE;
	UINTN OddZeros = 0, EvenZeros = 0;
	for (UINTN i = Start; i + 1 < RawSize && i - Start < 128; i += 2)
	{
		OddZeros += Raw[i + 1] == 0;
		EvenZeros += Raw[i] == 0;
	}
	CONST BOOLEAN Wide = Utf16Bom || (OddZeros >= 2 && OddZeros > EvenZeros * 2);
	CONST UINTN WideStart = Utf16Bom ? Start + 2 : Start;
	if ((RawSize >= 2 && Raw[0] == 0xFE && Raw[1] == 0xFF) ||
		(Wide && (RawSize - WideStart) % sizeof(CHAR16) != 0))
	{
		Print(L"[LOADER] Configuration %s has an unsupported or incomplete encoding; ignored.\r\n",
			EFIMIRAGE_CONFIG_FILENAME);
		FreePool(Raw);
		FreePool(Buffer);
		return FALSE;
	}
	if (Wide)
	{
		Length = (RawSize - WideStart) / sizeof(CHAR16);
		CopyMem(Buffer, Raw + WideStart, Length * sizeof(CHAR16));
	}
	else
	{
		for (UINTN i = Start; i < RawSize; ++i)
			Buffer[Length++] = Raw[i] < 0x80 ? (CHAR16)Raw[i] : L'?';
	}
	Buffer[Length] = L'\0';
	FreePool(Raw);
	for (UINTN i = 0; i + 1 < Length; ++i)
	{
		if (Buffer[i] == L'\0')
		{
			Print(L"[LOADER] Configuration %s contains an embedded NUL; ignored.\r\n",
				EFIMIRAGE_CONFIG_FILENAME);
			FreePool(Buffer);
			return FALSE;
		}
	}

	Print(L"[LOADER] Applying configuration from %s.\r\n", EFIMIRAGE_CONFIG_FILENAME);

	CHAR16* Line = Buffer;
	while (*Line != L'\0')
	{
		CHAR16* LineEnd = StrStr(Line, L"\n");
		if (LineEnd != NULL)
			*LineEnd = L'\0';

		CHAR16* Key;
		CHAR16* Value;
		CONST CONFIG_LINE_KIND Kind = SplitConfigLine(Line, &Key, &Value);
		if (Kind == ConfigLineMalformed)
			Print(L"[LOADER] Configuration line \"%s\" has no '='; ignored.\r\n", Key);
		else if (Kind == ConfigLineSetting)
		{
			BOOLEAN Boolean;
			if (EqualsIgnoreCase(Key, L"DseBypass"))
			{
				if (EqualsIgnoreCase(Value, L"hook"))
					ConfigData->DseBypassMethod = DSE_DISABLE_SETVARIABLE_HOOK;
				else if (EqualsIgnoreCase(Value, L"boot"))
					ConfigData->DseBypassMethod = DSE_DISABLE_AT_BOOT;
				else if (EqualsIgnoreCase(Value, L"none"))
					ConfigData->DseBypassMethod = DSE_DISABLE_NONE;
				else
					Print(L"[LOADER] Unknown DseBypass value \"%s\"; keeping %u.\r\n",
						Value, (UINT32)ConfigData->DseBypassMethod);
			}
			else if (EqualsIgnoreCase(Key, L"WaitForKeyPress"))
			{
				if (ParseConfigBoolean(Value, &Boolean))
					ConfigData->WaitForKeyPress = Boolean;
				else
					Print(L"[LOADER] Invalid WaitForKeyPress value \"%s\"; keeping %u.\r\n",
						Value, (UINT32)ConfigData->WaitForKeyPress);
			}
			else if (EqualsIgnoreCase(Key, L"FakeSecureBoot"))
			{
				if (ParseConfigBoolean(Value, &Boolean))
					ConfigData->FakeSecureBoot = Boolean;
				else
					Print(L"[LOADER] Invalid FakeSecureBoot value \"%s\"; keeping %u.\r\n",
						Value, (UINT32)ConfigData->FakeSecureBoot);
			}
			else if (EqualsIgnoreCase(Key, L"FakeDma"))
			{
				if (ParseConfigBoolean(Value, &Boolean))
					ConfigData->FakeDma = Boolean;
				else
					Print(L"[LOADER] Invalid FakeDma value \"%s\"; keeping %u.\r\n",
						Value, (UINT32)ConfigData->FakeDma);
			}
			else if (EqualsIgnoreCase(Key, L"FakeVbs"))
			{
				if (EqualsIgnoreCase(Value, L"2") || EqualsIgnoreCase(Value, L"audit"))
					ConfigData->FakeVbs = 2;
				else if (ParseConfigBoolean(Value, &Boolean))
					ConfigData->FakeVbs = Boolean ? 1 : 0;
				else if (EqualsIgnoreCase(Value, L"off"))
					ConfigData->FakeVbs = 0;
				else if (EqualsIgnoreCase(Value, L"strict"))
					ConfigData->FakeVbs = 1;
				else
					Print(L"[LOADER] Invalid FakeVbs value \"%s\"; keeping %u.\r\n",
						Value, (UINT32)ConfigData->FakeVbs);
			}
			else
			{
				Print(L"[LOADER] Unknown configuration key \"%s\"; ignored.\r\n", Key);
			}
		}

		if (LineEnd == NULL)
			break;
		Line = LineEnd + 1;
	}

	FreePool(Buffer);
	return TRUE;
}

//
// Find the optimal available console output mode and set it if it's not already the current mode
//
STATIC
EFI_STATUS
EFIAPI
SetHighestAvailableTextMode(
	VOID
	)
{
	if (gST->ConOut == NULL)
		return EFI_NOT_READY;

	INT32 MaxModeNum = 0;
	UINTN Cols, Rows, MaxCells = 0;
	EFI_STATUS Status = EFI_SUCCESS;

	for (INT32 ModeNum = 0; ModeNum < gST->ConOut->Mode->MaxMode; ModeNum++)
	{
		Status = gST->ConOut->QueryMode(gST->ConOut, ModeNum, &Cols, &Rows);
		if (EFI_ERROR(Status))
			continue;

		if (Rows != 0 && Cols > MAX_UINTN / Rows)
			continue;
		CONST UINTN Cells = Rows * Cols;
		if (Cells >= MaxCells)
		{
			MaxCells = Cells;
			MaxModeNum = ModeNum;
		}
	}

	if (gST->ConOut->Mode->Mode != MaxModeNum)
	{
		Status = gST->ConOut->SetMode(gST->ConOut, MaxModeNum);
	}

	// Clear screen and enable cursor
	gST->ConOut->ClearScreen(gST->ConOut);
	gST->ConOut->EnableCursor(gST->ConOut, TRUE);

	return Status;
}

STATIC
EFI_STATUS
EFIAPI
StartEfiMirage(
	IN BOOLEAN InteractiveConfiguration
	)
{
	EFIMIRAGE_DRIVER_PROTOCOL* EfiMirageDriverProtocol;
	EFI_DEVICE_PATH *DriverDevicePath = NULL;

	// 
	// Check if the driver is loaded 
	// 
	EFI_STATUS Status = gBS->LocateProtocol(&gEfiMirageDriverProtocolGuid,
											NULL,
											(VOID**)&EfiMirageDriverProtocol);
	if (EFI_ERROR(Status) && Status != EFI_NOT_FOUND)
		goto Exit;
	if (Status == EFI_NOT_FOUND)
	{
		Print(L"[LOADER] Locating and loading driver file %S...\r\n", EFIMIRAGE_DRIVER_FILENAME);
		EFI_LOADED_IMAGE_PROTOCOL* OwnImage = NULL;
		Status = gBS->OpenProtocol(gImageHandle, &gEfiLoadedImageProtocolGuid,
			(VOID**)&OwnImage, gImageHandle, NULL, EFI_OPEN_PROTOCOL_GET_PROTOCOL);
		CONST EFI_HANDLE OwnDevice = !EFI_ERROR(Status) && OwnImage != NULL ? OwnImage->DeviceHandle : NULL;
		for (UINTN Pass = 0; Pass < 2 && DriverDevicePath == NULL; ++Pass)
		{
			if (Pass == 0 && OwnDevice == NULL)
				continue;
			for (UINTN i = 0; i < ARRAY_SIZE(mDriverPaths); ++i)
			{
				Status = LocateFile(mDriverPaths[i], Pass == 0 ? OwnDevice : NULL, &DriverDevicePath);
				if (!EFI_ERROR(Status) || Status == EFI_OUT_OF_RESOURCES)
					break;
			}
			if (Status == EFI_OUT_OF_RESOURCES)
				break;
		}
		if (DriverDevicePath == NULL)
		{
			Print(L"[LOADER] Cannot locate driver file %S (%r).\r\n", EFIMIRAGE_DRIVER_FILENAME, Status);
			goto Exit;
		}

		EFI_HANDLE DriverHandle = NULL;
		Status = gBS->LoadImage(FALSE, // Request is not from boot manager
								gImageHandle,
								DriverDevicePath,
								NULL,
								0,
								&DriverHandle);
		if (EFI_ERROR(Status) || DriverHandle == NULL)
		{
			if (DriverHandle != NULL)
				gBS->UnloadImage(DriverHandle);
			if (!EFI_ERROR(Status))
				Status = EFI_LOAD_ERROR;
			Print(L"[LOADER] LoadImage failed: %llx (%r).\r\n", Status, Status);
			goto Exit;
		}

		Status = gBS->StartImage(DriverHandle, NULL, NULL);
		if (EFI_ERROR(Status))
		{
			Print(L"[LOADER] StartImage failed: %llx (%r).\r\n", Status, Status);
			goto Exit;
		}
	}
	else
	{
		ASSERT_EFI_ERROR(Status);
		Print(L"[LOADER] The driver is already loaded.\r\n");
	}

	Status = gBS->LocateProtocol(&gEfiMirageDriverProtocolGuid,
								NULL,
								(VOID**)&EfiMirageDriverProtocol);
	if (EFI_ERROR(Status))
	{
		Print(L"[LOADER] LocateProtocol failed: %llx (%r).\r\n", Status, Status);
		goto Exit;
	}

	//
	// Driver configuration: start from the defaults or the configuration file, then let HOME
	// override either.
	//
	EFIMIRAGE_CONFIGURATION_DATA ConfigData = {
		EFIMIRAGE_CONFIGURATION_DATA_VERSION,
		DSE_DISABLE_SETVARIABLE_HOOK,
		FALSE,
		TRUE,
		1,
		1,
		{ 0, 0 }
	};
	CONST BOOLEAN ConfiguredFromFile = LoadConfigurationFile(&ConfigData);

	// HOME overrides a configuration file rather than being ignored by it, and the prompts start
	// from whatever is in effect so far.
	if (InteractiveConfiguration)
	{
		CONST UINT16 DseDefault = ConfigData.DseBypassMethod == DSE_DISABLE_AT_BOOT ? L'2'
			: (ConfigData.DseBypassMethod == DSE_DISABLE_NONE ? L'3' : L'1');
		CONST UINT16 BooleanDefault = ConfigData.FakeSecureBoot ? L'2' : L'1';

		Print(L"\nChoose the type of DSE bypass (current: [%c]):\r\n"
			L"    [1] Runtime SetVariable hook\r\n    [2] Boot time DSE bypass\r\n    [3] No DSE bypass\r\n    ",
			DseDefault);
		CONST UINT16 AcceptedDseBypasses[] = { L'1', L'2', L'3' };
		CONST UINT16 SelectedDseBypass = PromptInput(AcceptedDseBypasses,
													sizeof(AcceptedDseBypasses) / sizeof(UINT16),
													DseDefault);

		Print(L"Wait for a keypress to continue after each patch stage (current: %s)?\n"
			L"    [1] No\r\n    [2] Yes (for debugging)\r\n    ",
			ConfigData.WaitForKeyPress ? L"Yes" : L"No");
		CONST UINT16 NoYes[] = { L'1', L'2' };
		CONST UINT16 SelectedWaitForKeyPress = PromptInput(NoYes,
														sizeof(NoYes) / sizeof(UINT16),
														ConfigData.WaitForKeyPress ? L'2' : L'1');

		Print(L"Report Secure Boot as enabled to Windows and software running on it (current: %s)?\n"
			L"    [1] No\r\n    [2] Yes\r\n    ",
			ConfigData.FakeSecureBoot ? L"Yes" : L"No");
		CONST UINT16 SelectedFakeSecureBoot = PromptInput(NoYes,
														sizeof(NoYes) / sizeof(UINT16),
														BooleanDefault);

		Print(L"Report VBS and memory integrity as enabled and running (current: %u)?\n"
			L"    [0] No\r\n    [1] Yes, HVCI enforced\r\n    [2] Yes, HVCI audit\r\n    ",
			(UINT32)ConfigData.FakeVbs);
		CONST UINT16 AcceptedVbs[] = { L'0', L'1', L'2' };
		CONST UINT16 SelectedFakeVbs = PromptInput(AcceptedVbs,
												sizeof(AcceptedVbs) / sizeof(UINT16),
												(UINT16)(L'0' + ConfigData.FakeVbs));

		Print(L"Report Kernel DMA Protection as available (current: %s)?\n"
			L"    [1] No\r\n    [2] Yes\r\n    ",
			ConfigData.FakeDma ? L"Yes" : L"No");
		CONST UINT16 SelectedFakeDma = PromptInput(NoYes,
												sizeof(NoYes) / sizeof(UINT16),
												ConfigData.FakeDma ? L'2' : L'1');

		switch (SelectedDseBypass)
		{
		case L'1':
		default:
			ConfigData.DseBypassMethod = DSE_DISABLE_SETVARIABLE_HOOK;
			break;
		case L'2':
			ConfigData.DseBypassMethod = DSE_DISABLE_AT_BOOT;
			break;
		case L'3':
			ConfigData.DseBypassMethod = DSE_DISABLE_NONE;
			break;
		}
		ConfigData.WaitForKeyPress = (BOOLEAN)(SelectedWaitForKeyPress == L'2');
		ConfigData.FakeSecureBoot = (BOOLEAN)(SelectedFakeSecureBoot == L'2');
		ConfigData.FakeVbs = (UINT8)(SelectedFakeVbs - L'0');
		ConfigData.FakeDma = (UINT8)(SelectedFakeDma == L'2');
	}

	if (ConfiguredFromFile || InteractiveConfiguration)
	{
		//
		// Send the configuration data to the driver
		//
		Status = EfiMirageDriverProtocol->Configure(&ConfigData);

		if (EFI_ERROR(Status))
			Print(L"[LOADER] Driver Configure() returned error %llx (%r).\r\n", Status, Status);
	}

Exit:
	if (DriverDevicePath != NULL)
		FreePool(DriverDevicePath);

	return Status;
}

STATIC
VOID
EFIAPI
ClearBootCurrent(
	IN BOOLEAN Updated
	)
{
	if (!Updated)
		return;
	CONST EFI_STATUS Status = gRT->SetVariable(EFI_BOOT_CURRENT_VARIABLE_NAME,
		&gEfiGlobalVariableGuid, 0, 0, NULL);
	if (EFI_ERROR(Status) && Status != EFI_NOT_FOUND)
		Print(L"Could not clear BootCurrent (%r); reboot before choosing another boot entry.\r\n", Status);
}

//
// Attempt to boot each Windows boot option in the BootOptions array.
// This function is a combined and simplified version of BootBootOptions (BdsDxe) and EfiBootManagerBoot (UefiBootManagerLib),
// except for the fact that we are of course not in the BDS phase and also not a driver or the platform boot manager.
// The Windows boot manager doesn't have to know about all this, that would only confuse it
//
STATIC
BOOLEAN
TryBootOptionsInOrder(
	IN EFI_BOOT_MANAGER_LOAD_OPTION *BootOptions,
	IN UINTN BootOptionCount,
	IN UINT16 CurrentBootOptionIndex,
	IN BOOLEAN OnlyBootWindows
	)
{
	//
	// Iterate over the boot options 'in BootOrder order'
	//
	for (UINTN Index = 0; Index < BootOptionCount; ++Index)
	{
		//
		// This is us
		//
		if (BootOptions[Index].OptionNumber == CurrentBootOptionIndex)
			continue;

		//
		// No LOAD_OPTION_ACTIVE, no load
		//
		if ((BootOptions[Index].Attributes & LOAD_OPTION_ACTIVE) == 0)
			continue;

		//
		// Ignore LOAD_OPTION_CATEGORY_APP entries
		//
		if ((BootOptions[Index].Attributes & LOAD_OPTION_CATEGORY) != LOAD_OPTION_CATEGORY_BOOT)
			continue;

		//
		// Ignore legacy (BBS) entries, unless non-Windows entries are allowed (second boot attempt)
		//
		if (BootOptions[Index].FilePath == NULL)
		{
			BootOptions[Index].Status = EFI_INVALID_PARAMETER;
			continue;
		}
		const BOOLEAN IsLegacy = DevicePathType(BootOptions[Index].FilePath) == BBS_DEVICE_PATH &&
			DevicePathSubType(BootOptions[Index].FilePath) == BBS_BBS_DP;
		if (OnlyBootWindows && IsLegacy)
			continue;

		//
		// Filter out non-Windows boot entries.
		// Check the description first as "Windows Boot Manager" entries are obviously going to boot Windows.
		// However the inverse is not true, i.e. not all entries that boot Windows will have this description.
		//
		BOOLEAN MaybeWindows = FALSE;
		if (BootOptions[Index].Description != NULL &&
			StrStr(BootOptions[Index].Description, L"Windows Boot Manager") != NULL)
		{
			MaybeWindows = TRUE;
		}

		// We need the full path to LoadImage the file with BootPolicy = TRUE.
		UINTN FileSize = 0;
		EFI_DEVICE_PATH_PROTOCOL* FullPath = NULL;
		VOID* FileBuffer = EfiBootManagerGetLoadOptionBuffer(BootOptions[Index].FilePath, &FullPath, &FileSize);
		if (FileBuffer != NULL)
			FreePool(FileBuffer);

		// EDK2's EfiBootManagerGetLoadOptionBuffer will sometimes give a NULL "full path"
		// from an originally non-NULL file path. If so, swap it back (and don't free it).
		if (FullPath == NULL)
			FullPath = BootOptions[Index].FilePath;

		// Get the text representation of the device path
		CHAR16* ConvertedPath = ConvertDevicePathToText(FullPath, FALSE, FALSE);

		// If this is not a named "Windows Boot Manager" entry, apply some heuristics based on the device path,
		// which must end in "bootmgfw.efi" or "bootx64.efi". In the latter case we may get false positives,
		// but for some types of boots the filename will always be bootx64.efi, so this can't be avoided.
		if (!MaybeWindows &&
			ConvertedPath != NULL &&
			(StriStr(ConvertedPath, L"bootmgfw.efi") != NULL || StriStr(ConvertedPath, L"bootx64.efi") != NULL))
		{
			MaybeWindows = TRUE;
		}

		if (OnlyBootWindows && !MaybeWindows)
		{
			if (FullPath != BootOptions[Index].FilePath)
				FreePool(FullPath);
			if (ConvertedPath != NULL)
				FreePool(ConvertedPath);
			
			// Not Windows; skip this entry
			continue;
		}

		// Print what we're booting
		if (ConvertedPath != NULL)
		{
			Print(L"Booting \"%S\"...\r\n    -> %S = %S\r\n",
				(BootOptions[Index].Description != NULL ? BootOptions[Index].Description : L"<null description>"),
				IsLegacy ? L"Legacy path" : L"Path", ConvertedPath);
			FreePool(ConvertedPath);
		}

		//
		// Boot this image.
		//
		// EfiBootManagerBoot also manages boot-option transitions. This loader makes its own
		// selection; the memory-type update below cannot reset this platform because
		// PcdResetOnMemoryTypeInformationChange is FALSE.
		//
		// Change the BootCurrent variable to the option number for our boot selection
		UINT16 OptionNumber = (UINT16)BootOptions[Index].OptionNumber;
		EFI_STATUS Status = gRT->SetVariable(EFI_BOOT_CURRENT_VARIABLE_NAME,
											&gEfiGlobalVariableGuid,
											EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
											sizeof(UINT16),
											&OptionNumber);
		CONST BOOLEAN BootCurrentUpdated = !EFI_ERROR(Status);
		if (!BootCurrentUpdated)
			Print(L"BootCurrent could not be updated (%r); booting with its existing value.\r\n", Status);

		// Signal the EVT_SIGNAL_READY_TO_BOOT event
		EfiSignalEventReadyToBoot();
		REPORT_STATUS_CODE(EFI_PROGRESS_CODE, (EFI_SOFTWARE_DXE_BS_DRIVER | EFI_SW_DXE_BS_PC_READY_TO_BOOT_EVENT));

		// Repair system through DriverHealth protocol
		BmRepairAllControllers(0);

		// Save the memory map in the MemoryTypeInformation variable for resuming from ACPI S4 (hibernate)
		BmSetMemoryTypeInformationVariable((BootOptions[Index].Attributes & LOAD_OPTION_CATEGORY) == LOAD_OPTION_CATEGORY_BOOT);

		// Handle BBS entries
		if (IsLegacy)
		{
			Print(L"\r\nNOTE: EfiMirage does not support legacy (non-UEFI) Windows installations.\r\n"
				L"The legacy OS will be booted, but EfiMirage will not work.\r\nPress any key to acknowledge...\r\n");
			WaitForKey();

			EFI_LEGACY_BIOS_PROTOCOL *LegacyBios = NULL;
			Status = gBS->LocateProtocol(&gEfiLegacyBiosProtocolGuid,
										NULL,
										(VOID**)&LegacyBios);
			if (FullPath != BootOptions[Index].FilePath)
				FreePool(FullPath);
			if (!EFI_ERROR(Status) && LegacyBios != NULL)
				Status = LegacyBios->LegacyBoot(LegacyBios,
								(BBS_BBS_DEVICE_PATH*)BootOptions[Index].FilePath,
								BootOptions[Index].OptionalDataSize,
								BootOptions[Index].OptionalData);
			else if (!EFI_ERROR(Status))
				Status = EFI_NOT_FOUND;
			BootOptions[Index].Status = Status;
			ClearBootCurrent(BootCurrentUpdated);
			return !EFI_ERROR(Status);
		}

		// Ensure the image path is connected end-to-end by Dispatch()ing any required drivers through DXE services
		EfiBootManagerConnectDevicePath(BootOptions[Index].FilePath, NULL);

		// Instead of creating a ramdisk and reading the file into it (¿que?), just pass the path we saved earlier.
		// This is the point where the driver kicks in via its LoadImage hook.
		REPORT_STATUS_CODE(EFI_PROGRESS_CODE, PcdGet32(PcdProgressCodeOsLoaderLoad));
		EFI_HANDLE ImageHandle = NULL;
		Status = gBS->LoadImage(TRUE,
								gImageHandle,
								FullPath,
								NULL,
								0,
								&ImageHandle);

		if (FullPath != BootOptions[Index].FilePath)
			FreePool(FullPath);

		if (EFI_ERROR(Status) || ImageHandle == NULL)
		{
			if (Status == EFI_SECURITY_VIOLATION && ImageHandle != NULL)
				gBS->UnloadImage(ImageHandle);
			if (!EFI_ERROR(Status))
				Status = EFI_LOAD_ERROR;
			Print(L"LoadImage error %llx (%r)\r\n", Status, Status);
			BootOptions[Index].Status = Status;
			ClearBootCurrent(BootCurrentUpdated);
			continue;
		}

		// Get loaded image info
		EFI_LOADED_IMAGE_PROTOCOL* ImageInfo = NULL;
		Status = gBS->OpenProtocol(ImageHandle,
									&gEfiLoadedImageProtocolGuid,
									(VOID**)&ImageInfo,
									gImageHandle,
									NULL,
									EFI_OPEN_PROTOCOL_GET_PROTOCOL);
		if (EFI_ERROR(Status) || ImageInfo == NULL)
		{
			if (!EFI_ERROR(Status))
				Status = EFI_NOT_FOUND;
			BootOptions[Index].Status = Status;
			gBS->UnloadImage(ImageHandle);
			ClearBootCurrent(BootCurrentUpdated);
			continue;
		}

		// Set image load options from the boot option
		if (!BmIsAutoCreateBootOption(&BootOptions[Index]))
		{
			ImageInfo->LoadOptionsSize = BootOptions[Index].OptionalDataSize;
			ImageInfo->LoadOptions = BootOptions[Index].OptionalData;
		}

		// "Clean to NULL because the image is loaded directly from the firmware's boot manager." (EDK2) Good call, I agree
		ImageInfo->ParentHandle = NULL;

		// Enable the Watchdog Timer for 5 minutes before calling the image
		gBS->SetWatchdogTimer((UINTN)(5 * 60), 0x0000, 0x00, NULL);

		// Start the image and set the return code in the boot option status
		REPORT_STATUS_CODE(EFI_PROGRESS_CODE, PcdGet32(PcdProgressCodeOsLoaderStart));
		Status = gBS->StartImage(ImageHandle,
								&BootOptions[Index].ExitDataSize,
								&BootOptions[Index].ExitData);
		BootOptions[Index].Status = Status;
		// An image that returns, including one returning an error, leaves us in boot services.
		gBS->SetWatchdogTimer(0, 0, 0, NULL);
		ClearBootCurrent(BootCurrentUpdated);
		if (EFI_ERROR(Status))
		{
			Print(L"StartImage error %llx (%r)\r\n", Status, Status);
			continue;
		}
		return TRUE;
	}

	// All boot attempts failed, or no suitable entries were found
	return FALSE;
}

EFI_STATUS
EFIAPI
UefiMain(
	IN EFI_HANDLE ImageHandle,
	IN EFI_SYSTEM_TABLE* SystemTable
	)
{
	//
	// Connect all drivers to all controllers
	//
	EfiBootManagerConnectAll();

	//
	// Set the highest available console mode and clear the screen
	//
	SetHighestAvailableTextMode();

	//
	// Turn off the watchdog timer
	//
	gBS->SetWatchdogTimer(0, 0, 0, NULL);

	//
	// Query the console input handle for the Simple Text Input Ex protocol
	//
	gBS->HandleProtocol(gST->ConsoleInHandle, &gEfiSimpleTextInputExProtocolGuid, (VOID **)&mTextInputEx);

	//
	// Allow user to configure the driver by pressing a hotkey
	//
	Print(L"Press <HOME> to configure EfiMirage (overrides %s)...\r\n", EFIMIRAGE_CONFIG_FILENAME);
	CONST BOOLEAN InteractiveConfiguration = WaitForKeyWithTimeout(1500) == SCAN_HOME;

	//
	// Locate, load, start and configure the driver
	//
	CONST EFI_STATUS DriverStatus = StartEfiMirage(InteractiveConfiguration);
	if (EFI_ERROR(DriverStatus))
	{
		Print(L"\r\nERROR: driver load failed with status %llx (%r).\r\n"
			L"Press any key to continue, press ESC to return to the firmware or shell, or wait five seconds.\r\n",
			DriverStatus, DriverStatus);
		if (WaitForKeyWithTimeout(5000) == SCAN_ESC)
		{
			gBS->Exit(gImageHandle, DriverStatus, 0, NULL);
			return DriverStatus;
		}
	}

	//
	// Start the "boot through" procedure to boot Windows.
	//
	// First obtain our own boot option number, since we don't want to boot ourselves again
	UINT16 CurrentBootOptionIndex;
	UINT32 Attributes = EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS;
	UINTN Size = sizeof(CurrentBootOptionIndex);
	CONST EFI_STATUS Status = gRT->GetVariable(EFI_BOOT_CURRENT_VARIABLE_NAME,
												&gEfiGlobalVariableGuid,
												&Attributes,
												&Size,
												&CurrentBootOptionIndex);
	if (EFI_ERROR(Status))
	{
		CurrentBootOptionIndex = 0xFFFF;
		Print(L"WARNING: failed to query the current boot option index variable.\r\n"
			L"This could lead to the current device being booted recursively.\r\n"
			L"If you booted from a removable device, it is recommended that you remove it now.\r\n"
			L"\r\nPress any key to continue...\r\n");
		WaitForKey();
	}

	// Query all boot options, and try each following the order set in the "BootOrder" variable, except
	// (1) Do not boot ourselves again, and
	// (2) The description or filename must indicate the boot option is some form of Windows.
	UINTN BootOptionCount = 0;
	EFI_BOOT_MANAGER_LOAD_OPTION* BootOptions = EfiBootManagerGetLoadOptions(&BootOptionCount, LoadOptionTypeBoot);
	if (BootOptions == NULL)
		BootOptionCount = 0;
	BOOLEAN BootSuccess = TryBootOptionsInOrder(BootOptions,
												BootOptionCount,
												CurrentBootOptionIndex,
												TRUE);
	if (!BootSuccess)
	{
		// We did not find any Windows boot entry; retry without the "must be Windows" restriction.
		BootSuccess = TryBootOptionsInOrder(BootOptions,
											BootOptionCount,
											CurrentBootOptionIndex,
											FALSE);
	}
	if (BootOptions != NULL)
		EfiBootManagerFreeLoadOptions(BootOptions, BootOptionCount);

	if (BootSuccess)
		return EFI_SUCCESS;

	// We should never reach this unless something is seriously wrong (no boot device / partition table corrupted / catastrophic boot manager failure...)
	Print(L"Failed to boot anything. This is super bad!\r\n"
		L"Press any key to return to the firmware or shell,\r\nwhich will surely fix this and not make things worse.\r\n");
	WaitForKey();

	gBS->Exit(gImageHandle, EFI_SUCCESS, 0, NULL);

	return EFI_SUCCESS;
}
