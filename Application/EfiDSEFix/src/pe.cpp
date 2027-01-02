#include "EfiDSEFix.h"
#include <ntstatus.h>

#define IMAGE32(NtHeaders) ((NtHeaders)->OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC)
#define IMAGE64(NtHeaders) ((NtHeaders)->OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC)

#define HEADER_FIELD(NtHeaders, Field) (IMAGE64(NtHeaders) \
	? ((PIMAGE_NT_HEADERS64)(NtHeaders))->OptionalHeader.Field \
	: ((PIMAGE_NT_HEADERS32)(NtHeaders))->OptionalHeader.Field)

static
NTSTATUS
RtlOpenFile(
	_Out_ PHANDLE FileHandle,
	_In_ PCWCHAR Filename
	)
{
	*FileHandle = nullptr;

	UNICODE_STRING NtPath;
	RTL_RELATIVE_NAME_U RelativeName;
	NTSTATUS Status = RtlDosPathNameToRelativeNtPathName_U_WithStatus(const_cast<PWCHAR>(Filename),
																	&NtPath,
																	nullptr,
																	&RelativeName);
	if (!NT_SUCCESS(Status))
		return Status;

	const BOOLEAN PathIsRelative = RelativeName.RelativeName.Length > 0;
	OBJECT_ATTRIBUTES ObjectAttributes;
	IO_STATUS_BLOCK IoStatusBlock;
	InitializeObjectAttributes(&ObjectAttributes,
								PathIsRelative ? &RelativeName.RelativeName : &NtPath,
								OBJ_CASE_INSENSITIVE,
								PathIsRelative ? RelativeName.ContainingDirectory : nullptr,
								nullptr);
	Status = NtCreateFile(FileHandle,
						FILE_GENERIC_READ | SYNCHRONIZE,
						&ObjectAttributes,
						&IoStatusBlock,
						nullptr,
						FILE_ATTRIBUTE_NORMAL,
						FILE_SHARE_READ,
						FILE_OPEN,
						FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT,
						nullptr,
						0);

	RtlFreeHeap(RtlProcessHeap(), 0, NtPath.Buffer);
	RtlReleaseRelativeName(&RelativeName);

	return Status;
}

NTSTATUS
MapFileSectionView(
	_In_ PCWCHAR Filename,
	_Out_ PVOID *ImageBase,
	_Out_ PSIZE_T ViewSize
	)
{
	*ImageBase = nullptr;
	*ViewSize = 0;

	// Open the file
	HANDLE FileHandle;
	NTSTATUS Status = RtlOpenFile(&FileHandle, Filename);
	if (!NT_SUCCESS(Status))
	{
		Printf(L"NtCreateFile: 0x%08X\n", Status);
		return Status;
	}

	// Obtain a section handle
	HANDLE SectionHandle;
	Status = NtCreateSection(&SectionHandle,
							STANDARD_RIGHTS_REQUIRED | SECTION_MAP_READ,
							nullptr,
							nullptr,
							PAGE_READONLY,
							SEC_IMAGE,
							FileHandle);
	if (!NT_SUCCESS(Status))
	{
		Printf(L"NtCreateSection: 0x%08X\n", Status);
		NtClose(FileHandle);
		return Status;
	}

	// Map a read only section view
	Status = NtMapViewOfSection(SectionHandle,
								NtCurrentProcess,
								ImageBase,
								0,
								0,
								nullptr,
								ViewSize,
								ViewUnmap,
								0,
								PAGE_READONLY);
	
	if (Status == STATUS_IMAGE_NOT_AT_BASE)
		Status = STATUS_SUCCESS;
	if (!NT_SUCCESS(Status))
		Printf(L"NtMapViewOfSection: 0x%08X\n", Status);

	NtClose(SectionHandle);
	NtClose(FileHandle);

	return Status;
}

static
BOOLEAN
MappedRange(
    _In_ SIZE_T Size,
    _In_ SIZE_T Offset,
    _In_ SIZE_T Length
    )
{
    return Offset <= Size && Length <= Size - Offset;
}

PIMAGE_NT_HEADERS
GetValidatedNtHeaders(
    _In_ PVOID ImageBase,
    _In_ SIZE_T ViewSize
    )
{
    if (ImageBase == nullptr || !MappedRange(ViewSize, 0, sizeof(IMAGE_DOS_HEADER)))
        return nullptr;
    const PUCHAR Base = static_cast<PUCHAR>(ImageBase);
    const PIMAGE_DOS_HEADER Dos = reinterpret_cast<PIMAGE_DOS_HEADER>(Base);
    if (Dos->e_magic != IMAGE_DOS_SIGNATURE || Dos->e_lfanew < 0)
        return nullptr;
    const SIZE_T Offset = static_cast<SIZE_T>(Dos->e_lfanew);
    if (!MappedRange(ViewSize, Offset, sizeof(IMAGE_NT_HEADERS64)))
        return nullptr;
    const PIMAGE_NT_HEADERS Nt = reinterpret_cast<PIMAGE_NT_HEADERS>(Base + Offset);
    if (Nt->Signature != IMAGE_NT_SIGNATURE ||
        Nt->FileHeader.SizeOfOptionalHeader < sizeof(IMAGE_OPTIONAL_HEADER64) ||
        Nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
        Nt->OptionalHeader.SizeOfImage > ViewSize ||
        Nt->OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_EXPORT)
        return nullptr;
    const SIZE_T SectionOffset = Offset + offsetof(IMAGE_NT_HEADERS64, OptionalHeader) + Nt->FileHeader.SizeOfOptionalHeader;
    if (!MappedRange(ViewSize, SectionOffset,
        static_cast<SIZE_T>(Nt->FileHeader.NumberOfSections) * sizeof(IMAGE_SECTION_HEADER)))
        return nullptr;
    return Nt;
}

BOOLEAN
AddressIsInSection(
    _In_ PUCHAR ImageBase,
    _In_ PUCHAR Address,
    _In_ PIMAGE_NT_HEADERS NtHeaders,
    _In_ PCCH SectionName
    )
{
    const ULONG_PTR Base = reinterpret_cast<ULONG_PTR>(ImageBase);
    const ULONG_PTR Target = reinterpret_cast<ULONG_PTR>(Address);
    if (Target < Base || Target - Base >= NtHeaders->OptionalHeader.SizeOfImage)
        return FALSE;
    const ULONG Rva = static_cast<ULONG>(Target - Base);
    const PIMAGE_SECTION_HEADER Sections = IMAGE_FIRST_SECTION(NtHeaders);
    for (USHORT i = 0; i < NtHeaders->FileHeader.NumberOfSections; ++i)
    {
        const PIMAGE_SECTION_HEADER Section = &Sections[i];
        if (Rva >= Section->VirtualAddress &&
            Rva - Section->VirtualAddress < Section->Misc.VirtualSize &&
            strncmp(reinterpret_cast<PCCH>(Section->Name), SectionName, IMAGE_SIZEOF_SHORT_NAME) == 0)
            return TRUE;
    }
    return FALSE;
}

PVOID
GetProcedureAddress(
    _In_ ULONG_PTR DllBase,
    _In_ SIZE_T ViewSize,
    _In_ PCCH RoutineName
    )
{
    if (RoutineName == nullptr)
        return nullptr;
    const PIMAGE_NT_HEADERS Nt = GetValidatedNtHeaders(reinterpret_cast<PVOID>(DllBase), ViewSize);
    if (Nt == nullptr)
        return nullptr;
    const ULONG ImageSize = Nt->OptionalHeader.SizeOfImage;
    const IMAGE_DATA_DIRECTORY Dir = Nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (Dir.VirtualAddress == 0 || Dir.Size == 0 ||
        !MappedRange(ImageSize, Dir.VirtualAddress, Dir.Size) ||
        !MappedRange(ImageSize, Dir.VirtualAddress, sizeof(IMAGE_EXPORT_DIRECTORY)))
        return nullptr;
    const PIMAGE_EXPORT_DIRECTORY Exports = reinterpret_cast<PIMAGE_EXPORT_DIRECTORY>(DllBase + Dir.VirtualAddress);
    if (!MappedRange(ImageSize, Exports->AddressOfFunctions,
        static_cast<SIZE_T>(Exports->NumberOfFunctions) * sizeof(ULONG)) ||
        !MappedRange(ImageSize, Exports->AddressOfNames,
        static_cast<SIZE_T>(Exports->NumberOfNames) * sizeof(ULONG)) ||
        !MappedRange(ImageSize, Exports->AddressOfNameOrdinals,
        static_cast<SIZE_T>(Exports->NumberOfNames) * sizeof(USHORT)))
        return nullptr;
    const PULONG Functions = reinterpret_cast<PULONG>(DllBase + Exports->AddressOfFunctions);
    const PULONG Names = reinterpret_cast<PULONG>(DllBase + Exports->AddressOfNames);
    const PUSHORT Ordinals = reinterpret_cast<PUSHORT>(DllBase + Exports->AddressOfNameOrdinals);
    for (ULONG i = 0; i < Exports->NumberOfNames; ++i)
    {
        const ULONG NameRva = Names[i];
        if (NameRva >= ImageSize ||
            memchr(reinterpret_cast<PCCH>(DllBase + NameRva), 0, ImageSize - NameRva) == nullptr)
            return nullptr;
        if (strcmp(RoutineName, reinterpret_cast<PCCH>(DllBase + NameRva)) != 0)
            continue;
        if (Ordinals[i] >= Exports->NumberOfFunctions)
            return nullptr;
        const ULONG FunctionRva = Functions[Ordinals[i]];
        if (FunctionRva == 0 || FunctionRva >= ImageSize ||
            (FunctionRva >= Dir.VirtualAddress && FunctionRva - Dir.VirtualAddress < Dir.Size))
            return nullptr;
        return reinterpret_cast<PVOID>(DllBase + FunctionRva);
    }
    return nullptr;
}
