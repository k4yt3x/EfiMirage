// Validate PE image boundaries with deliberately malformed mapped-image fixtures.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#undef NULL
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "pe.c"
#pragma GCC diagnostic pop

static unsigned Failures;
#define CHECK(Condition) do { if (!(Condition)) { \
	fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #Condition); ++Failures; \
} } while (0)

BOOLEAN EFIAPI IsFiveLevelPagingEnabled(VOID) { return FALSE; }
UINT64 EFIAPI AsmReadMsr64(UINT32 Msr) { (void)Msr; return 0; }
BOOLEAN EFIAPI CompareGuid(CONST GUID* First, CONST GUID* Second)
{
	return memcmp(First, Second, sizeof(*First)) == 0;
}
INTN EFIAPI CompareMem(CONST VOID* First, CONST VOID* Second, UINTN Length)
{
	return memcmp(First, Second, Length);
}
INTN EFIAPI AsciiStrCmp(CONST CHAR8* First, CONST CHAR8* Second)
{
	return strcmp(First, Second);
}
INTN EFIAPI AsciiStriCmp(CONST CHAR8* First, CONST CHAR8* Second)
{
	while (*First && *Second)
	{
		CHAR8 A = *First++, B = *Second++;
		if (A >= 'A' && A <= 'Z') A += 'a' - 'A';
		if (B >= 'A' && B <= 'Z') B += 'a' - 'A';
		if (A != B) return A - B;
	}
	return *First - *Second;
}
UINTN EFIAPI AsciiStrnLenS(CONST CHAR8* String, UINTN MaxSize)
{
	UINTN i = 0;
	while (i < MaxSize && String[i]) ++i;
	return i;
}
INTN EFIAPI StrnCmp(CONST CHAR16* First, CONST CHAR16* Second, UINTN Length)
{
	for (UINTN i = 0; i < Length; ++i)
	{
		if (First[i] != Second[i]) return First[i] - Second[i];
		if (First[i] == 0) break;
	}
	return 0;
}

#define IMAGE_SIZE 0x4000
static UINT8 Image[IMAGE_SIZE];
static PEFI_IMAGE_NT_HEADERS Headers;
static EFI_IMAGE_RESOURCE_DIRECTORY_ENTRY* LanguageEntry;
static PEFI_IMAGE_EXPORT_DIRECTORY Exports;
static UINT16* ExportOrdinals;
static PIMAGE_IMPORT_DESCRIPTOR Imports;
static PIMAGE_RUNTIME_FUNCTION_ENTRY Function;

static void Setup(void)
{
	memset(Image, 0, sizeof(Image));
	PEFI_IMAGE_DOS_HEADER Dos = (PEFI_IMAGE_DOS_HEADER)Image;
	Dos->e_magic = EFI_IMAGE_DOS_SIGNATURE;
	Dos->e_lfanew = 0x80;
	Headers = (PEFI_IMAGE_NT_HEADERS)(Image + 0x80);
	Headers->Signature = EFI_IMAGE_NT_SIGNATURE;
	Headers->FileHeader.NumberOfSections = 1;
	Headers->FileHeader.SizeOfOptionalHeader = sizeof(EFI_IMAGE_OPTIONAL_HEADER64);
	Headers->OptionalHeader.Magic = EFI_IMAGE_NT_OPTIONAL_HDR64_MAGIC;
	Headers->OptionalHeader.SizeOfImage = IMAGE_SIZE;
	Headers->OptionalHeader.SizeOfHeaders = 0x400;
	Headers->OptionalHeader.NumberOfRvaAndSizes = EFI_IMAGE_NUMBER_OF_DIRECTORY_ENTRIES;
	PEFI_IMAGE_SECTION_HEADER Section = IMAGE_FIRST_SECTION(Headers);
	memcpy(Section->Name, ".rsrc", 5);
	Section->VirtualAddress = 0x1000;
	Section->Misc.VirtualSize = 0x2000;
	Section->SizeOfRawData = 0x2000;

	Headers->OptionalHeader.DataDirectory[EFI_IMAGE_DIRECTORY_ENTRY_EXPORT] =
		(EFI_IMAGE_DATA_DIRECTORY){ 0x1200, 0x200 };
	Exports = (PEFI_IMAGE_EXPORT_DIRECTORY)(Image + 0x1200);
	Exports->NumberOfFunctions = 1;
	Exports->NumberOfNames = 1;
	Exports->AddressOfFunctions = 0x1300;
	Exports->AddressOfNameOrdinals = 0x1340;
	Exports->AddressOfNames = 0x1360;
	*(UINT32*)(Image + 0x1300) = 0x2100;
	ExportOrdinals = (UINT16*)(Image + 0x1340);
	*(UINT32*)(Image + 0x1360) = 0x1380;
	memcpy(Image + 0x1380, "Target", 7);

	Headers->OptionalHeader.DataDirectory[EFI_IMAGE_DIRECTORY_ENTRY_IMPORT] =
		(EFI_IMAGE_DATA_DIRECTORY){ 0x1500, 2 * sizeof(IMAGE_IMPORT_DESCRIPTOR) };
	Imports = (PIMAGE_IMPORT_DESCRIPTOR)(Image + 0x1500);
	Imports[0].u.OriginalFirstThunk = 0;
	Imports[0].FirstThunk = 0x1540;
	Imports[0].Name = 0x1570;
	((PIMAGE_THUNK_DATA64)(Image + 0x1540))->u1.AddressOfData = 0x1580;
	memcpy(Image + 0x1570, "CI.dll", 7);
	memcpy(Image + 0x1582, "CiInitialize", 13);

	Headers->OptionalHeader.DataDirectory[EFI_IMAGE_DIRECTORY_ENTRY_RESOURCE] =
		(EFI_IMAGE_DATA_DIRECTORY){ 0x1800, 0x100 };
	for (UINTN i = 0; i < 3; ++i)
	{
		EFI_IMAGE_RESOURCE_DIRECTORY* Dir = (EFI_IMAGE_RESOURCE_DIRECTORY*)(Image + 0x1800 + i * 0x18);
		Dir->NumberOfIdEntries = 1;
	}
	EFI_IMAGE_RESOURCE_DIRECTORY_ENTRY* Type = (EFI_IMAGE_RESOURCE_DIRECTORY_ENTRY*)(Image + 0x1810);
	Type->u1.Id = RT_VERSION;
	Type->u2.s.DataIsDirectory = 1;
	Type->u2.s.OffsetToDirectory = 0x18;
	EFI_IMAGE_RESOURCE_DIRECTORY_ENTRY* Name = (EFI_IMAGE_RESOURCE_DIRECTORY_ENTRY*)(Image + 0x1828);
	Name->u1.Id = VS_VERSION_INFO;
	Name->u2.s.DataIsDirectory = 1;
	Name->u2.s.OffsetToDirectory = 0x30;
	LanguageEntry = (EFI_IMAGE_RESOURCE_DIRECTORY_ENTRY*)(Image + 0x1840);
	LanguageEntry->u1.Id = MAKELANGID(LANG_NEUTRAL, SUBLANG_NEUTRAL);
	LanguageEntry->u2.OffsetToData = 0x48;
	EFI_IMAGE_RESOURCE_DATA_ENTRY* Data = (EFI_IMAGE_RESOURCE_DATA_ENTRY*)(Image + 0x1848);
	Data->OffsetToData = 0x2000;
	Data->Size = sizeof(VS_VERSIONINFO);
	PVS_VERSIONINFO Version = (PVS_VERSIONINFO)(Image + 0x2000);
	Version->TotalSize = sizeof(VS_VERSIONINFO);
	Version->DataSize = sizeof(VS_FIXEDFILEINFO);
	memcpy(Version->Name, L"VS_VERSION_INFO", sizeof(L"VS_VERSION_INFO"));
	Version->FixedFileInfo.dwSignature = 0xFEEF04BD;
	Version->FixedFileInfo.dwFileVersionLS = (UINT32)(26100 << 16);

	Headers->OptionalHeader.DataDirectory[EFI_IMAGE_DIRECTORY_ENTRY_EXCEPTION] =
		(EFI_IMAGE_DATA_DIRECTORY){ 0x1B00, sizeof(IMAGE_RUNTIME_FUNCTION_ENTRY) };
	Function = (PIMAGE_RUNTIME_FUNCTION_ENTRY)(Image + 0x1B00);
	Function->BeginAddress = 0x2100;
	Function->EndAddress = 0x2180;
	Function->u.UnwindInfoAddress = 0x1C00;
	((PIMAGE_FUNCTION_UNWIND_INFO)(Image + 0x1C00))->Version = 1;
}

static void TestHeaders(void)
{
	Setup();
	CHECK(RtlpImageNtHeaderEx(NULL, 1) == NULL);
	CHECK(RtlpImageNtHeaderEx(Image, 63) == NULL);
	CHECK(RtlpImageNtHeaderEx(Image, IMAGE_SIZE) == Headers);
	Headers->FileHeader.SizeOfOptionalHeader = 1;
	CHECK(RtlpImageNtHeaderEx(Image, IMAGE_SIZE) == NULL);
	Headers->FileHeader.SizeOfOptionalHeader = sizeof(EFI_IMAGE_OPTIONAL_HEADER64);
	Headers->OptionalHeader.NumberOfRvaAndSizes = 100;
	CHECK(RtlpImageNtHeaderEx(Image, IMAGE_SIZE) == NULL);
	Headers->OptionalHeader.NumberOfRvaAndSizes = EFI_IMAGE_NUMBER_OF_DIRECTORY_ENTRIES;
	Headers->OptionalHeader.Magic = 0x1234;
	CHECK(RtlpImageNtHeaderEx(Image, IMAGE_SIZE) == NULL);
	Headers->OptionalHeader.Magic = EFI_IMAGE_NT_OPTIONAL_HDR64_MAGIC;
	Headers->OptionalHeader.SizeOfImage = IMAGE_SIZE + 1;
	CHECK(RtlpImageNtHeaderEx(Image, IMAGE_SIZE) == NULL);
	Headers->OptionalHeader.SizeOfImage = IMAGE_SIZE;
	CHECK(GetInputFileType(Image, 1) == Unknown);
	CHECK(GetInputFileType(NULL, IMAGE_SIZE) == Unknown);
}

static void TestExportsAndImports(void)
{
	Setup();
	CHECK(GetProcedureAddress((UINTN)Image, Headers, "Target") == Image + 0x2100);
	*ExportOrdinals = 3;
	CHECK(GetProcedureAddress((UINTN)Image, Headers, "Target") == NULL);
	*ExportOrdinals = 0;
	Exports->NumberOfNames = 0;
	CHECK(GetProcedureAddress((UINTN)Image, Headers, "Target") == NULL);
	Exports->NumberOfNames = 1;
	Headers->OptionalHeader.DataDirectory[EFI_IMAGE_DIRECTORY_ENTRY_EXPORT].VirtualAddress = 0;
	CHECK(GetProcedureAddress((UINTN)Image, Headers, "Target") == NULL);
	Headers->OptionalHeader.DataDirectory[EFI_IMAGE_DIRECTORY_ENTRY_EXPORT].VirtualAddress = 0x1200;
	VOID* Iat = NULL;
	CHECK(FindIATAddressForImport(Image, Headers, "CI.dll", "CiInitialize", &Iat) == EFI_SUCCESS);
	CHECK(Iat == Image + 0x1540);
	Imports[0].u.OriginalFirstThunk = 0x1540;
	Imports[0].FirstThunk = 0;
	CHECK(FindIATAddressForImport(Image, Headers, "CI.dll", "CiInitialize", &Iat) == EFI_NOT_FOUND);
	CHECK(Iat == NULL);
	Imports[0].FirstThunk = 0x1540;
	Imports[0].Name = IMAGE_SIZE + 1;
	CHECK(FindIATAddressForImport(Image, Headers, "CI.dll", "CiInitialize", &Iat) == EFI_NOT_FOUND);
}

static void TestResourcesAndUnwind(void)
{
	Setup();
	VOID* Resource = NULL;
	UINT32 Size = 0;
	CHECK(FindResourceDataById(Image, IMAGE_SIZE, RT_VERSION, VS_VERSION_INFO, 0,
		&Resource, &Size) == EFI_SUCCESS);
	CHECK(Resource == Image + 0x2000 && Size == sizeof(VS_VERSIONINFO));
	UINT16 Build = 0;
	CHECK(GetPeFileVersionInfo(Image, IMAGE_SIZE, NULL, NULL, &Build, NULL, NULL) == EFI_SUCCESS);
	CHECK(Build == 26100);
	LanguageEntry->u2.s.DataIsDirectory = 1;
	CHECK(FindResourceDataById(Image, IMAGE_SIZE, RT_VERSION, VS_VERSION_INFO, 0,
		&Resource, &Size) == EFI_INVALID_LANGUAGE);
	CHECK(Resource == NULL && Size == 0);
	LanguageEntry->u2.s.DataIsDirectory = 0;
	LanguageEntry->u2.OffsetToData = 0x7FFFFFFF;
	CHECK(FindResourceDataById(Image, IMAGE_SIZE, RT_VERSION, VS_VERSION_INFO, 0,
		&Resource, &Size) == EFI_COMPROMISED_DATA);

	CHECK(FindFunctionStart(Image, Headers, Image + 0x2100) == Image + 0x2100);
	CHECK(FindFunctionStart(Image, Headers, Image - 1) == NULL);
	Function->u.UnwindData = 0x1B01; // points to itself as an indirect entry
	CHECK(FindFunctionStart(Image, Headers, Image + 0x2100) == NULL);
}

static void TestMappedWindowsImage(CONST CHAR8* Path)
{
	FILE* File = fopen(Path, "rb");
	if (File == NULL) { perror(Path); ++Failures; return; }
	fseek(File, 0, SEEK_END);
	long FileSize = ftell(File);
	rewind(File);
	if (FileSize < 0x400 || FileSize > 64 * 1024 * 1024) { ++Failures; fclose(File); return; }
	UINT8* Raw = malloc(FileSize);
	if (Raw == NULL || fread(Raw, 1, FileSize, File) != (size_t)FileSize)
	{
		perror("read image"); ++Failures; free(Raw); fclose(File); return;
	}
	fclose(File);
	CONST UINT32 NtOffset = ((PEFI_IMAGE_DOS_HEADER)Raw)->e_lfanew;
	if (NtOffset > FileSize - sizeof(EFI_IMAGE_NT_HEADERS)) { ++Failures; free(Raw); return; }
	CONST PEFI_IMAGE_NT_HEADERS RawHeader = (PEFI_IMAGE_NT_HEADERS)(Raw + NtOffset);
	CONST UINTN ImageSize = HEADER_FIELD(RawHeader, SizeOfImage);
	CONST UINTN HeadersSize = HEADER_FIELD(RawHeader, SizeOfHeaders);
	if (ImageSize > 64 * 1024 * 1024 || HeadersSize > (UINTN)FileSize || HeadersSize > ImageSize)
	{
		++Failures; free(Raw); return;
	}
	CONST UINTN SectionOffset = NtOffset + FIELD_OFFSET(EFI_IMAGE_NT_HEADERS, OptionalHeader) +
		RawHeader->FileHeader.SizeOfOptionalHeader;
	if (SectionOffset + (UINTN)RawHeader->FileHeader.NumberOfSections * sizeof(EFI_IMAGE_SECTION_HEADER) > (UINTN)FileSize)
	{
		++Failures; free(Raw); return;
	}
	UINT8* Mapped = calloc(ImageSize, 1);
	if (Mapped == NULL) { ++Failures; free(Raw); return; }
	memcpy(Mapped, Raw, HeadersSize);
	CONST PEFI_IMAGE_SECTION_HEADER Sections = IMAGE_FIRST_SECTION(RawHeader);
	for (UINT16 i = 0; i < RawHeader->FileHeader.NumberOfSections; ++i)
	{
		CONST UINT32 Source = Sections[i].PointerToRawData;
		CONST UINT32 Target = Sections[i].VirtualAddress;
		CONST UINT32 Size = Sections[i].SizeOfRawData;
		if (Source > FileSize || Size > FileSize - Source || Target > ImageSize || Size > ImageSize - Target)
		{
			++Failures; free(Mapped); free(Raw); return;
		}
		memcpy(Mapped + Target, Raw + Source, Size);
	}
	CONST PEFI_IMAGE_NT_HEADERS Header = RtlpImageNtHeaderEx(Mapped, ImageSize);
	CHECK(Header != NULL);
	if (Header != NULL)
	{
		UINT16 Build = 0;
		CHECK(GetPeFileVersionInfo(Mapped, ImageSize, NULL, NULL, &Build, NULL, NULL) == EFI_SUCCESS);
		CHECK(Build >= 6001);
		CONST INPUT_FILETYPE Type = GetInputFileType(Mapped, ImageSize);
		if (strstr(Path, "ntoskrnl") != NULL) CHECK(Type == Ntoskrnl);
		if (strstr(Path, "winload") != NULL) CHECK(Type == WinloadEfi);
		if (strstr(Path, "bootmgfw") != NULL) CHECK(Type == BootmgfwEfi);
	}
	free(Mapped);
	free(Raw);
}

int main(int argc, char** argv)
{
	TestHeaders();
	TestExportsAndImports();
	TestResourcesAndUnwind();
	for (int i = 1; i < argc; ++i)
		TestMappedWindowsImage(argv[i]);
	return Failures ? 1 : 0;
}
