// Host-side regression for the kernel's VBS and DMA query patch sites.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#undef NULL
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#include "PatchNtoskrnl.c"
#pragma GCC diagnostic pop

static unsigned Failures;
static UINT8* MockFunctionStart;
static UINTN MockFunctionLength;
static UINT8* MockQueryStart;
static UINTN MockQueryLength;
static UINT8* MockHypervisorStart;
static UINTN MockHypervisorLength;
static UINT8* MockDmaStart;
static UINTN MockDmaLength;
EFIMIRAGE_CONFIGURATION_DATA gDriverConfig = { .FakeVbs = 1 };
#define CHECK(Condition) do { if (!(Condition)) { \
	fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #Condition); ++Failures; \
} } while (0)

t_BlStatusPrint gBlStatusPrint;
static NTSTATUS EFIAPI QuietPrint(CONST CHAR16* Format, ...) { (void)Format; return 0; }
VOID EFIAPI AppendKernelPatchMessage(CONST CHAR16* Format, ...) { (void)Format; }
VOID* EFIAPI CopyMem(VOID* To, CONST VOID* From, UINTN Count) { return memcpy(To, From, Count); }
INTN EFIAPI CompareMem(CONST VOID* First, CONST VOID* Second, UINTN Count)
{
	return memcmp(First, Second, Count);
}
INTN EFIAPI AsciiStrCmp(CONST CHAR8* First, CONST CHAR8* Second)
{
	return strcmp(First, Second);
}
UINT8* EFIAPI FindFunctionStart(CONST UINT8* Base, PEFI_IMAGE_NT_HEADERS Headers,
	CONST UINT8* Address)
{
	(void)Base;
	(void)Headers;
	if (MockFunctionStart != NULL && Address >= MockFunctionStart &&
		Address < MockFunctionStart + MockFunctionLength)
		return MockFunctionStart;
	if (MockQueryStart != NULL && Address >= MockQueryStart &&
		Address < MockQueryStart + MockQueryLength)
		return MockQueryStart;
	if (MockHypervisorStart != NULL && Address >= MockHypervisorStart &&
		Address < MockHypervisorStart + MockHypervisorLength)
		return MockHypervisorStart;
	if (MockDmaStart != NULL && Address >= MockDmaStart &&
		Address < MockDmaStart + MockDmaLength)
		return MockDmaStart;
	return NULL;
}
VOID* EFIAPI CopyWpMem(VOID* To, CONST VOID* From, UINTN Count)
{
	return memcpy(To, From, Count);
}
EFI_STATUS EFIAPI FindPattern(CONST UINT8* Pattern, UINT8 Wildcard, UINT32 Length,
	CONST VOID* Base, UINT32 Size, VOID** Found)
{
	*Found = NULL;
	if (Size < Length)
		return EFI_NOT_FOUND;
	for (UINT32 i = 0; i <= Size - Length; ++i)
	{
		UINT32 j = 0;
		while (j < Length && (Pattern[j] == Wildcard || Pattern[j] == ((CONST UINT8*)Base)[i + j]))
			++j;
		if (j == Length)
		{
			*Found = (UINT8*)Base + i;
			return EFI_SUCCESS;
		}
	}
	return EFI_NOT_FOUND;
}

EFI_STATUS EFIAPI FindUniquePattern(CONST UINT8* Pattern, UINT8 Wildcard, UINT32 Length,
	CONST VOID* Base, UINT32 Size, VOID** Found)
{
	EFI_STATUS Status = FindPattern(Pattern, Wildcard, Length, Base, Size, Found);
	if (EFI_ERROR(Status)) return Status;
	UINT32 Offset = (UINT32)((UINT8*)*Found - (CONST UINT8*)Base) + 1;
	VOID* Duplicate = NULL;
	Status = FindPattern(Pattern, Wildcard, Length, (CONST UINT8*)Base + Offset,
		Size - Offset, &Duplicate);
	if (Status == EFI_SUCCESS) { *Found = NULL; return EFI_UNSUPPORTED; }
	return Status == EFI_NOT_FOUND ? EFI_SUCCESS : Status;
}

static INT32 Relative(CONST UINT8* Instruction)
{
	INT32 Displacement;
	memcpy(&Displacement, Instruction + 1, sizeof(Displacement));
	return Displacement;
}

static VOID TestVbs(CONST UINT8* Base, PEFI_IMAGE_SECTION_HEADER PageSection,
	UINT8* CaseStart, UINT8* Tail, UINT8 Mode)
{
	UINT8 Before[35];
	memcpy(Before, CaseStart, sizeof(Before));
	UINT8 *CaseFound = NULL, *Success = NULL, *TailFound = NULL;
	CONST EFI_STATUS Status = FindIsolatedUserModeInformationPatch(Base, PageSection,
		&CaseFound, &Success, &TailFound);
	CHECK(Status == EFI_SUCCESS);
	if (EFI_ERROR(Status))
		return;
	CHECK(CaseFound == CaseStart && TailFound == Tail &&
		Success == CaseStart + 14 + (INT8)Before[13]);
	ApplyIsolatedUserModeInformationPatch(Base, Success, TailFound, Mode);
	CHECK(memcmp(Before, CaseStart, sizeof(Before)) == 0);
	CHECK(Success[0] == 0xB8);
	UINT32 Value;
	memcpy(&Value, Success + 1, sizeof(Value));
	CHECK(Value == (Mode == 2 ? 0x11033 : 0x11037));
	CHECK(memcmp(Success + 5, "\x48\x89\x07\x33\xC0\x48\x89\x47\x08\xE9", 10) == 0);
	CHECK(Success + sizeof(IsolatedUserModeStub) + Relative(Success + 14) == Tail + 12);
	CHECK(memcmp(Tail + 8, "\xF3\x0F\x7F\x07\xE9", 5) == 0);
}

static VOID TestDma(CONST UINT8* Base, PEFI_IMAGE_NT_HEADERS Headers,
	PEFI_IMAGE_SECTION_HEADER PageSection, UINT8* CopyCall, UINT8* GuardByte,
	UINT8* Cave, UINT8* Memcpy)
{
	CONST EFI_STATUS Status = FakeDmaProtectionAvailable(Base, Headers, PageSection);
	CHECK(Status == EFI_SUCCESS);
	if (EFI_ERROR(Status))
		return;
	CHECK(CopyCall[0] == 0xE8);
	CHECK(CopyCall + 5 + Relative(CopyCall) == Cave);
	CHECK(memcmp(Cave, "\xC6\x02\x01\xE9", 4) == 0);
	CHECK(Cave + sizeof(DmaStub) + Relative(Cave + 3) == Memcpy);
	CHECK(memcmp(GuardByte, "\xB0\x01\x90\x90\x90\x90\x90\x88\x07", 9) == 0);
}

typedef struct {
	EFI_IMAGE_NT_HEADERS Headers;
	EFI_IMAGE_SECTION_HEADER Page;
} IMAGE_HEADERS;

static IMAGE_HEADERS HeadersForPage(UINT32 Address, UINT32 Size)
{
	IMAGE_HEADERS Header = { 0 };
	Header.Headers.FileHeader.NumberOfSections = 1;
	Header.Headers.FileHeader.SizeOfOptionalHeader = sizeof(Header.Headers.OptionalHeader);
	Header.Headers.OptionalHeader.Magic = EFI_IMAGE_NT_OPTIONAL_HDR64_MAGIC;
	Header.Headers.OptionalHeader.SizeOfImage = Address + Size;
	memcpy(Header.Page.Name, "PAGE", 4);
	Header.Page.VirtualAddress = Address;
	Header.Page.SizeOfRawData = Size;
	return Header;
}

static VOID TestVbsAllOrNothing(void)
{
	UINT8* Image = mmap(NULL, 0x3000, PROT_READ | PROT_WRITE,
		MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (Image == MAP_FAILED) { perror("mmap"); ++Failures; return; }
	memset(Image, 0x90, 0x3000);
	IMAGE_HEADERS Header = HeadersForPage(0x100, 0x1800);
	UINT8* Case = Image + 0x200;
	UINT8* Tail = Case + 0x163;
	UINT8* Hv = Image + 0x800;
	UINT8* Ci = Image + 0xA00;
	memcpy(Case, SigIsolatedUserModeQueryCase, sizeof(SigIsolatedUserModeQueryCase));
	Case[13] = 0x1A;
	memcpy(Tail, SigIsolatedUserModeQueryTail, sizeof(SigIsolatedUserModeQueryTail));
	memcpy(Hv, SigHypervisorInformationVbsByte, sizeof(SigHypervisorInformationVbsByte));
	memcpy(Ci, SigSeCodeIntegrityQueryInformation, sizeof(SigSeCodeIntegrityQueryInformation));
	MockFunctionStart = Ci;
	MockFunctionLength = 60;
	MockQueryStart = Image + 0x180;
	MockQueryLength = 0x300;
	MockHypervisorStart = Image + 0x7F0;
	MockHypervisorLength = 0x80;
	UINT8* QueryCall = Image + 0x1A0;
	*QueryCall = 0xE8;
	CONST INT32 CallRel = (INT32)(MockHypervisorStart - (QueryCall + 5));
	memcpy(QueryCall + 1, &CallRel, sizeof(CallRel));
	gVbsQueryPatched = FALSE;
	Hv[0] = 0x90;
	CHECK(FakeVbsQuerySet(Image, &Header.Headers, &Header.Page, 1) == EFI_NOT_FOUND);
	CHECK(Case[0x28] == 0x90 && Ci[0] == SigSeCodeIntegrityQueryInformation[0]);
	Hv[0] = SigHypervisorInformationVbsByte[0];
	UINT8* Duplicate = Image + 0xC00;
	memcpy(Duplicate, SigHypervisorInformationVbsByte, sizeof(SigHypervisorInformationVbsByte));
	CHECK(FakeVbsQuerySet(Image, &Header.Headers, &Header.Page, 1) == EFI_UNSUPPORTED);
	CHECK(Case[0x28] == 0x90 && Ci[0] == SigSeCodeIntegrityQueryInformation[0]);
	memset(Duplicate, 0x90, sizeof(SigHypervisorInformationVbsByte));
	MockHypervisorStart = Image + 0x7E0;
	CHECK(FakeVbsQuerySet(Image, &Header.Headers, &Header.Page, 1) == EFI_UNSUPPORTED);
	CHECK(Case[0x28] == 0x90 && Hv[0] == SigHypervisorInformationVbsByte[0] &&
		Ci[0] == SigSeCodeIntegrityQueryInformation[0] && !gVbsQueryPatched);
	MockHypervisorStart = Image + 0x7F0;
	CHECK(FakeVbsQuerySet(Image, &Header.Headers, &Header.Page, 1) == EFI_SUCCESS);
	CHECK(Case[0x28] == 0xB8 && Hv[0] == 0xC6 && Ci[0] == 0x83 && gVbsQueryPatched);
	MockFunctionStart = MockQueryStart = MockHypervisorStart = NULL;
	CHECK(munmap(Image, 0x3000) == 0);
}

static VOID TestOverlappingVbsSite(void)
{
	UINT8* Image = mmap(NULL, 0x3000, PROT_READ | PROT_WRITE,
		MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (Image == MAP_FAILED) { perror("mmap"); ++Failures; return; }
	memset(Image, 0x90, 0x3000);
	IMAGE_HEADERS Header = HeadersForPage(0x100, 0x1800);
	UINT8* Case = Image + 0x200;
	UINT8* Success = Case + 0x28;
	UINT8* Tail = Case + 0x163;
	UINT8* Ci = Image + 0xA00;
	memcpy(Case, SigIsolatedUserModeQueryCase, sizeof(SigIsolatedUserModeQueryCase));
	Case[13] = 0x1A;
	memcpy(Tail, SigIsolatedUserModeQueryTail, sizeof(SigIsolatedUserModeQueryTail));
	memcpy(Success, SigHypervisorInformationVbsByte, sizeof(SigHypervisorInformationVbsByte));
	memcpy(Ci, SigSeCodeIntegrityQueryInformation, sizeof(SigSeCodeIntegrityQueryInformation));
	MockFunctionStart = Ci;
	MockFunctionLength = 60;
	MockQueryStart = Image + 0x180;
	MockQueryLength = 0x300;
	gVbsQueryPatched = FALSE;
	CHECK(FakeVbsQuerySet(Image, &Header.Headers, &Header.Page, 1) == EFI_UNSUPPORTED);
	CHECK(Success[0] == SigHypervisorInformationVbsByte[0] &&
		Ci[0] == SigSeCodeIntegrityQueryInformation[0] && !gVbsQueryPatched);
	MockFunctionStart = MockQueryStart = NULL;
	CHECK(munmap(Image, 0x3000) == 0);
}

static VOID TestCiQuery(void)
{
	UINT8* Image = mmap(NULL, 0x3000, PROT_READ | PROT_WRITE,
		MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (Image == MAP_FAILED) { perror("mmap"); ++Failures; return; }
	memset(Image, 0x90, 0x3000);
	IMAGE_HEADERS Header = HeadersForPage(0x100, 0x1800);
	UINT8* CiQuery = Image + 0x700;
	memcpy(CiQuery, SigSeCodeIntegrityQueryInformation, sizeof(SigSeCodeIntegrityQueryInformation));
	MockFunctionStart = CiQuery;
	MockFunctionLength = 60;
	gDriverConfig.FakeVbs = 1;
	UINT8* Site = NULL;
	CHECK(FindSeCodeIntegrityQueryInformationPatch(Image, &Header.Headers, &Header.Page, &Site) == EFI_SUCCESS);
	CHECK(Site == CiQuery && CiQuery[0] == SigSeCodeIntegrityQueryInformation[0]);
	CONST UINT32 RequestedOptions = SECI_OPTIONS_BASE | SECI_OPTIONS_HVCI_STRICT;
	if (Site != NULL)
		ApplySeCodeIntegrityQueryInformationPatch(Image, Site, RequestedOptions);
	CHECK(memcmp(CiQuery, SeCodeIntegrityQueryInformationPatchTemplate, 27) == 0);
	UINT32 Options = 0;
	memcpy(&Options, CiQuery + SECI_OPTIONS_IMMEDIATE_OFFSET, sizeof(Options));
	CHECK(Options == (SECI_OPTIONS_BASE | SECI_OPTIONS_HVCI_STRICT));

	if (mprotect(Image, 0x3000, PROT_READ | PROT_EXEC) != 0)
	{
		perror("mprotect");
		++Failures;
	}
	else
	{
		typedef INT32 (__attribute__((ms_abi)) *QUERY)(UINT32*, UINT32, UINT32*);
		QUERY Query = (QUERY)CiQuery;
		UINT32 Returned = 0;
		UINT32 Data[4] = { 8, 0x12345678, 0xAAAAAAAA, 0xBBBBBBBB };
		CHECK(Query(Data, 8, &Returned) == 0);
		CHECK(Returned == 8 && Data[1] == Options && Data[2] == 0xAAAAAAAA);
		Data[1] = 0x12345678;
		CHECK(Query(Data, 8, NULL) == 0 && Data[1] == Options);
		for (UINT32 Size = 0; Size <= 16; Size += 4)
		{
			if (Size == 8) continue;
			Data[1] = 0x12345678;
			Returned = 0;
			CHECK(Query(Data, Size, &Returned) == (INT32)0xC0000004);
			CHECK(Returned == 8 && Data[1] == 0x12345678);
		}
		Data[0] = 4;
		Data[1] = 0x12345678;
		CHECK(Query(Data, 8, NULL) == (INT32)0xC0000004 && Data[1] == 0x12345678);
	}
	MockFunctionStart = NULL;
	CHECK(munmap(Image, 0x3000) == 0);
}

static VOID Synthetic(UINT8 Layout, BOOLEAN DamagedTail, BOOLEAN DamagedGuard, BOOLEAN InvalidBranch)
{
	UINT8* Image = mmap(NULL, 0x3000, PROT_READ | PROT_WRITE,
		MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (Image == MAP_FAILED) { perror("mmap"); ++Failures; return; }
	memset(Image, 0x90, 0x3000);
	IMAGE_HEADERS Header = HeadersForPage(0x100, 0x1800);
	UINT8* Case = Image + 0x200;
	UINT8* Tail = Case + 0x163;
	UINT8* CopyCall = Image + 0xB00;
	UINT8* Cave = Image + 0xB80;
	UINT8* GuardByte = Image + 0x900;
	UINT8* Memcpy = Image + 0xC00;
	MockQueryStart = Image + 0x180;
	MockQueryLength = 0x800;
	MockDmaStart = Image + 0xAF0;
	MockDmaLength = 0x100;
	// Captured A5 case from two Windows 11 query layouts; only the length-local offset differs.
	CONST UINT8 CaseBytes[] = { 0xC7, 0x44, 0x24, 0x34, 0x10, 0, 0, 0,
		0x41, 0x83, 0xFE, 0x10, 0x74, 0x1A, 0x4D, 0x85, 0xFF,
		0x0F, 0x84, 0, 0, 0, 0, 0x41, 0xC7, 0x07, 0x10, 0, 0, 0,
		0xE9, 0, 0, 0, 0 };
	memcpy(Case, CaseBytes, sizeof(CaseBytes));
	Case[3] = Layout == 1 ? 0x44 : 0x34;
	if (InvalidBranch) Case[13] = 0xFF;
	CONST UINT8 TailBytes[] = { 0x0F, 0x28, 0x84, 0x24, 0xE0, 0x01, 0, 0,
		0xF3, 0x0F, 0x7F, 0x07, 0xE9, 0, 0, 0, 0 };
	memcpy(Tail, TailBytes, sizeof(TailBytes));
	Tail[4] = Layout == 1 ? 0 : 0xE0;
	Tail[5] = Layout == 1 ? 6 : 1;
	if (DamagedTail)
		Tail[10] = 0x90;
	CONST UINT8 CopyBytes[] = { 0xE8, 0, 0, 0, 0, 0xEB, 0x0B, 0x8B, 0xD8,
		0x48, 0x8B, 0x74, 0x24, 0x28 };
	memcpy(CopyCall, CopyBytes, sizeof(CopyBytes));
	INT32 Disp = (INT32)(Memcpy - (CopyCall + 5));
	memcpy(CopyCall + 1, &Disp, sizeof(Disp));
	memset(Cave, 0xCC, sizeof(DmaStub));
	CONST UINT8 GuardBytes[] = { 0x8A, 0x84, 0x24, 0xE0, 0x01, 0, 0,
		0x88, 0x07, 0xE9, 0, 0, 0, 0 };
	memcpy(GuardByte, GuardBytes, sizeof(GuardBytes));
	GuardByte[3] = Layout == 1 ? 0 : 0xE0;
	GuardByte[4] = Layout == 1 ? 6 : 1;
	if (DamagedGuard)
		GuardByte[8] = 0x90;
	UINT8* Success = Case + 0x28;
	UINT8 Unpatched[sizeof(IsolatedUserModeStub)];
	memcpy(Unpatched, Success, sizeof(Unpatched));
	if (DamagedTail || InvalidBranch)
	{
		UINT8 *CaseFound = NULL, *SuccessFound = NULL, *TailFound = NULL;
		CHECK(FindIsolatedUserModeInformationPatch(Image, &Header.Page,
			&CaseFound, &SuccessFound, &TailFound) ==
			(InvalidBranch ? EFI_UNSUPPORTED : EFI_NOT_FOUND));
		CHECK(memcmp(Unpatched, Success, sizeof(Unpatched)) == 0);
	}
	else
	{
		TestVbs(Image, &Header.Page, Case, Tail, 1);
		TestVbs(Image, &Header.Page, Case, Tail, 2);
	}
	if (DamagedGuard)
	{
		UINT8 Original[sizeof(CopyBytes)];
		memcpy(Original, CopyCall, sizeof(Original));
		CHECK(FakeDmaProtectionAvailable(Image, &Header.Headers, &Header.Page) == EFI_NOT_FOUND);
		CHECK(memcmp(CopyCall, Original, sizeof(Original)) == 0);
		CHECK(Cave[0] == 0xCC);
	}
	else
	{
		INT32 InvalidTarget = INT32_MAX;
		memcpy(CopyCall + 1, &InvalidTarget, sizeof(InvalidTarget));
		CHECK(FakeDmaProtectionAvailable(Image, &Header.Headers, &Header.Page) == EFI_UNSUPPORTED);
		CHECK(memcmp(CopyCall + 1, &InvalidTarget, sizeof(InvalidTarget)) == 0);
		CHECK(Cave[0] == 0xCC && GuardByte[0] == GuardBytes[0]);
		memcpy(CopyCall + 1, &Disp, sizeof(Disp));
		MockQueryLength = 0x300;
		CHECK(FakeDmaProtectionAvailable(Image, &Header.Headers, &Header.Page) == EFI_UNSUPPORTED);
		CHECK(Cave[0] == 0xCC && GuardByte[0] == GuardBytes[0]);
		MockQueryLength = 0x800;
		TestDma(Image, &Header.Headers, &Header.Page, CopyCall, GuardByte, Cave, Memcpy);
	}
	if (!DamagedTail && !InvalidBranch && Success[0] == 0xB8)
	{
		Tail[12] = 0xC3; // kernel-only handler cannot execute in the host fixture
		if (mprotect(Image, 0x3000, PROT_READ | PROT_EXEC) != 0)
		{
			perror("mprotect");
			++Failures;
		}
		else
		{
			UINT8 Result[16];
			memset(Result, 0xA5, sizeof(Result));
			((VOID (*)(UINT8*))Success)(Result);
			CONST UINT8 Expected[16] = { 0x33, 0x10, 0x01 };
			CHECK(memcmp(Result, Expected, sizeof(Result)) == 0);
		}
	}
	MockQueryStart = MockDmaStart = NULL;
	CHECK(munmap(Image, 0x3000) == 0);
}

static BOOLEAN MockRuntimeFunction(CONST UINT8* Image, PEFI_IMAGE_NT_HEADERS Header,
	CONST UINT8* Site, UINT8** Start, UINTN* Length)
{
	*Start = NULL;
	*Length = 0;
	if (Site == NULL)
		return FALSE;
	CONST EFI_IMAGE_DATA_DIRECTORY* Exception =
		&Header->OptionalHeader.DataDirectory[EFI_IMAGE_DIRECTORY_ENTRY_EXCEPTION];
	CONST UINTN ImageSize = Header->OptionalHeader.SizeOfImage;
	if (Exception->VirtualAddress >= ImageSize ||
		Exception->Size > ImageSize - Exception->VirtualAddress)
		return FALSE;
	CONST PIMAGE_RUNTIME_FUNCTION_ENTRY Functions =
		(PIMAGE_RUNTIME_FUNCTION_ENTRY)(Image + Exception->VirtualAddress);
	CONST UINTN Rva = (UINTN)(Site - Image);
	for (UINT32 i = 0; i < Exception->Size / sizeof(*Functions); ++i)
	{
		if (Functions[i].BeginAddress <= Rva && Rva < Functions[i].EndAddress &&
			Functions[i].EndAddress <= ImageSize)
		{
			*Start = (UINT8*)Image + Functions[i].BeginAddress;
			*Length = Functions[i].EndAddress - Functions[i].BeginAddress;
			return TRUE;
		}
	}
	return FALSE;
}

static VOID RealKernel(CONST CHAR8* Path)
{
	FILE* Input = fopen(Path, "rb");
	if (Input == NULL) { perror(Path); ++Failures; return; }
	fseek(Input, 0, SEEK_END);
	CONST long FileSize = ftell(Input);
	rewind(Input);
	if (FileSize < 0x1000 || FileSize > 64 * 1024 * 1024) { ++Failures; fclose(Input); return; }
	UINT8* File = malloc((size_t)FileSize);
	if (File == NULL || fread(File, 1, (size_t)FileSize, Input) != (size_t)FileSize)
	{
		perror("read kernel image"); ++Failures; free(File); fclose(Input); return;
	}
	fclose(Input);
	UINT32 NtOffset;
	memcpy(&NtOffset, File + 0x3C, sizeof(NtOffset));
	if (NtOffset > (UINT32)FileSize - sizeof(EFI_IMAGE_NT_HEADERS))
	{
		++Failures; free(File); return;
	}
	PEFI_IMAGE_NT_HEADERS RawHeader = (PEFI_IMAGE_NT_HEADERS)(File + NtOffset);
	CONST UINTN SectionEnd = NtOffset + sizeof(UINT32) + sizeof(EFI_IMAGE_FILE_HEADER) +
		RawHeader->FileHeader.SizeOfOptionalHeader +
		(UINTN)RawHeader->FileHeader.NumberOfSections * sizeof(EFI_IMAGE_SECTION_HEADER);
	CONST UINT32 SizeOfImage = RawHeader->OptionalHeader.SizeOfImage;
	if (RawHeader->Signature != 0x00004550 || SectionEnd > 0x1000 ||
		SizeOfImage < 0x1000 || SizeOfImage > 64 * 1024 * 1024)
	{
		++Failures; free(File); return;
	}
	UINT8* Image = calloc(SizeOfImage, 1);
	if (Image == NULL) { ++Failures; free(File); return; }
	memcpy(Image, File, MIN((UINTN)FileSize, 0x1000U));
	PEFI_IMAGE_NT_HEADERS Header = (PEFI_IMAGE_NT_HEADERS)(Image + NtOffset);
	PEFI_IMAGE_SECTION_HEADER Sections = IMAGE_FIRST_SECTION(RawHeader);
	for (UINT16 i = 0; i < RawHeader->FileHeader.NumberOfSections; ++i)
	{
		CONST UINT32 Source = Sections[i].PointerToRawData;
		CONST UINT32 Target = Sections[i].VirtualAddress;
		CONST UINT32 Size = Sections[i].SizeOfRawData;
		if (Source > FileSize || Size > FileSize - Source || Target > SizeOfImage || Size > SizeOfImage - Target)
		{
			++Failures; free(Image); free(File); return;
		}
		memcpy(Image + Target, File + Source, Size);
	}
	UINT8* Case = NULL;
	UINT8* Tail = NULL;
	UINT8* CopyCall = NULL;
	UINT8* Guard = NULL;
	UINT8* Hv = NULL;
	UINT8* CiQuery = NULL;
	VOID* Match = NULL;
	PEFI_IMAGE_SECTION_HEADER Page = NULL;
	PEFI_IMAGE_SECTION_HEADER Section = IMAGE_FIRST_SECTION(Header);
	for (UINT16 i = 0; i < Header->FileHeader.NumberOfSections; ++i)
		if (memcmp(Section[i].Name, "PAGE", 4) == 0 && Section[i].Name[4] == 0) Page = &Section[i];
	CHECK(Page != NULL);
	if (Page != NULL)
	{
		UINT8* Base = Image + Page->VirtualAddress;
		UINT32 Size = Page->SizeOfRawData;
		UINT8 CasePattern[] = { 0xC7, 0x44, 0x24, 0xCC, 0x10, 0, 0, 0,
			0x41, 0x83, 0xFE, 0x10, 0x74, 0xCC, 0x4D, 0x85, 0xFF,
			0x0F, 0x84, 0xCC, 0xCC, 0xCC, 0xCC, 0x41, 0xC7, 0x07, 0x10, 0, 0, 0,
			0xE9, 0xCC, 0xCC, 0xCC, 0xCC };
		UINT8 TailPattern[] = { 0x0F, 0x28, 0x84, 0x24, 0xCC, 0xCC, 0xCC, 0xCC,
			0xF3, 0x0F, 0x7F, 0x07, 0xE9, 0xCC, 0xCC, 0xCC, 0xCC };
		FindPattern(CasePattern, 0xCC, sizeof(CasePattern), Base, Size, &Match);
		Case = Match;
		CHECK(Case != NULL);
		if (Case)
		{
			FindPattern(TailPattern, 0xCC, sizeof(TailPattern), Case + 0x28, 0x200, &Match);
			Tail = Match;
			CHECK(Tail != NULL);
		}
		FindPattern(SigDmaCopyCall, 0xCC, sizeof(SigDmaCopyCall), Base, Size, &Match);
		CopyCall = Match;
		CHECK(CopyCall != NULL);
		UINT8 GuardPattern[] = { 0x8A, 0x84, 0x24, 0xCC, 0xCC, 0xCC, 0xCC, 0x88, 0x07, 0xE9 };
		FindPattern(GuardPattern, 0xCC, sizeof(GuardPattern), Base, Size, &Match);
		Guard = Match;
		CHECK(Guard != NULL);
		Match = NULL;
		CHECK(FindUniquePattern(SigHypervisorInformationVbsByte, 0xCC,
			sizeof(SigHypervisorInformationVbsByte), Base, Size, &Match) == EFI_SUCCESS);
		Hv = Match;
		Match = NULL;
		CHECK(FindUniquePattern(SigSeCodeIntegrityQueryInformation, 0xCC,
			sizeof(SigSeCodeIntegrityQueryInformation), Base, Size, &Match) == EFI_SUCCESS);
		CiQuery = Match;
		if (Case != NULL)
			CHECK(MockRuntimeFunction(Image, Header, Case, &MockQueryStart, &MockQueryLength));
		if (Hv != NULL)
			CHECK(MockRuntimeFunction(Image, Header, Hv, &MockHypervisorStart, &MockHypervisorLength));
		if (CopyCall != NULL)
			CHECK(MockRuntimeFunction(Image, Header, CopyCall, &MockDmaStart, &MockDmaLength));
		if (CiQuery != NULL)
			CHECK(MockRuntimeFunction(Image, Header, CiQuery, &MockFunctionStart, &MockFunctionLength));
		CHECK(MockFunctionStart == CiQuery && MockFunctionLength >= sizeof(SeCodeIntegrityQueryInformationPatchTemplate));
		if (Case && Tail)
			TestVbs(Image, Page, Case, Tail, 1);
		if (CopyCall && Guard)
		{
			INT32 Disp = Relative(CopyCall);
			UINT8* Memcpy = CopyCall + 5 + Disp;
			UINT8* Cave = NULL;
			for (UINT8* Scan = CopyCall + sizeof(SigDmaCopyCall); Scan < CopyCall + 0x400 - sizeof(DmaStub); ++Scan)
				if (memcmp(Scan, "\xCC\xCC\xCC\xCC\xCC\xCC\xCC\xCC", 8) == 0) { Cave = Scan; break; }
			CHECK(Cave != NULL);
			if (Cave)
				TestDma(Image, Header, Page, CopyCall, Guard, Cave, Memcpy);
		}
		if (Case != NULL && Tail != NULL && Hv != NULL && CiQuery != NULL &&
			MockQueryStart != NULL && MockHypervisorStart != NULL && MockFunctionStart != NULL)
		{
			gDriverConfig.FakeVbs = 1;
			gVbsQueryPatched = FALSE;
			CHECK(FakeVbsQuerySet(Image, Header, Page, 1) == EFI_SUCCESS);
			CHECK(Hv[0] == HypervisorInformationVbsBytePatch[0] &&
				CiQuery[0] == SeCodeIntegrityQueryInformationPatchTemplate[0] && gVbsQueryPatched);
			UINT32 Options = 0;
			memcpy(&Options, CiQuery + SECI_OPTIONS_IMMEDIATE_OFFSET, sizeof(Options));
			CHECK(Options == (SECI_OPTIONS_BASE | SECI_OPTIONS_HVCI_STRICT));
		}
		MockFunctionStart = MockQueryStart = MockHypervisorStart = MockDmaStart = NULL;
	}
	free(Image);
	free(File);
}

int main(int argc, char** argv)
{
	gBlStatusPrint = QuietPrint;
	if (argc == 1)
	{
		TestCiQuery();
		TestVbsAllOrNothing();
		TestOverlappingVbsSite();
		Synthetic(0, FALSE, FALSE, FALSE);
		Synthetic(1, FALSE, FALSE, FALSE);
		Synthetic(1, TRUE, FALSE, FALSE);
		Synthetic(1, FALSE, TRUE, FALSE);
		Synthetic(1, FALSE, FALSE, TRUE);
	}
	else
	{
		for (int i = 1; i < argc; ++i)
			RealKernel(argv[i]);
	}
	if (Failures)
		fprintf(stderr, "%u kernel query regression checks failed\n", Failures);
	return Failures ? 1 : 0;
}
