//---------------------------------------------------------------------------
//
//	X68000 EMULATOR "XM6"
//
//	Copyright (C) 2001-2005 ＰＩ．(ytanaka@ipc-tokai.or.jp)
//	[ ファイルI/O ]
//
//---------------------------------------------------------------------------

#if !defined(fileio_h)
#define fileio_h

#include "xm6.h"

class Fileio
{
public:
	enum OpenMode {
		ReadOnly,
		WriteOnly,
		ReadWrite,
		Append
	};

public:
	Fileio();
	virtual ~Fileio();
	BOOL FASTCALL Load(const Filepath& path, void *buffer, int size);
	BOOL FASTCALL Save(const Filepath& path, void *buffer, int size);

	BOOL FASTCALL Open(LPCTSTR fname, OpenMode mode);
	BOOL FASTCALL Open(const Filepath& path, OpenMode mode);
	BOOL FASTCALL Seek(long offset);
	BOOL FASTCALL Read(void *buffer, int size);
	BOOL FASTCALL Write(const void *buffer, int size);
	DWORD FASTCALL GetFileSize() const;
	// 4GB超(最大8192MB等)のSCSI HDDイメージサイズを正確に取得する64bit版
	uint64_t FASTCALL GetFileSize64() const;
	DWORD FASTCALL GetFilePos() const;
	void FASTCALL Close();
	BOOL FASTCALL IsValid() const		{ return (BOOL)(handle != -1); }
	int FASTCALL GetHandle() const		{ return handle; }

private:
	int handle;
};

#endif	// fileio_h
