// Host-side regression for the kernel's two VBS and DMA query patch sites.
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

static INT32 Relative(CONST UINT8* Instruction)
{
	INT32 Displacement;
	memcpy(&Displacement, Instruction + 1, sizeof(Displacement));
	return Displacement;
}

static VOID TestVbs(CONST UINT8* Base, PEFI_IMAGE_NT_HEADERS Headers,
	UINT8* CaseStart, UINT8* Tail, UINT8 Mode)
{
	UINT8 Before[35];
	memcpy(Before, CaseStart, sizeof(Before));
	CONST EFI_STATUS Status = FakeIsolatedUserModeInformation(Base, Headers, Mode);
	CHECK(Status == EFI_SUCCESS);
	if (EFI_ERROR(Status))
		return;
	UINT8* Success = CaseStart + 14 + (INT8)Before[13];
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
	UINT8* CopyCall, UINT8* GuardByte, UINT8* Cave, UINT8* Memcpy)
{
	CONST EFI_STATUS Status = FakeDmaProtectionAvailable(Base, Headers);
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
	memcpy(Header.Page.Name, "PAGE", 4);
	Header.Page.VirtualAddress = Address;
	Header.Page.SizeOfRawData = Size;
	return Header;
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
	UINT8* CopyCall = Image + 0x700;
	UINT8* Cave = Image + 0x780;
	UINT8* GuardByte = Image + 0x900;
	UINT8* Memcpy = Image + 0xA00;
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
		CHECK(FakeIsolatedUserModeInformation(Image, &Header.Headers, 1) ==
			(InvalidBranch ? EFI_UNSUPPORTED : EFI_NOT_FOUND));
		CHECK(memcmp(Unpatched, Success, sizeof(Unpatched)) == 0);
	}
	else
	{
		TestVbs(Image, &Header.Headers, Case, Tail, 1);
		TestVbs(Image, &Header.Headers, Case, Tail, 2);
	}
	if (DamagedGuard)
	{
		UINT8 Original[sizeof(CopyBytes)];
		memcpy(Original, CopyCall, sizeof(Original));
		CHECK(FakeDmaProtectionAvailable(Image, &Header.Headers) == EFI_NOT_FOUND);
		CHECK(memcmp(CopyCall, Original, sizeof(Original)) == 0);
		CHECK(Cave[0] == 0xCC);
	}
	else
		TestDma(Image, &Header.Headers, CopyCall, GuardByte, Cave, Memcpy);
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
	CHECK(munmap(Image, 0x3000) == 0);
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
		if (Case && Tail)
			TestVbs(Image, Header, Case, Tail, 1);
		if (CopyCall && Guard)
		{
			INT32 Disp = Relative(CopyCall);
			UINT8* Memcpy = CopyCall + 5 + Disp;
			UINT8* Cave = NULL;
			for (UINT8* Scan = CopyCall + sizeof(SigDmaCopyCall); Scan < CopyCall + 0x400 - sizeof(DmaStub); ++Scan)
				if (memcmp(Scan, "\xCC\xCC\xCC\xCC\xCC\xCC\xCC\xCC", 8) == 0) { Cave = Scan; break; }
			CHECK(Cave != NULL);
			if (Cave)
				TestDma(Image, Header, CopyCall, Guard, Cave, Memcpy);
		}
	}
	free(Image);
	free(File);
}

int main(int argc, char** argv)
{
	gBlStatusPrint = QuietPrint;
	if (argc == 1)
	{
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
