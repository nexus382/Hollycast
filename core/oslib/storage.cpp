/*
	Copyright 2023 flyinghead
	Portions Copyright 2026 The Hollycast Authors

	This file is part of Flycast.

    Flycast is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 2 of the License, or
    (at your option) any later version.

    Flycast is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with Flycast.  If not, see <https://www.gnu.org/licenses/>.
*/
#include "storage.h"
#include "directory.h"
#include "stdclass.h"
#include "nowide/stackstring.hpp"
#include "i18n.h"
#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>
#include <sys/stat.h>

#if defined(_WIN32)
#include <windows.h>
#include <aclapi.h>
#include <fcntl.h>
#include <io.h>
#ifdef TARGET_UWP
#include <fileapifromapp.h>
#endif
#elif defined(__APPLE__)
#include <fcntl.h>
#include <sys/acl.h>
#include <unistd.h>
#elif defined(__FreeBSD__) || defined(__NetBSD__) || defined(__DragonFly__)
#include <sys/types.h>
#include <fcntl.h>
#include <sys/acl.h>
#include <unistd.h>
#elif defined(__linux__)
#include <fcntl.h>
#include <linux/fs.h>
#include <sys/syscall.h>
#include <sys/xattr.h>
#include <unistd.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

// For macOS
std::string os_PrecomposedString(std::string string);

namespace hostfs
{

#if !defined(__ANDROID__) && !defined(LIBRETRO)
CustomStorage& customStorage()
{
	class NullStorage : public CustomStorage
	{
	public:
		bool isKnownPath(const std::string& path) override { return false; }
		std::vector<FileInfo> listContent(const std::string& path) override { return std::vector<FileInfo>(); }
		File *openFile(const std::string& path, const std::string& mode) override { die("Not implemented"); }
		std::string getParentPath(const std::string& path) override { die("Not implemented"); }
		std::string getSubPath(const std::string& reference, const std::string& relative) override { die("Not implemented"); }
		FileInfo getFileInfo(const std::string& path) override { die("Not implemented"); }
		bool exists(const std::string& path) override { die("Not implemented"); }
		bool addStorage(bool isDirectory, bool writeAccess, const std::string& description,
				void (*callback)(bool cancelled, std::string selectedPath), const std::string& mimeType) override {
			die("Not implemented");
		}
	};
	static NullStorage storage;

	return storage;
}
#endif

#ifdef _WIN32
static const std::string separators = "/\\";
static const std::string native_separator = "\\";
#else
static const std::string separators = "/";
static const std::string native_separator = "/";
#endif

namespace {

#if defined(_WIN32) && !defined(TARGET_UWP)
bool windowsAclUnsupported(DWORD error)
{
	return error == ERROR_INVALID_FUNCTION || error == ERROR_NOT_SUPPORTED;
}
#endif

#if defined(TARGET_UWP)
constexpr char uwpJournalSuffix[] = ".hollycast-journal";
constexpr char uwpBackupSuffix[] = ".hollycast-backup";
constexpr char uwpTemporaryMarker[] = ".tmp-";
constexpr char uwpJournalMagic[] = "HOLLYCAST-SAVE-JOURNAL-1\n";
std::mutex uwpStorageMutex;

class UwpHandle
{
public:
	explicit UwpHandle(HANDLE handle = INVALID_HANDLE_VALUE) : handle(handle) {}
	~UwpHandle() { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
	UwpHandle(const UwpHandle&) = delete;
	UwpHandle& operator=(const UwpHandle&) = delete;
	HANDLE get() const { return handle; }
	HANDLE release() { HANDLE released = handle; handle = INVALID_HANDLE_VALUE; return released; }
	bool valid() const { return handle != INVALID_HANDLE_VALUE; }
	void close() { if (valid()) { CloseHandle(handle); handle = INVALID_HANDLE_VALUE; } }
	void reset(HANDLE replacement) { close(); handle = replacement; }

private:
	HANDLE handle;
};

class UwpSecurityDescriptor
{
public:
	UwpSecurityDescriptor() = default;
	UwpSecurityDescriptor(const UwpSecurityDescriptor&) = delete;
	UwpSecurityDescriptor& operator=(const UwpSecurityDescriptor&) = delete;
	~UwpSecurityDescriptor() { if (descriptor != nullptr) LocalFree(descriptor); }
	PSECURITY_DESCRIPTOR* output() { return &descriptor; }
	PSECURITY_DESCRIPTOR get() const { return descriptor; }

private:
	PSECURITY_DESCRIPTOR descriptor = nullptr;
};

bool getUwpFileExists(const std::string& path, bool& exists)
{
	nowide::wstackstring name;
	if (!name.convert(path.c_str()))
		return false;
	WIN32_FILE_ATTRIBUTE_DATA attributes;
	if (GetFileAttributesExFromAppW(name.get(), GetFileExInfoStandard, &attributes))
	{
		exists = true;
		return true;
	}
	DWORD error = GetLastError();
	if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
	{
		exists = false;
		return true;
	}
	return false;
}

bool uwpFileNamesEqual(const std::string& first, const std::string& second)
{
	nowide::wstackstring firstName, secondName;
	return firstName.convert(first.c_str()) && secondName.convert(second.c_str())
		&& CompareStringOrdinal(firstName.get(), -1, secondName.get(), -1, TRUE) == CSTR_EQUAL;
}

bool isUwpStagePath(const std::string& destination, const std::string& stage)
{
	const std::string prefix = destination + uwpTemporaryMarker;
	if (stage.size() <= prefix.size() || !uwpFileNamesEqual(stage.substr(0, prefix.size()), prefix))
		return false;
	bool hasFirstDigit = false;
	bool hasSecondDigit = false;
	bool foundSeparator = false;
	for (size_t i = prefix.size(); i < stage.size(); ++i)
	{
		if (stage[i] >= '0' && stage[i] <= '9')
		{
			if (foundSeparator)
				hasSecondDigit = true;
			else
				hasFirstDigit = true;
		}
		else if (stage[i] == '-' && !foundSeparator && hasFirstDigit && i + 1 < stage.size())
			foundSeparator = true;
		else
			return false;
	}
	return foundSeparator && hasSecondDigit;
}

bool deleteUwpFile(const std::string& path)
{
	nowide::wstackstring name;
	if (!name.convert(path.c_str()))
		return false;
	if (DeleteFileFromAppW(name.get()))
		return true;
	DWORD error = GetLastError();
	return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
}

bool getUwpSecurityDescriptor(const std::string& path, UwpSecurityDescriptor& descriptor)
{
	nowide::wstackstring name;
	if (!name.convert(path.c_str()))
		return false;
	WIN32_FILE_ATTRIBUTE_DATA attributes;
	if (!GetFileAttributesExFromAppW(name.get(), GetFileExInfoStandard, &attributes))
	{
		DWORD error = GetLastError();
		if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
			return true;
		return false;
	}
	if (attributes.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))
		return false;
	UwpHandle source(CreateFileFromAppW(name.get(), READ_CONTROL,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
		FILE_ATTRIBUTE_NORMAL, nullptr));
	if (!source.valid())
		return false;
	DWORD result = GetSecurityInfo(source.get(), SE_FILE_OBJECT,
		OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
		nullptr, nullptr, nullptr, nullptr, descriptor.output());
	return result == ERROR_SUCCESS && descriptor.get() != nullptr;
}

bool createUwpTemporaryFile(const std::string& destination, const std::string& temporaryPath,
		FILE **file, int& error)
{
	*file = nullptr;
	error = ERROR_SUCCESS;
	UwpSecurityDescriptor descriptor;
	if (!getUwpSecurityDescriptor(destination, descriptor))
		return false;
	nowide::wstackstring temporaryName;
	if (!temporaryName.convert(temporaryPath.c_str()))
	{
		error = ERROR_INVALID_NAME;
		return false;
	}
	SECURITY_ATTRIBUTES attributes = {sizeof(SECURITY_ATTRIBUTES), descriptor.get(), FALSE};
	UwpHandle handle(CreateFileFromAppW(temporaryName.get(), GENERIC_READ | GENERIC_WRITE,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, &attributes, CREATE_NEW,
		FILE_ATTRIBUTE_NORMAL, nullptr));
	if (!handle.valid())
	{
		error = GetLastError();
		return false;
	}
	const intptr_t rawHandle = reinterpret_cast<intptr_t>(handle.release());
	const int fd = _open_osfhandle(rawHandle, _O_BINARY | _O_RDWR);
	if (fd < 0)
	{
		CloseHandle(reinterpret_cast<HANDLE>(rawHandle));
		deleteUwpFile(temporaryPath);
		error = ERROR_NOT_ENOUGH_MEMORY;
		return false;
	}
	*file = _fdopen(fd, "w+b");
	if (*file == nullptr)
	{
		_close(fd);
		deleteUwpFile(temporaryPath);
		error = ERROR_NOT_ENOUGH_MEMORY;
		return false;
	}
	error = ERROR_SUCCESS;
	return true;
}

bool writeUwpJournal(HANDLE journal, const std::string& destination, const std::string& stage)
{
	if (!isUwpStagePath(destination, stage))
		return false;
	DWORD written;
	if (!WriteFile(journal, uwpJournalMagic, sizeof(uwpJournalMagic) - 1, &written, nullptr)
		|| written != sizeof(uwpJournalMagic) - 1)
		return false;
	if (stage.size() > MAXDWORD
		|| !WriteFile(journal, stage.data(), static_cast<DWORD>(stage.size()), &written, nullptr)
		|| written != static_cast<DWORD>(stage.size()))
		return false;
	return FlushFileBuffers(journal) != 0;
}

bool readUwpJournal(HANDLE journal, const std::string& destination, std::string& stage)
{
	// GetFileSizeEx is unavailable in the UWP app partition; FileStandardInfo is supported.
	FILE_STANDARD_INFO fileInfo;
	if (!GetFileInformationByHandleEx(journal, FileStandardInfo, &fileInfo, sizeof(fileInfo))
		|| fileInfo.Directory || fileInfo.EndOfFile.QuadPart < static_cast<long long>(sizeof(uwpJournalMagic) - 1)
		|| fileInfo.EndOfFile.QuadPart > 262144)
		return false;
	std::vector<char> contents(static_cast<size_t>(fileInfo.EndOfFile.QuadPart));
	LARGE_INTEGER start{};
	if (!SetFilePointerEx(journal, start, nullptr, FILE_BEGIN))
		return false;
	DWORD read;
	if (!ReadFile(journal, contents.data(), static_cast<DWORD>(contents.size()), &read, nullptr)
		|| read != static_cast<DWORD>(contents.size()))
		return false;
	const size_t magicSize = sizeof(uwpJournalMagic) - 1;
	if (std::memcmp(contents.data(), uwpJournalMagic, magicSize) != 0)
		return false;
	stage.assign(contents.data() + magicSize, contents.size() - magicSize);
	return isUwpStagePath(destination, stage);
}

bool createUwpJournal(const std::string& destination, const std::string& stage, UwpHandle& journal)
{
	UwpSecurityDescriptor descriptor;
	if (!getUwpSecurityDescriptor(destination, descriptor))
		return false;
	const std::string pendingPath = stage + uwpJournalSuffix;
	nowide::wstackstring pendingName, journalName;
	if (!pendingName.convert(pendingPath.c_str()) || !journalName.convert((destination + uwpJournalSuffix).c_str()))
		return false;
	SECURITY_ATTRIBUTES attributes = {sizeof(SECURITY_ATTRIBUTES), descriptor.get(), FALSE};
	// The fixed name must always contain a complete record. An interrupted writer
	// can leave its own staging file behind without blocking the next save.
	UwpHandle pending(CreateFileFromAppW(pendingName.get(), GENERIC_READ | GENERIC_WRITE | DELETE,
		FILE_SHARE_DELETE, &attributes, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
	if (!pending.valid())
		return false;
	if (writeUwpJournal(pending.get(), destination, stage)
			&& MoveFileFromAppW(pendingName.get(), journalName.get()))
	{
		journal.reset(pending.release());
		return true;
	}
	deleteUwpFile(pendingPath);
	return false;
}

bool recoverUwpTransaction(const std::string& destination, bool writeOperation, bool keepStage = false)
{
	const std::string journalPath = destination + uwpJournalSuffix;
	nowide::wstackstring journalName, destinationName;
	if (!journalName.convert(journalPath.c_str()) || !destinationName.convert(destination.c_str()))
		return false;
	// Recovery holds the record until cleanup. Delete sharing lets its owner
	// remove it by name while still excluding every other reader and writer.
	UwpHandle journal(CreateFileFromAppW(journalName.get(), GENERIC_READ | DELETE,
		FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
	if (!journal.valid())
	{
		DWORD error = GetLastError();
		if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
			return true;
		// Reads still attempt the committed path when recovery metadata cannot
		// be opened; the content open itself decides whether that path is readable.
		return !writeOperation;
	}
	std::string stagePath;
	if (!readUwpJournal(journal.get(), destination, stagePath))
	{
		// An unrecognized record does not authorize touching any sibling file.
		return !writeOperation;
	}
	const std::string backupPath = stagePath + uwpBackupSuffix;
	nowide::wstackstring backupName;
	if (!backupName.convert(backupPath.c_str()))
		return false;
	bool backupExists;
	bool destinationExists;
	bool stageExists;
	if (!getUwpFileExists(backupPath, backupExists) || !getUwpFileExists(destination, destinationExists)
		|| !getUwpFileExists(stagePath, stageExists))
		return !writeOperation;
	bool cleanupComplete = true;
	if (backupExists)
	{
		if (destinationExists)
		{
			// If the staged replacement still exists, this was not a completed
			// publication. Leave both siblings untouched; the destination remains
			// readable, but another writer must not discard the backup.
			if (stageExists)
				return !writeOperation;
			if (!deleteUwpFile(backupPath))
				return !writeOperation;
		}
		else if (!MoveFileFromAppW(backupName.get(), destinationName.get()))
		{
			DWORD error = GetLastError();
			if (error != ERROR_ALREADY_EXISTS && error != ERROR_FILE_EXISTS)
				return !writeOperation;
			if (!getUwpFileExists(destination, destinationExists) || !destinationExists)
				return !writeOperation;
			// Another writer created the destination during recovery. Keep the
			// backup until the destination can safely be restored.
			return !writeOperation;
		}
	}
	if (stageExists && !keepStage && !deleteUwpFile(stagePath))
		cleanupComplete = false;
	if (!deleteUwpFile(journalPath))
		cleanupComplete = false;
	return cleanupComplete || !writeOperation;
}
#endif

// A temporary save must have no broader access while it is being written, and
// must inherit the existing slot's access rules before it is published.
bool preserveNativeFileAccess(const std::string& destination, const std::string& temporaryPath, int temporaryFd)
{
#ifdef _WIN32
	(void)temporaryFd;
#ifdef TARGET_UWP
	(void)temporaryPath;
	(void)destination;
	// createUwpTemporaryFile applies the source security descriptor atomically
	// as the staged inode is created; no post-creation WRITE_DAC access is needed.
	return true;
#else
	nowide::wstackstring sourceName, temporaryName;
	if (!sourceName.convert(destination.c_str()) || !temporaryName.convert(temporaryPath.c_str()))
		return false;
	DWORD attributes = GetFileAttributesW(sourceName.get());
	if (attributes == INVALID_FILE_ATTRIBUTES)
	{
		DWORD error = GetLastError();
		return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
	}
	if (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))
		return false;

	// GetFileSecurityW can strip INHERITED_ACE. Use the same ACL API family
	// for the existing file and the stage so inherited permissions compare correctly.
	PSECURITY_DESCRIPTOR sourceDescriptor = nullptr;
	DWORD error = GetNamedSecurityInfoW(sourceName.get(), SE_FILE_OBJECT,
			OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
			nullptr, nullptr, nullptr, nullptr, &sourceDescriptor);
	if (error != ERROR_SUCCESS)
		return windowsAclUnsupported(error);
	std::unique_ptr<void, decltype(&LocalFree)> descriptor(sourceDescriptor, LocalFree);
	SECURITY_DESCRIPTOR_CONTROL control;
	DWORD revision;
	PSID sourceOwner = nullptr;
	PACL sourceDacl = nullptr;
	BOOL defaulted, daclPresent;
	if (!GetSecurityDescriptorControl(sourceDescriptor, &control, &revision)
			|| !GetSecurityDescriptorOwner(sourceDescriptor, &sourceOwner, &defaulted)
			|| !GetSecurityDescriptorDacl(sourceDescriptor, &daclPresent, &sourceDacl, &defaulted))
		return false;

	PSID temporaryOwner = nullptr;
	PSECURITY_DESCRIPTOR temporaryDescriptor = nullptr;
	error = GetSecurityInfo(reinterpret_cast<HANDLE>(_get_osfhandle(temporaryFd)), SE_FILE_OBJECT,
			OWNER_SECURITY_INFORMATION, &temporaryOwner, nullptr, nullptr, nullptr, &temporaryDescriptor);
	if (error != ERROR_SUCCESS)
		return windowsAclUnsupported(error);
	// Avoid requesting WRITE_OWNER when the stage already has the right owner.
	const bool changeOwner = sourceOwner != nullptr && !EqualSid(sourceOwner, temporaryOwner);
	LocalFree(temporaryDescriptor);
	const DWORD information = DACL_SECURITY_INFORMATION
			| ((control & SE_DACL_PROTECTED) ? PROTECTED_DACL_SECURITY_INFORMATION : UNPROTECTED_DACL_SECURITY_INFORMATION)
			| (changeOwner ? OWNER_SECURITY_INFORMATION : 0);
	error = SetNamedSecurityInfoW(temporaryName.get(), SE_FILE_OBJECT, information,
			changeOwner ? sourceOwner : nullptr, nullptr, sourceDacl, nullptr);
	// A portable installation can contain files owned by an account from a
	// different PC. Windows may allow replacement but refuse to assign that
	// SID. Only accept the new owner for ordinary files with inherited access
	// and an identical ACL on the stage. Never drop a custom access rule.
	if (changeOwner && (error == ERROR_ACCESS_DENIED || error == ERROR_INVALID_OWNER
			|| error == ERROR_PRIVILEGE_NOT_HELD) && !(control & SE_DACL_PROTECTED)
			&& daclPresent && sourceDacl != nullptr && sourceDacl->AceCount != 0)
	{
		for (DWORD i = 0; i < sourceDacl->AceCount; ++i)
		{
			void *ace = nullptr;
			if (!GetAce(sourceDacl, i, &ace) || !(static_cast<ACE_HEADER *>(ace)->AceFlags & INHERITED_ACE))
				return false;
		}
		PACL stagedDacl = nullptr;
		PSECURITY_DESCRIPTOR stagedDescriptor = nullptr;
		if (GetSecurityInfo(reinterpret_cast<HANDLE>(_get_osfhandle(temporaryFd)), SE_FILE_OBJECT,
				DACL_SECURITY_INFORMATION, nullptr, nullptr, &stagedDacl, nullptr, &stagedDescriptor) != ERROR_SUCCESS)
			return false;
		const bool identical = stagedDacl != nullptr && stagedDacl->AclSize == sourceDacl->AclSize
				&& std::memcmp(stagedDacl, sourceDacl, sourceDacl->AclSize) == 0;
		LocalFree(stagedDescriptor);
		return identical;
	}
	return error == ERROR_SUCCESS || windowsAclUnsupported(error);
#endif // TARGET_UWP
#else
#if defined(__SWITCH__) || defined(NINTENDO_SWITCH)
	// Switch save data is normally FAT-backed and has no POSIX owner, mode, or
	// ACL metadata to copy. Avoid ownership and ACL syscalls on this target.
	struct stat existing;
	if (stat(destination.c_str(), &existing) == 0)
		return true;
	return errno == ENOENT;
#else
	struct stat existing;
	if (lstat(destination.c_str(), &existing) != 0)
		return errno == ENOENT;
	if (!S_ISREG(existing.st_mode))
		return false;

	int flags = O_RDONLY;
#ifdef O_CLOEXEC
	flags |= O_CLOEXEC;
#endif
#ifdef O_NOFOLLOW
	flags |= O_NOFOLLOW;
#endif
	const int sourceFd = open(destination.c_str(), flags);
	if (sourceFd < 0)
		return false;
	struct stat opened;
	struct stat staged;
	bool success = fstat(sourceFd, &opened) == 0
		&& fstat(temporaryFd, &staged) == 0
		&& S_ISREG(opened.st_mode)
		&& opened.st_dev == existing.st_dev
		&& opened.st_ino == existing.st_ino;
	if (success && (opened.st_uid != staged.st_uid || opened.st_gid != staged.st_gid))
		success = fchown(temporaryFd, opened.st_uid, opened.st_gid) == 0;
	if (success)
		success = fchmod(temporaryFd, existing.st_mode & 07777) == 0;

#if defined(__APPLE__)
	if (success)
	{
		errno = 0;
		acl_t acl = acl_get_fd_np(sourceFd, ACL_TYPE_EXTENDED);
		if (acl != nullptr)
		{
			success = acl_set_fd_np(temporaryFd, acl, ACL_TYPE_EXTENDED) == 0;
			acl_free(acl);
		}
		else if (errno == ENOENT)
		{
			// The new file can inherit an ACL from its parent even though the old
			// slot had none. An empty extended ACL removes that inherited ACL.
			acl_t emptyAcl = acl_init(0);
			if (emptyAcl == nullptr)
				success = false;
			else
			{
				success = acl_set_fd_np(temporaryFd, emptyAcl, ACL_TYPE_EXTENDED) == 0;
				acl_free(emptyAcl);
			}
		}
		else if (errno != EOPNOTSUPP && errno != ENOTSUP)
			success = false;
	}
#elif defined(__linux__)
	if (success)
	{
		ssize_t aclSize = fgetxattr(sourceFd, "system.posix_acl_access", nullptr, 0);
		if (aclSize >= 0)
		{
			std::vector<u8> acl(static_cast<size_t>(aclSize));
			ssize_t readSize = fgetxattr(sourceFd, "system.posix_acl_access", acl.data(), acl.size());
			success = readSize == aclSize
				&& fsetxattr(temporaryFd, "system.posix_acl_access", acl.data(), acl.size(), 0) == 0;
		}
		else if (errno == ENODATA)
		{
			// A directory default ACL can be inherited by the temporary file. Do
			// not let that ACL change access when the destination had no ACL.
			if (fremovexattr(temporaryFd, "system.posix_acl_access") != 0
				&& errno != ENODATA && errno != EOPNOTSUPP && errno != ENOTSUP)
				success = false;
		}
		else if (errno != EOPNOTSUPP && errno != ENOTSUP)
			success = false;
	}
#elif defined(__FreeBSD__) || defined(__NetBSD__) || defined(__DragonFly__)
	if (success)
	{
		acl_t acl = nullptr;
		acl_type_t aclType = ACL_TYPE_ACCESS;
#if defined(__FreeBSD__) || (defined(__NetBSD__) && defined(__NetBSD_Version__) && __NetBSD_Version__ >= 1000000000)
		acl = acl_get_fd_np(sourceFd, ACL_TYPE_NFS4);
		aclType = ACL_TYPE_NFS4;
		if (acl == nullptr && (errno == EINVAL || errno == EOPNOTSUPP || errno == ENOTSUP))
		{
			aclType = ACL_TYPE_ACCESS;
			acl = acl_get_fd_np(sourceFd, aclType);
		}
#else
		acl = acl_get_fd(sourceFd);
#endif
		if (acl != nullptr)
		{
			int setResult;
#if defined(__DragonFly__) || (defined(__NetBSD__) && (!defined(__NetBSD_Version__) || __NetBSD_Version__ < 1000000000))
			setResult = acl_set_fd(temporaryFd, acl);
#else
			setResult = acl_set_fd_np(temporaryFd, acl, aclType);
#endif
			success = setResult == 0;
			acl_free(acl);
		}
		else if (errno != EOPNOTSUPP && errno != ENOTSUP && errno != EINVAL)
			success = false;
	}
#endif
	close(sourceFd);
	return success;
#endif // !Switch
#endif
}

} // namespace

class StdStorage : public Storage
{
public:
	bool isKnownPath(const std::string& path) override {
		// assume it's known since standard storage should be asked last
		return true;
	}

	std::vector<FileInfo> listContent(const std::string& path) override
	{
		if (path.empty())
			return listRoots();
		DIR *dir = flycast::opendir(path.c_str());
		if (dir == nullptr) {
			WARN_LOG(COMMON, "Cannot read directory '%s' errno 0x%x", path.c_str(), errno);
			throw StorageException(strprintf(i18n::T("Can't read directory %s"), path.c_str()));
		}
		std::vector<FileInfo> entries;
		while (true)
		{
			dirent *direntry = flycast::readdir(dir);
			if (direntry == nullptr)
				break;

			FileInfo entry;
			entry.name = direntry->d_name;
#ifdef __APPLE__
			entry.name = os_PrecomposedString(entry.name);
#endif
			if (entry.name == "." || entry.name == "..")
				continue;
			if (path.find_last_of(separators) != path.size() - 1)
				entry.path = path + native_separator + entry.name;
			else
				entry.path = path + entry.name;
#ifndef TARGET_UWP
			// Silently skip unreadable entries
			// On UWP with broadFileSystemAccess, we should have read access to everything we can enumerate
			if (flycast::access(entry.path.c_str(), R_OK) != 0)
				continue;
#endif

			bool isDir = false;
#ifdef TARGET_UWP
			// On UWP, use the d_type we set in our custom readdir implementation
			if (direntry->d_type == DT_DIR)
				isDir = true;
			// Skip hidden files - but we already check this in readdir
#elif defined(__HAIKU__)
			struct stat st;
			if (flycast::stat(entry.path.c_str(), &st) != 0)
			{
				WARN_LOG(COMMON, "Cannot stat file '%s' errno 0x%x", entry.path.c_str(), errno);
				continue;
			}
			if (S_ISDIR(st.st_mode))
				isDir = true;
#elif !defined(_WIN32)
			if (direntry->d_type == DT_DIR)
				isDir = true;
			else if (direntry->d_type == DT_UNKNOWN || direntry->d_type == DT_LNK)
			{
				struct stat st;
				if (flycast::stat(entry.path.c_str(), &st) != 0)
				{
					WARN_LOG(COMMON, "Cannot stat file '%s' errno 0x%x", entry.path.c_str(), errno);
					continue;
				}
				if (S_ISDIR(st.st_mode))
					isDir = true;
			}
#else // _WIN32 non-UWP
			nowide::wstackstring wname;
			if (wname.convert(entry.path.c_str()))
			{
				DWORD attr = GetFileAttributesW(wname.get());
				if (attr != INVALID_FILE_ATTRIBUTES)
				{
					if (attr & FILE_ATTRIBUTE_HIDDEN)
						continue;
					if (attr & FILE_ATTRIBUTE_DIRECTORY)
						isDir = true;
				}
			}
#endif
			entry.isDirectory = isDir;
			entries.emplace_back(entry);
		}
		flycast::closedir(dir);

		return entries;
	}

	File *openFile(const std::string& path, const std::string& mode) override
	{
#ifdef TARGET_UWP
		std::lock_guard<std::mutex> lock(uwpStorageMutex);
		if (!recoverUwpTransaction(path, false))
			return nullptr;
#endif
		FILE *file = nowide::fopen(path.c_str(), mode.c_str());

		if (file == nullptr)
			return nullptr;

		return new StdFile(file);
	}

	File *createTemporaryFile(const std::string& destination, std::string& temporaryPath) override
	{
#ifdef TARGET_UWP
		std::lock_guard<std::mutex> lock(uwpStorageMutex);
		if (!recoverUwpTransaction(destination, true))
			return nullptr;
#endif
		static std::atomic<u64> sequence{0};
		for (int attempt = 0; attempt < 128; attempt++)
		{
#ifdef TARGET_UWP
			temporaryPath = destination + ".tmp-" + std::to_string(GetTickCount64())
				+ "-" + std::to_string(++sequence);
#else
			temporaryPath = destination + ".tmp-" + std::to_string(++sequence);
#endif
			FILE *file = nullptr;
#ifdef _WIN32
#ifdef TARGET_UWP
			int createError = ERROR_SUCCESS;
			if (!createUwpTemporaryFile(destination, temporaryPath, &file, createError))
			{
				if (createError == ERROR_FILE_EXISTS || createError == ERROR_ALREADY_EXISTS)
					continue;
				break;
			}
#endif
#ifndef TARGET_UWP
			// MinGW's legacy MSVCRT does not support the C11 fopen "x" mode.
			nowide::wstackstring temporaryName;
			if (!temporaryName.convert(temporaryPath.c_str()))
				break;
			const int fd = _wopen(temporaryName.get(), _O_CREAT | _O_EXCL | _O_RDWR
					| _O_BINARY | _O_NOINHERIT, _S_IREAD | _S_IWRITE);
			if (fd >= 0)
			{
				file = _fdopen(fd, "w+b");
				if (file == nullptr)
				{
					_close(fd);
					flycast::unlink(temporaryPath.c_str());
					break;
				}
			}
#endif
#else
			int flags = O_CREAT | O_EXCL | O_RDWR;
#ifdef O_CLOEXEC
			flags |= O_CLOEXEC;
#endif
			int fd = open(temporaryPath.c_str(), flags, 0600);
			if (fd >= 0)
			{
				file = fdopen(fd, "w+b");
				if (file == nullptr)
				{
					close(fd);
					flycast::unlink(temporaryPath.c_str());
				}
			}
#endif
			if (file != nullptr)
			{
				if (preserveNativeFileAccess(destination, temporaryPath,
#ifdef _WIN32
						_fileno(file)
#else
						fileno(file)
#endif
						))
					return new StdFile(file);
				fclose(file);
				flycast::unlink(temporaryPath.c_str());
				temporaryPath.clear();
				return nullptr;
			}
#ifdef TARGET_UWP
			break;
#else
			if (errno != EEXIST)
				break;
#endif
		}
		temporaryPath.clear();
		return nullptr;
	}

	bool replaceFile(const std::string& temporaryPath, const std::string& destination) override
	{
#ifdef TARGET_UWP
		std::lock_guard<std::mutex> lock(uwpStorageMutex);
		if (!recoverUwpTransaction(destination, true))
			return false;
		bool destinationExists;
		if (!getUwpFileExists(destination, destinationExists))
			return false;
		nowide::wstackstring temporaryName, destinationName, backupName;
		const std::string backupPath = temporaryPath + uwpBackupSuffix;
		if (!temporaryName.convert(temporaryPath.c_str()) || !destinationName.convert(destination.c_str()))
			return false;
		if (!destinationExists)
			return MoveFileFromAppW(temporaryName.get(), destinationName.get()) != 0;
		bool backupExists;
		if (!getUwpFileExists(backupPath, backupExists) || backupExists)
			return false;
		if (!backupName.convert(backupPath.c_str()))
			return false;
		UwpHandle journal;
		if (!createUwpJournal(destination, temporaryPath, journal))
			return false;
		if (ReplaceFileFromAppW(destinationName.get(), temporaryName.get(), backupName.get(), 0, nullptr, nullptr))
		{
			// The new destination is committed. Keep the journal if backup cleanup
			// fails so a later access can retry without hiding the committed file.
			if (deleteUwpFile(backupPath))
				deleteUwpFile(destination + uwpJournalSuffix);
			return true;
		}
		const DWORD error = GetLastError();
		journal.close();
		// State-based recovery handles 1176 (both names retained) and 1177 (the
		// old target is at the backup path) both now and after a later restart.
		// The caller still owns its staged file and can use it to undo a related publication.
		if (!recoverUwpTransaction(destination, true, true))
			WARN_LOG(COMMON, "Save replacement recovery pending for '%s' (error 0x%x)", destination.c_str(), error);
		return false;
#elif defined(_WIN32)
		// Match the write-through guarantee of publishNewFile for replacements.
		nowide::wstackstring temporaryName, destinationName;
		return temporaryName.convert(temporaryPath.c_str()) && destinationName.convert(destination.c_str())
			&& MoveFileExW(temporaryName.get(), destinationName.get(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
		return flycast::rename(temporaryPath.c_str(), destination.c_str()) == 0;
#endif
	}

	bool publishNewFile(const std::string& temporaryPath, const std::string& destination) override
	{
#if defined(_WIN32)
#ifdef TARGET_UWP
		std::lock_guard<std::mutex> lock(uwpStorageMutex);
		if (!recoverUwpTransaction(destination, true))
			return false;
#endif
		nowide::wstackstring temporaryName, destinationName;
		if (!temporaryName.convert(temporaryPath.c_str()) || !destinationName.convert(destination.c_str()))
			return false;
#ifdef TARGET_UWP
		return MoveFileFromAppW(temporaryName.get(), destinationName.get()) != 0;
#else
		return MoveFileExW(temporaryName.get(), destinationName.get(), MOVEFILE_WRITE_THROUGH) != 0;
#endif
#elif defined(__SWITCH__) || defined(NINTENDO_SWITCH)
		// Switch storage has no supported exclusive rename or hard-link operation.
		return false;
#else
#if defined(SYS_renameat2) && defined(RENAME_NOREPLACE)
		if (syscall(SYS_renameat2, AT_FDCWD, temporaryPath.c_str(), AT_FDCWD,
				destination.c_str(), RENAME_NOREPLACE) == 0)
			return true;
		if (errno != ENOSYS && errno != EINVAL && errno != EOPNOTSUPP)
			return false;
#elif defined(__APPLE__) && defined(RENAME_EXCL)
		if (__builtin_available(macOS 10.12, iOS 10.0, *))
		{
			if (renamex_np(temporaryPath.c_str(), destination.c_str(), RENAME_EXCL) == 0)
				return true;
			if (errno != ENOTSUP && errno != EINVAL)
				return false;
		}
#endif
		// Linking publishes the closed file in one operation and fails if the
		// destination name already exists. A failed unlink only leaves staging.
		if (link(temporaryPath.c_str(), destination.c_str()) != 0)
			return false;
		if (flycast::unlink(temporaryPath.c_str()) != 0)
			WARN_LOG(COMMON, "Could not remove published save staging file '%s'", temporaryPath.c_str());
		return true;
#endif
	}

	bool removeFile(const std::string& path) override
	{
		return flycast::unlink(path.c_str()) == 0 || errno == ENOENT;
	}

	std::string getParentPath(const std::string& path) override
	{
		auto lastSlash = path.find_last_of(separators);
#ifdef _WIN32
		if (path.size() == 2 && std::isalpha(static_cast<u8>(path[0])) && path[1] == ':')
			return "";
		if (lastSlash == 2 && path.size() == 3 && std::isalpha(static_cast<u8>(path[0])) && path[1] == ':')
			return "";
#else
		if (lastSlash == 0)
			return "/";
#endif
		if (lastSlash == std::string::npos)
			return "." + native_separator;
		std::string parentPath = path.substr(0, lastSlash);
#ifdef _WIN32
		if (parentPath.size() == 2 && std::isalpha(static_cast<u8>(parentPath[0])) && parentPath[1] == ':')
			parentPath += '\\';
#endif
		if (flycast::access(parentPath.c_str(), R_OK) != 0)
			return "";
		else
			return parentPath;
	}

	std::string getSubPath(const std::string& reference, const std::string& subpath) override
	{
		// FIXME this is incorrect if reference isn't a directory
		return reference + native_separator + subpath;
	}

	FileInfo getFileInfo(const std::string& path) override
	{
#ifdef TARGET_UWP
		std::lock_guard<std::mutex> lock(uwpStorageMutex);
		if (!recoverUwpTransaction(path, false))
			throw StorageException(strprintf(i18n::T("Cannot stat %s"), path.c_str()));
#endif
		FileInfo info;
		info.path = path;
		size_t slash = get_last_slash_pos(path);
		if (slash != std::string::npos && slash < path.size() - 1)
			info.name = path.substr(slash + 1);
		else
			info.name = path;
		info.isWritable = flycast::access(path.c_str(), W_OK) == 0;
#ifndef _WIN32
		struct stat st;
		if (flycast::stat(path.c_str(), &st) != 0) {
			if (errno != ENOENT)
				INFO_LOG(COMMON, "Cannot stat file '%s' errno %d", path.c_str(), errno);
			throw StorageException(strprintf(i18n::T("Cannot stat %s"), path.c_str()));
		}
		info.isDirectory = S_ISDIR(st.st_mode);
		info.size = st.st_size;
		info.updateTime = st.st_mtime;
#else // _WIN32
		std::string lpath(path);
		if (path.length() == 2 && isalpha(path[0]) && path[1] == ':')
			/* D: -> \\.\D:\ */
			lpath = "\\\\.\\" + path + "\\";
		else if (path.substr(0, 4) == "\\\\.\\" && path.length() == 6)
			/* \\.\D: -> \\.\D:\ */
			lpath += "\\";
		nowide::wstackstring wname;
		if (wname.convert(lpath.c_str()))
		{
			if (lpath.substr(0, 4) == "\\\\.\\")
			{
				// Win32 device namespace
				UINT type = GetDriveTypeW(wname.get());
				if (type != DRIVE_CDROM)
					throw StorageException(strprintf(i18n::T("Invalid device %s"), lpath.substr(4, 2).c_str()));
				info.isDirectory = false;
				info.isWritable = false;
			}
			else
			{
				WIN32_FILE_ATTRIBUTE_DATA fileAttribs;
#ifdef TARGET_UWP
				if (GetFileAttributesExFromAppW(wname.get(), GetFileExInfoStandard, &fileAttribs))
#else
				if (GetFileAttributesExW(wname.get(), GetFileExInfoStandard, &fileAttribs))
#endif
				{
					info.isDirectory = (fileAttribs.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
					info.size = fileAttribs.nFileSizeLow + ((u64)fileAttribs.nFileSizeHigh << 32);
					u64 t = ((u64)fileAttribs.ftLastWriteTime.dwHighDateTime << 32) | fileAttribs.ftLastWriteTime.dwLowDateTime;
					info.updateTime = t / 10000000 - 11644473600LL;	// 100-nano to secs minus (unix epoch - windows epoch)
				}
				else
				{
					const int error = GetLastError();
					if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND)
						INFO_LOG(COMMON, "Cannot get attributes of '%s' error 0x%x", lpath.c_str(), error);
					_set_errno(error);
					throw StorageException(strprintf(i18n::T("Cannot get attributes of %s"), lpath.c_str()));
				}
			}
		}
		else
		{
			_set_errno(EINVAL);
			throw StorageException(strprintf(i18n::T("Invalid file name %s"), path.c_str()));
		}
#endif
		return info;
	}

	bool exists(const std::string& path) override
	{
#ifdef TARGET_UWP
		std::lock_guard<std::mutex> lock(uwpStorageMutex);
		if (!recoverUwpTransaction(path, false))
			return false;
#endif
#ifndef _WIN32
		struct stat st;
		return flycast::stat(path.c_str(), &st) == 0;
#else // _WIN32
		nowide::wstackstring wname;
		if (wname.convert(path.c_str()))
		{
			WIN32_FILE_ATTRIBUTE_DATA fileAttribs;
#ifdef TARGET_UWP
			// Use UWP-specific API
			if (GetFileAttributesExFromAppW(wname.get(), GetFileExInfoStandard, &fileAttribs))
				return true;
#else
			if (GetFileAttributesExW(wname.get(), GetFileExInfoStandard, &fileAttribs))
				return true;
#endif
		}
		return false;
#endif
	}

private:
	std::vector<FileInfo> listRoots()
	{
#ifdef _WIN32
		std::vector<FileInfo> driveList;
		// List all the drives
		u32 drives = GetLogicalDrives();
		for (int i = 0; i < 32; i++)
			if ((drives & (1 << i)) != 0)
			{
				std::string name = std::string(1, (char)('A' + i)) + ":";
				driveList.emplace_back(name, name + "\\", true);
			}
#ifdef TARGET_UWP
		// Add the home directory to the list of drives as it's not accessible from the root
		std::string home;
		const char *home_drive = nowide::getenv("HOMEDRIVE");
		if (home_drive != nullptr)
			home = home_drive;
		home += nowide::getenv("HOMEPATH");
		driveList.emplace_back(home, home, true);
#endif
		return driveList;

#elif defined(__ANDROID__)
		std::vector<FileInfo> roots;
		const char *home = nowide::getenv("FLYCAST_HOME");
		while (home != nullptr)
		{
			const char *pcolon = strchr(home, ':');
			if (pcolon != nullptr)
			{
				roots.emplace_back(std::string(home, pcolon - home), std::string(home, pcolon - home), true);
				home = pcolon + 1;
			}
			else
			{
				roots.emplace_back(home, home, true);
				home = nullptr;
			}
		}

		return roots;

#else

		return listContent("/");
#endif
	}
};

static StdStorage stdStorage;

std::vector<FileInfo> AllStorage::listContent(const std::string& path)
{
	if (path.empty())
	{
		std::vector<FileInfo> entries = stdStorage.listContent(path);
		std::vector<FileInfo> customEntries = customStorage().listContent(path);
		entries.insert(entries.end(), customEntries.begin(), customEntries.end());

		return entries;
	}
	if (customStorage().isKnownPath(path))
		return customStorage().listContent(path);
	else
		return stdStorage.listContent(path);
}

File *AllStorage::openFile(const std::string& path, const std::string& mode)
{
	if (customStorage().isKnownPath(path))
		return customStorage().openFile(path, mode);
	else
		return stdStorage.openFile(path, mode);
}

std::string AllStorage::getParentPath(const std::string& path)
{
	if (customStorage().isKnownPath(path))
		return customStorage().getParentPath(path);
	else
		return stdStorage.getParentPath(path);
}

std::string AllStorage::getSubPath(const std::string& reference, const std::string& subpath)
{
	if (customStorage().isKnownPath(reference))
		return customStorage().getSubPath(reference, subpath);
	else
		return stdStorage.getSubPath(reference, subpath);
}

FileInfo AllStorage::getFileInfo(const std::string& path)
{
	if (customStorage().isKnownPath(path))
		return customStorage().getFileInfo(path);
	else
		return stdStorage.getFileInfo(path);
}

bool AllStorage::exists(const std::string& path)
{
	if (customStorage().isKnownPath(path))
		return customStorage().exists(path);
	else
		return stdStorage.exists(path);
}

File *AllStorage::createTemporaryFile(const std::string& destination, std::string& temporaryPath)
{
	if (customStorage().isKnownPathForWrite(destination))
		return customStorage().createTemporaryFile(destination, temporaryPath);
	return stdStorage.createTemporaryFile(destination, temporaryPath);
}

bool AllStorage::replaceFile(const std::string& temporaryPath, const std::string& destination)
{
	if (customStorage().isKnownPathForWrite(destination))
		return customStorage().replaceFile(temporaryPath, destination);
	return stdStorage.replaceFile(temporaryPath, destination);
}

bool AllStorage::publishNewFile(const std::string& temporaryPath, const std::string& destination)
{
	if (customStorage().isKnownPathForWrite(destination))
		return customStorage().publishNewFile(temporaryPath, destination);
	return stdStorage.publishNewFile(temporaryPath, destination);
}

bool AllStorage::removeFile(const std::string& path)
{
	if (customStorage().isKnownPathForWrite(path))
		return customStorage().removeFile(path);
	return stdStorage.removeFile(path);
}

AtomicFile::AtomicFile(Storage& storage, std::string destination)
	: storage(storage), destination(std::move(destination))
{
	stream = storage.createTemporaryFile(this->destination, temporary);
}

AtomicFile::~AtomicFile()
{
	delete stream;
	if (!published && !temporary.empty())
		storage.removeFile(temporary);
}

File *AtomicFile::takeFile()
{
	File *file = stream;
	stream = nullptr;
	return file;
}

bool AtomicFile::publish()
{
	return publish(true);
}

bool AtomicFile::publishNew()
{
	return publish(false);
}

bool AtomicFile::publish(bool replace)
{
	if (published || stream != nullptr || temporary.empty())
		return false;
	const bool committed = replace ? storage.replaceFile(temporary, destination)
			: storage.publishNewFile(temporary, destination);
	if (!committed)
		return false;
	published = true;
	temporary.clear();
	return true;
}

std::string AllStorage::getDefaultDirectory()
{
	std::string directory;
#if defined(__ANDROID__)
	const char *home = nowide::getenv("FLYCAST_HOME");
	if (home != NULL)
	{
		const char *pcolon = strchr(home, ':');
		if (pcolon != NULL)
			directory = std::string(home, pcolon - home);
		else
			directory = home;
	}
#elif defined(__unix__) || defined(__APPLE__)
	const char *home = nowide::getenv("HOME");
	if (home != NULL)
		directory = home;
#elif defined(_WIN32)
	if (nowide::getenv("HOMEPATH") != NULL)
	{
		const char *home_drive = nowide::getenv("HOMEDRIVE");
		if (home_drive != NULL)
			directory = home_drive;
		directory += nowide::getenv("HOMEPATH");
	}
#elif defined(__SWITCH__)
	directory = "/";
#endif
	if (directory.empty())
	{
		directory = get_writable_config_path("");
		if (directory.empty())
			directory = ".";
	}
	return directory;
}

AllStorage& storage()
{
	static AllStorage storage;

	return storage;
}

bool addStorage(bool isDirectory, bool writeAccess, const std::string& description,
		void (*callback)(bool cancelled, std::string selectedPath), const std::string& mimeType)
{
	return customStorage().addStorage(isDirectory, writeAccess, description, callback, mimeType);
}

}
