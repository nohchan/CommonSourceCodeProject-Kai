//---------------------------------------------------------------------------
//
//	X68000 EMULATOR "XM6"
//
//	Copyright (C) 2001-2006 ＰＩ．(ytanaka@ipc-tokai.or.jp)
//	[ ファイルI/O ]
//
//---------------------------------------------------------------------------

#include "os.h"
#include "xm6.h"
#include "filepath.h"
#include "fileio.h"

Fileio::Fileio()
{
	handle = -1;
}

Fileio::~Fileio()
{
	Close();
}

BOOL FASTCALL Fileio::Load(const Filepath& path, void *buffer, int size)
{
	if (!Open(path, ReadOnly)) return FALSE;
	if (!Read(buffer, size)) {
		Close();
		return FALSE;
	}
	Close();
	return TRUE;
}

BOOL FASTCALL Fileio::Save(const Filepath& path, void *buffer, int size)
{
	if (!Open(path, WriteOnly)) return FALSE;
	if (!Write(buffer, size)) {
		Close();
		return FALSE;
	}
	Close();
	return TRUE;
}

BOOL FASTCALL Fileio::Open(LPCTSTR fname, OpenMode mode)
{
	if (!fname || fname[0] == _T('\0')) {
		handle = -1;
		return FALSE;
	}

	switch (mode) {
		case ReadOnly:
			handle = open(fname, O_RDONLY);
			break;
		case WriteOnly:
			handle = open(fname, O_CREAT | O_WRONLY | O_TRUNC, 0666);
			break;
		case ReadWrite:
			if (access(fname, R_OK | W_OK) != 0) {
				return FALSE;
			}
			handle = open(fname, O_RDWR);
			break;
		case Append:
			handle = open(fname, O_CREAT | O_WRONLY | O_APPEND, 0666);
			break;
		default:
			return FALSE;
	}

	return (handle != -1) ? TRUE : FALSE;
}

BOOL FASTCALL Fileio::Open(const Filepath& path, OpenMode mode)
{
	return Open(path.GetPath(), mode);
}

BOOL FASTCALL Filepath_ReadExact(int fd, void* buf, int size)
{
	uint8_t* p = (uint8_t*)buf;
	int rem = size;
	while (rem > 0) {
		ssize_t n = read(fd, p, (size_t)rem);
		if (n <= 0) return FALSE;
		p += n;
		rem -= (int)n;
	}
	return TRUE;
}

BOOL FASTCALL Fileio::Read(void *buffer, int size)
{
	if (handle < 0 || !buffer || size <= 0) return FALSE;
	return Filepath_ReadExact(handle, buffer, size);
}

BOOL FASTCALL Fileio::Write(const void *buffer, int size)
{
	if (handle < 0 || !buffer || size <= 0) return FALSE;
	const uint8_t* p = (const uint8_t*)buffer;
	int rem = size;
	while (rem > 0) {
		ssize_t n = write(handle, p, (size_t)rem);
		if (n <= 0) return FALSE;
		p += n;
		rem -= (int)n;
	}
	return TRUE;
}

BOOL FASTCALL Fileio::Seek(long offset)
{
	if (handle < 0 || offset < 0) return FALSE;
	return (lseek(handle, (off_t)offset, SEEK_SET) == (off_t)offset) ? TRUE : FALSE;
}

DWORD FASTCALL Fileio::GetFileSize() const
{
	if (handle < 0) return 0;
	struct stat st;
	if (fstat(handle, &st) != 0) return 0;
	if ((uint64_t)st.st_size >= 0x100000000ULL) return 0xffffffff;
	return (DWORD)st.st_size;
}

// 4GB超(8192MB等)のHDDイメージでもオーバーフローせず実バイト数を返す
uint64_t FASTCALL Fileio::GetFileSize64() const
{
	if (handle < 0) return 0;
	struct stat st;
	if (fstat(handle, &st) != 0) return 0;
	return (uint64_t)st.st_size;
}

DWORD FASTCALL Fileio::GetFilePos() const
{
	if (handle < 0) return 0;
	off_t pos = lseek(handle, 0, SEEK_CUR);
	return (pos >= 0) ? (DWORD)pos : 0;
}

void FASTCALL Fileio::Close()
{
	if (handle != -1) {
		close(handle);
		handle = -1;
	}
}

