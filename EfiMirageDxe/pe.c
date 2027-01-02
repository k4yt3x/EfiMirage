#include "EfiMirageDxe.h"

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>


STATIC
BOOLEAN
EFIAPI
RtlIsCanonicalAddress(
	UINTN Address
	)
{
#if defined(MDE_CPU_IA32)
	// 32-bit mode only supports 4GB max, so limits are not an issue
	return TRUE;
#elif defined(MDE_CPU_X64)
	CONST UINTN LinearAddressBits = IsFiveLevelPagingEnabled() ? 57 : 48;
	return ((UINTN)(((INTN)Address >> LinearAddressBits) + 1) <= 1) ||
		((AsmReadMsr64(MSR_EFER) & EFER_UAIE) != 0);
#endif
}

PEFI_IMAGE_NT_HEADERS
EFIAPI
RtlpImageNtHeaderEx(
	IN CONST VOID* Base,
	IN UINTN Size
	)
{
	if (Base == NULL || Size < sizeof(EFI_IMAGE_DOS_HEADER) ||
		((PEFI_IMAGE_DOS_HEADER)Base)->e_magic != EFI_IMAGE_DOS_SIGNATURE)
		return NULL;

	CONST UINT32 NtOffset = ((PEFI_IMAGE_DOS_HEADER)Base)->e_lfanew;
	CONST UINTN HeaderPrefix = FIELD_OFFSET(EFI_IMAGE_NT_HEADERS, OptionalHeader);
	if (NtOffset < sizeof(EFI_IMAGE_DOS_HEADER) || NtOffset > Size ||
		HeaderPrefix + sizeof(UINT16) > Size - NtOffset)
		return NULL;

	CONST PEFI_IMAGE_NT_HEADERS NtHeaders = (PEFI_IMAGE_NT_HEADERS)((UINT8*)Base + NtOffset);
	if (!RtlIsCanonicalAddress((UINTN)NtHeaders) || NtHeaders->Signature != EFI_IMAGE_NT_SIGNATURE)
		return NULL;

	CONST UINT16 OptionalSize = NtHeaders->FileHeader.SizeOfOptionalHeader;
	if (OptionalSize > Size - NtOffset - HeaderPrefix)
		return NULL;
	CONST UINT16 Magic = NtHeaders->OptionalHeader.Magic;
	UINTN DirectoryOffset;
	if (Magic == EFI_IMAGE_NT_OPTIONAL_HDR64_MAGIC)
		DirectoryOffset = FIELD_OFFSET(EFI_IMAGE_OPTIONAL_HEADER64, DataDirectory);
	else if (Magic == EFI_IMAGE_NT_OPTIONAL_HDR32_MAGIC)
		DirectoryOffset = FIELD_OFFSET(EFI_IMAGE_OPTIONAL_HEADER32, DataDirectory);
	else
		return NULL;
	if (OptionalSize < DirectoryOffset ||
		HEADER_FIELD(NtHeaders, NumberOfRvaAndSizes) >
			(OptionalSize - DirectoryOffset) / sizeof(EFI_IMAGE_DATA_DIRECTORY))
		return NULL;

	CONST UINTN SectionOffset = NtOffset + HeaderPrefix + OptionalSize;
	CONST UINTN SectionBytes = (UINTN)NtHeaders->FileHeader.NumberOfSections * sizeof(EFI_IMAGE_SECTION_HEADER);
	CONST UINTN ImageSize = HEADER_FIELD(NtHeaders, SizeOfImage);
	CONST UINTN HeadersSize = HEADER_FIELD(NtHeaders, SizeOfHeaders);
	if (NtHeaders->FileHeader.NumberOfSections == 0 || SectionBytes > Size - SectionOffset ||
		HeadersSize < SectionOffset + SectionBytes || HeadersSize > Size ||
		ImageSize < HeadersSize || ImageSize > Size)
		return NULL;

	CONST PEFI_IMAGE_SECTION_HEADER Sections = IMAGE_FIRST_SECTION(NtHeaders);
	for (UINT16 i = 0; i < NtHeaders->FileHeader.NumberOfSections; ++i)
	{
		CONST UINT32 Rva = Sections[i].VirtualAddress;
		CONST UINT32 Span = MAX(Sections[i].Misc.VirtualSize, Sections[i].SizeOfRawData);
		if (Rva > ImageSize || Span > ImageSize - Rva)
			return NULL;
	}
	return NtHeaders;
}

STATIC
BOOLEAN
EFIAPI
ImageRvaFits(
	IN PEFI_IMAGE_NT_HEADERS NtHeaders,
	IN UINTN Rva,
	IN UINTN Length
	)
{
	CONST UINTN ImageSize = HEADER_FIELD(NtHeaders, SizeOfImage);
	return Rva <= ImageSize && Length <= ImageSize - Rva;
}

INPUT_FILETYPE
EFIAPI
GetInputFileType(
	IN CONST UINT8* ImageBase,
	IN UINTN ImageSize
	)
{
	if (ImageBase == NULL || ImageSize < sizeof(UINT16))
		return Unknown;

	// The non-EFI bootmgr starts with a 16 bit real mode stub instead of the standard MZ header
	if (*(UINT16*)ImageBase == 0xD5E9)
		return Bootmgr;

	CONST PEFI_IMAGE_NT_HEADERS NtHeaders = RtlpImageNtHeaderEx(ImageBase, ImageSize);
	if (NtHeaders == NULL)
		return Unknown;

	CONST UINT16 Subsystem = HEADER_FIELD(NtHeaders, Subsystem);
	if (Subsystem == EFI_IMAGE_SUBSYSTEM_NATIVE)
		return Ntoskrnl;

	if (Subsystem == EFI_IMAGE_SUBSYSTEM_EFI_APPLICATION)
	{
		// Of the Windows loaders, only bootmgfw.efi has this subsystem type.
		// Check for the BCD Bootmgr GUID, { 9DEA862C-5CDD-4E70-ACC1-F32B344D4795 }, which is present in bootmgfw/bootmgr (and on Win >= 8 also winload.[exe|efi])
		CONST EFI_GUID BcdWindowsBootmgrGuid = { 0x9dea862c, 0x5cdd, 0x4e70, { 0xac, 0xc1, 0xf3, 0x2b, 0x34, 0x4d, 0x47, 0x95 } };
		for (UINTN Offset = 0; Offset <= ImageSize - sizeof(BcdWindowsBootmgrGuid); Offset += sizeof(VOID*))
		{
			CONST UINT8* Address = ImageBase + Offset;
			if (CompareGuid((CONST GUID*)Address, &BcdWindowsBootmgrGuid))
			{
				return BootmgfwEfi;
			}
		}

		// Some other OS is being booted
		return Unknown;
	}

	// All remaining known possibilities have subsystem 0x10 (Windows boot application)
	if (Subsystem != EFI_IMAGE_SUBSYSTEM_WINDOWS_BOOT_APPLICATION)
	{
		DEBUG((DEBUG_WARN, "Unknown subsystem type 0x%02X.\r\n", Subsystem));
		return Unknown;
	}

	// Brute force scan .rsrc to check if this is either winload.efi or bootmgr.efi.
	// We've already eliminated bootmgr and bootmgfw.efi as candidates, so there will be no false positives
	UINT32 Size = 0;
	EFI_IMAGE_RESOURCE_DIRECTORY *ResourceDirTable =
		GetImageDirectory(ImageBase, ImageSize, EFI_IMAGE_DIRECTORY_ENTRY_RESOURCE, &Size);
	CONST UINTN BootmgrTextLength = sizeof(L"BOOTMGR.XSL") - sizeof(CHAR16);
	CONST UINTN WinloadTextLength = sizeof(L"OSLOADER.XSL") - sizeof(CHAR16);
	if (ResourceDirTable == NULL || Size < BootmgrTextLength)
		return Unknown;

	for (UINTN Offset = 0; Offset <= Size - BootmgrTextLength; Offset += sizeof(CHAR16))
	{
		CONST UINT8* Address = (UINT8*)ResourceDirTable + Offset;
		if (CompareMem(Address, L"BOOTMGR.XSL", BootmgrTextLength) == 0)
			return BootmgrEfi;
		if (Size - Offset >= WinloadTextLength &&
			CompareMem(Address, L"OSLOADER.XSL", WinloadTextLength) == 0)
			return WinloadEfi;
	}

	// Any remaining images that could slip through here (SecConfig.efi, winresume.efi) are not relevant for us
	return Unknown;
}

CONST CHAR16*
EFIAPI
FileTypeToString(
	IN INPUT_FILETYPE FileType
	)
{
	switch (FileType)
	{
		case Bootmgr:
			return L"bootmgr";
		case WinloadExe:
			return L"winload.exe";
		case BootmgfwEfi:
			return L"bootmgfw.efi";
		case BootmgrEfi:
			return L"bootmgr.efi";
		case WinloadEfi:
			return L"winload.efi";
		case Ntoskrnl:
			return L"ntoskrnl.exe";
		case Unknown:
		default:
			return L"<unknown>";
	}
}

VOID*
EFIAPI
GetProcedureAddress(
	IN UINTN DllBase,
	IN PEFI_IMAGE_NT_HEADERS NtHeaders,
	IN CONST CHAR8* RoutineName
	)
{
	if (DllBase == 0 || NtHeaders == NULL || RoutineName == NULL ||
		HEADER_FIELD(NtHeaders, NumberOfRvaAndSizes) <= EFI_IMAGE_DIRECTORY_ENTRY_EXPORT)
		return NULL;

	CONST PEFI_IMAGE_DATA_DIRECTORY Directories = HEADER_FIELD(NtHeaders, DataDirectory);
	CONST UINT32 ExportRva = Directories[EFI_IMAGE_DIRECTORY_ENTRY_EXPORT].VirtualAddress;
	CONST UINT32 ExportSize = Directories[EFI_IMAGE_DIRECTORY_ENTRY_EXPORT].Size;
	if (ExportRva == 0 || ExportSize < sizeof(EFI_IMAGE_EXPORT_DIRECTORY) ||
		!ImageRvaFits(NtHeaders, ExportRva, ExportSize))
		return NULL;
	CONST PEFI_IMAGE_EXPORT_DIRECTORY Exports = (PEFI_IMAGE_EXPORT_DIRECTORY)(DllBase + ExportRva);
	if (Exports->NumberOfNames == 0 || Exports->NumberOfNames > MAX_INT32 ||
		!ImageRvaFits(NtHeaders, Exports->AddressOfFunctions,
			(UINTN)Exports->NumberOfFunctions * sizeof(UINT32)) ||
		!ImageRvaFits(NtHeaders, Exports->AddressOfNameOrdinals,
			(UINTN)Exports->NumberOfNames * sizeof(UINT16)) ||
		!ImageRvaFits(NtHeaders, Exports->AddressOfNames,
			(UINTN)Exports->NumberOfNames * sizeof(UINT32)))
		return NULL;

	CONST UINT32* Functions = (UINT32*)(DllBase + Exports->AddressOfFunctions);
	CONST UINT16* Ordinals = (UINT16*)(DllBase + Exports->AddressOfNameOrdinals);
	CONST UINT32* Names = (UINT32*)(DllBase + Exports->AddressOfNames);
	INT32 Low = 0;
	INT32 High = (INT32)Exports->NumberOfNames - 1;
	while (Low <= High)
	{
		CONST INT32 Middle = Low + (High - Low) / 2;
		CONST UINT32 NameRva = Names[Middle];
		if (!ImageRvaFits(NtHeaders, NameRva, 1) ||
			AsciiStrnLenS((CHAR8*)(DllBase + NameRva),
				HEADER_FIELD(NtHeaders, SizeOfImage) - NameRva) ==
				HEADER_FIELD(NtHeaders, SizeOfImage) - NameRva)
			return NULL;
		CONST INTN Result = AsciiStrCmp(RoutineName, (CHAR8*)(DllBase + NameRva));
		if (Result < 0)
			High = Middle - 1;
		else if (Result > 0)
			Low = Middle + 1;
		else
		{
			if (Ordinals[Middle] >= Exports->NumberOfFunctions)
				return NULL;
			CONST UINT32 FunctionRva = Functions[Ordinals[Middle]];
			if (!ImageRvaFits(NtHeaders, FunctionRva, 1) ||
				(FunctionRva >= ExportRva && FunctionRva < ExportRva + ExportSize))
				return NULL;
			return (VOID*)(DllBase + FunctionRva);
		}
	}
	return NULL;
}

EFI_STATUS
EFIAPI
FindIATAddressForImport(
	IN CONST VOID* ImageBase,
	IN PEFI_IMAGE_NT_HEADERS NtHeaders,
	IN CONST CHAR8* ImportDllName,
	IN CONST CHAR8* FunctionName,
	OUT VOID **FunctionIATAddress
	)
{
	if (FunctionIATAddress == NULL)
		return EFI_INVALID_PARAMETER;
	*FunctionIATAddress = NULL;
	if (ImageBase == NULL || NtHeaders == NULL || ImportDllName == NULL || FunctionName == NULL)
		return EFI_INVALID_PARAMETER;

	UINT32 ImportSize = 0;
	CONST PIMAGE_IMPORT_DESCRIPTOR Descriptors = GetImageDirectory(ImageBase, HEADER_FIELD(NtHeaders, SizeOfImage),
			EFI_IMAGE_DIRECTORY_ENTRY_IMPORT, &ImportSize);
	if (Descriptors == NULL || ImportSize < sizeof(*Descriptors))
		return EFI_NOT_FOUND;

	CONST UINTN ThunkWidth = IMAGE64(NtHeaders) ? sizeof(IMAGE_THUNK_DATA64) : sizeof(IMAGE_THUNK_DATA32);
	CONST UINTN ImageSize = HEADER_FIELD(NtHeaders, SizeOfImage);
	for (UINT32 i = 0; i < ImportSize / sizeof(*Descriptors); ++i)
	{
		CONST PIMAGE_IMPORT_DESCRIPTOR Descriptor = &Descriptors[i];
		if (Descriptor->Name == 0 && Descriptor->FirstThunk == 0)
			break;
		CONST UINT32 NameRva = Descriptor->Name;
		if (!ImageRvaFits(NtHeaders, NameRva, 1) ||
			AsciiStrnLenS((CHAR8*)ImageBase + NameRva, ImageSize - NameRva) == ImageSize - NameRva ||
			AsciiStriCmp((CHAR8*)ImageBase + NameRva, ImportDllName) != 0)
			continue;
		if (Descriptor->FirstThunk == 0)
			return EFI_NOT_FOUND;

		CONST UINT32 ThunkRva = Descriptor->u.OriginalFirstThunk != 0
			? Descriptor->u.OriginalFirstThunk : Descriptor->FirstThunk;
		if (!ImageRvaFits(NtHeaders, ThunkRva, ThunkWidth))
			return EFI_NOT_FOUND;
		for (UINTN j = 0; j < (ImageSize - ThunkRva) / ThunkWidth; ++j)
		{
			CONST UINTN EntryRva = (UINTN)ThunkRva + j * ThunkWidth;
			UINT64 Entry;
			if (ThunkWidth == sizeof(IMAGE_THUNK_DATA64))
				Entry = ((PIMAGE_THUNK_DATA64)((UINT8*)ImageBase + EntryRva))->u1.AddressOfData;
			else
				Entry = ((PIMAGE_THUNK_DATA32)((UINT8*)ImageBase + EntryRva))->u1.AddressOfData;
			if (Entry == 0)
				break;
			if ((Entry & (ThunkWidth == sizeof(IMAGE_THUNK_DATA64) ? IMAGE_ORDINAL_FLAG64 : IMAGE_ORDINAL_FLAG32)) != 0)
				continue;
			if (Entry > MAX_UINT32 ||
				!ImageRvaFits(NtHeaders, Entry, sizeof(UINT16) + 1))
				return EFI_NOT_FOUND;
			CONST PIMAGE_IMPORT_BY_NAME Import = (PIMAGE_IMPORT_BY_NAME)((UINT8*)ImageBase + (UINTN)Entry);
			CONST UINTN Remaining = ImageSize - (UINTN)Entry - sizeof(UINT16);
			if (AsciiStrnLenS(Import->Name, Remaining) == Remaining)
				return EFI_NOT_FOUND;
			if (AsciiStriCmp(Import->Name, FunctionName) != 0)
				continue;
			CONST UINTN IatRva = (UINTN)Descriptor->FirstThunk + j * ThunkWidth;
			if (!ImageRvaFits(NtHeaders, IatRva, ThunkWidth))
				return EFI_NOT_FOUND;
			*FunctionIATAddress = (UINT8*)ImageBase + IatRva;
			return EFI_SUCCESS;
		}
	}
	return EFI_NOT_FOUND;
}

VOID*
EFIAPI
GetImageDirectory(
	IN CONST VOID* Base,
	IN UINTN ImageSize,
	IN UINT16 DirectoryEntry,
	OUT UINT32 *Size
	)
{
	if (Size == NULL)
		return NULL;
	*Size = 0;
	CONST PEFI_IMAGE_NT_HEADERS NtHeaders = RtlpImageNtHeaderEx(Base, ImageSize);
	if (NtHeaders == NULL || DirectoryEntry >= HEADER_FIELD(NtHeaders, NumberOfRvaAndSizes))
		return NULL;

	CONST PEFI_IMAGE_DATA_DIRECTORY Directories = HEADER_FIELD(NtHeaders, DataDirectory);
	CONST UINT32 Rva = Directories[DirectoryEntry].VirtualAddress;
	CONST UINT32 Length = Directories[DirectoryEntry].Size;
	if (Rva == 0 || Length == 0 || !ImageRvaFits(NtHeaders, Rva, Length))
		return NULL;

	*Size = Length;
	return (UINT8*)Base + Rva;
}

// Finds the start of a function given an address within it using the function unwind data in the exception directory.
// Returns NULL if AddressInFunction is NULL (this simplifies error checking logic in calling functions).
//
// NB. The (preserved) presence of function unwind data in EFI PE files is unusual outside of Microsoft binaries,
// and this function cannot reliably be used on arbitrary PE images.
UINT8*
EFIAPI
FindFunctionStart(
	IN CONST UINT8* ImageBase,
	IN PEFI_IMAGE_NT_HEADERS NtHeaders,
	IN CONST UINT8* AddressInFunction
	)
{
	if (ImageBase == NULL || NtHeaders == NULL || AddressInFunction == NULL ||
		(UINTN)AddressInFunction < (UINTN)ImageBase ||
		!ImageRvaFits(NtHeaders, (UINTN)AddressInFunction - (UINTN)ImageBase, 1) ||
		HEADER_FIELD(NtHeaders, NumberOfRvaAndSizes) <= EFI_IMAGE_DIRECTORY_ENTRY_EXCEPTION)
		return NULL;

	CONST PEFI_IMAGE_DATA_DIRECTORY Directories = HEADER_FIELD(NtHeaders, DataDirectory);
	CONST UINT32 TableRva = Directories[EFI_IMAGE_DIRECTORY_ENTRY_EXCEPTION].VirtualAddress;
	CONST UINT32 TableSize = Directories[EFI_IMAGE_DIRECTORY_ENTRY_EXCEPTION].Size;
	if (TableRva == 0 || TableSize < sizeof(IMAGE_RUNTIME_FUNCTION_ENTRY) ||
		!ImageRvaFits(NtHeaders, TableRva, TableSize))
		return NULL;
	CONST PIMAGE_RUNTIME_FUNCTION_ENTRY Table = (PIMAGE_RUNTIME_FUNCTION_ENTRY)(ImageBase + TableRva);
	CONST UINT32 RelativeAddress = (UINT32)(AddressInFunction - ImageBase);
	PIMAGE_RUNTIME_FUNCTION_ENTRY FunctionEntry = NULL;
	INT32 Low = 0;
	INT32 High = (INT32)(TableSize / sizeof(IMAGE_RUNTIME_FUNCTION_ENTRY)) - 1;
	while (High >= Low)
	{
		CONST INT32 Middle = Low + (High - Low) / 2;
		FunctionEntry = &Table[Middle];
		if (RelativeAddress < FunctionEntry->BeginAddress)
			High = Middle - 1;
		else if (RelativeAddress >= FunctionEntry->EndAddress)
			Low = Middle + 1;
		else
			break;
	}
	if (High < Low)
		return NULL;

	for (UINT32 i = 0; (FunctionEntry->u.UnwindData & RUNTIME_FUNCTION_INDIRECT) != 0; ++i)
	{
		CONST UINT32 Rva = FunctionEntry->u.UnwindData & ~RUNTIME_FUNCTION_INDIRECT;
		if (i == UNWIND_CHAIN_LIMIT || !ImageRvaFits(NtHeaders, Rva, sizeof(*FunctionEntry)))
			return NULL;
		FunctionEntry = (PIMAGE_RUNTIME_FUNCTION_ENTRY)(ImageBase + Rva);
	}
	for (UINT32 i = 0; i <= UNWIND_CHAIN_LIMIT; ++i)
	{
		CONST UINT32 Rva = FunctionEntry->u.UnwindData;
		if (Rva == 0 || !ImageRvaFits(NtHeaders, Rva, FIELD_OFFSET(IMAGE_FUNCTION_UNWIND_INFO, UnwindCode)))
			return NULL;
		CONST PIMAGE_FUNCTION_UNWIND_INFO Unwind = (PIMAGE_FUNCTION_UNWIND_INFO)(ImageBase + Rva);
		if ((Unwind->Flags & UNW_FLAG_CHAININFO) == 0)
			break;
		CONST UINTN Next = (UINTN)Rva + FIELD_OFFSET(IMAGE_FUNCTION_UNWIND_INFO, UnwindCode) +
			((Unwind->CountOfUnwindCodes + 1) & ~1U) * sizeof(IMAGE_FUNCTION_UNWIND_CODE);
		if (i == UNWIND_CHAIN_LIMIT || !ImageRvaFits(NtHeaders, Next, sizeof(*FunctionEntry)))
			return NULL;
		FunctionEntry = (PIMAGE_RUNTIME_FUNCTION_ENTRY)(ImageBase + Next);
	}
	if (FunctionEntry->BeginAddress >= FunctionEntry->EndAddress ||
		!ImageRvaFits(NtHeaders, FunctionEntry->BeginAddress,
			FunctionEntry->EndAddress - FunctionEntry->BeginAddress))
		return NULL;
	return (UINT8*)ImageBase + FunctionEntry->BeginAddress;
}

// Resource directory offsets are relative to the root directory, never to a child.
STATIC
EFI_STATUS
EFIAPI
FindResourceIdEntry(
	IN CONST UINT8* Root,
	IN UINT32 Size,
	IN UINT32 DirectoryOffset,
	IN UINT16 Id,
	IN BOOLEAN AnyId,
	IN BOOLEAN Directory,
	OUT CONST EFI_IMAGE_RESOURCE_DIRECTORY_ENTRY** Found
	)
{
	*Found = NULL;
	if (DirectoryOffset > Size || sizeof(EFI_IMAGE_RESOURCE_DIRECTORY) > Size - DirectoryOffset)
		return EFI_COMPROMISED_DATA;
	CONST EFI_IMAGE_RESOURCE_DIRECTORY* Header =
		(EFI_IMAGE_RESOURCE_DIRECTORY*)(Root + DirectoryOffset);
	CONST UINT32 Count = (UINT32)Header->NumberOfNamedEntries + Header->NumberOfIdEntries;
	CONST UINTN EntriesOffset = (UINTN)DirectoryOffset + sizeof(*Header);
	if ((UINTN)Count * sizeof(EFI_IMAGE_RESOURCE_DIRECTORY_ENTRY) > Size - EntriesOffset)
		return EFI_COMPROMISED_DATA;
	CONST EFI_IMAGE_RESOURCE_DIRECTORY_ENTRY* Entries =
		(EFI_IMAGE_RESOURCE_DIRECTORY_ENTRY*)(Root + EntriesOffset);
	for (UINT32 i = Header->NumberOfNamedEntries; i < Count; ++i)
	{
		if (!Entries[i].u1.s.NameIsString && (AnyId || Entries[i].u1.Id == Id) &&
			(BOOLEAN)Entries[i].u2.s.DataIsDirectory == Directory)
		{
			*Found = &Entries[i];
			return EFI_SUCCESS;
		}
	}
	return EFI_NOT_FOUND;
}

EFI_STATUS
EFIAPI
FindResourceDataById(
	IN CONST VOID* ImageBase,
	IN UINTN ImageSize,
	IN UINT16 TypeId,
	IN UINT16 NameId,
	IN UINT16 LanguageId OPTIONAL,
	OUT VOID** ResourceData OPTIONAL,
	OUT UINT32* ResourceSize
	)
{
	if (ResourceSize == NULL)
		return EFI_INVALID_PARAMETER;
	if (ResourceData != NULL)
		*ResourceData = NULL;
	*ResourceSize = 0;
	CONST PEFI_IMAGE_NT_HEADERS Headers = RtlpImageNtHeaderEx(ImageBase, ImageSize);
	if (Headers == NULL)
		return EFI_LOAD_ERROR;

	UINT32 Size = 0;
	CONST UINT8* Root = GetImageDirectory(ImageBase, ImageSize,
		EFI_IMAGE_DIRECTORY_ENTRY_RESOURCE, &Size);
	if (Root == NULL)
		return EFI_NOT_FOUND;

	CONST EFI_IMAGE_RESOURCE_DIRECTORY_ENTRY* Entry;
	EFI_STATUS Status = FindResourceIdEntry(Root, Size, 0, TypeId, FALSE, TRUE, &Entry);
	if (EFI_ERROR(Status))
		return Status;
	Status = FindResourceIdEntry(Root, Size, Entry->u2.s.OffsetToDirectory, NameId,
		FALSE, TRUE, &Entry);
	if (EFI_ERROR(Status))
		return Status;
	Status = FindResourceIdEntry(Root, Size, Entry->u2.s.OffsetToDirectory, LanguageId,
		LanguageId == 0, FALSE, &Entry);
	if (EFI_ERROR(Status))
		return Status == EFI_NOT_FOUND ? EFI_INVALID_LANGUAGE : Status;

	CONST UINT32 DataOffset = Entry->u2.OffsetToData;
	if (DataOffset > Size || sizeof(EFI_IMAGE_RESOURCE_DATA_ENTRY) > Size - DataOffset)
		return EFI_COMPROMISED_DATA;
	CONST EFI_IMAGE_RESOURCE_DATA_ENTRY* Data =
		(EFI_IMAGE_RESOURCE_DATA_ENTRY*)(Root + DataOffset);
	if (!ImageRvaFits(Headers, Data->OffsetToData, Data->Size))
		return EFI_COMPROMISED_DATA;
	if (ResourceData != NULL)
		*ResourceData = (UINT8*)ImageBase + Data->OffsetToData;
	*ResourceSize = Data->Size;
	return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
GetPeFileVersionInfo(
	IN CONST VOID* ImageBase,
	IN UINTN ImageSize,
	OUT UINT16* MajorVersion OPTIONAL,
	OUT UINT16* MinorVersion OPTIONAL,
	OUT UINT16* BuildNumber OPTIONAL,
	OUT UINT16* Revision OPTIONAL,
	OUT UINT32* FileFlags OPTIONAL
	)
{
	// Search the PE file's resource directory (if it exists) for a version info entry
	VS_VERSIONINFO *VersionResource;
	UINT32 VersionResourceSize;
	CONST EFI_STATUS Status = FindResourceDataById(ImageBase, ImageSize,
													RT_VERSION,
													VS_VERSION_INFO,
													MAKELANGID(LANG_NEUTRAL, SUBLANG_NEUTRAL),
													(VOID**)&VersionResource,
													&VersionResourceSize);
	if (EFI_ERROR(Status))
	{
		DEBUG((DEBUG_ERROR, "GetPeFileVersionInfo: FindResourceDataById returned %llx\r\n", Status));
		return Status; // Either no resource directory or no version info. Perhaps ASSERT() here as the files we patch should always have them
	}

	if (VersionResourceSize < sizeof(VS_VERSIONINFO) ||
		StrnCmp(VersionResource->Name, L"VS_VERSION_INFO", sizeof(L"VS_VERSION_INFO") / sizeof(CHAR16)) != 0 ||
		VersionResource->FixedFileInfo.dwSignature != 0xFEEF04BD)
	{
		DEBUG((DEBUG_ERROR, "GetPeFileVersionInfo: RESOURCE_VERSION_DATA at 0x%p is not valid\r\n", (VOID*)VersionResource));
		return EFI_NOT_FOUND;
	}

	if (MajorVersion != NULL)
		*MajorVersion = HIWORD(VersionResource->FixedFileInfo.dwFileVersionMS);
	if (MinorVersion != NULL)
		*MinorVersion = LOWORD(VersionResource->FixedFileInfo.dwFileVersionMS);
	if (BuildNumber != NULL)
		*BuildNumber = HIWORD(VersionResource->FixedFileInfo.dwFileVersionLS);
	if (Revision != NULL)
		*Revision = LOWORD(VersionResource->FixedFileInfo.dwFileVersionLS);
	if (FileFlags != NULL)
		*FileFlags = (VersionResource->FixedFileInfo.dwFileFlags & VersionResource->FixedFileInfo.dwFileFlagsMask);

	return EFI_SUCCESS;
}
